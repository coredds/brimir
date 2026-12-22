<#
.SYNOPSIS
  Times two builds on the Vulkan renderer with brimir_vkhost, by measure.ps1's method: paired, interleaved rounds, every
  run pinned (one logical CPU per physical core, CPU 0's core left out) at High priority and started only on a quiet
  machine, one discarded run per build first (and with -SelfCheck an A-vs-A check). A case is a game x internal
  resolution, in game from the recon state (-Records, states\<game>.state):
    brimir_vkhost --bios <bios> --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game <rom>
        --load-state <state> --warmup <the window's> --frames <Frames> [--internal-resolution <N>]
  Two metrics, from the host's 'vkhost: timing:' line (means over the recorded frames): total, the ms/frame with the
  host's wait for the GPU and its copy of every frame, and cpu, without that readback. Per case and round the ratio B/A
  is taken; the result is the median ratio with its min..max over the rounds and a verdict that needs the same sign in
  at least 80 % of the rounds. A case fails when total or cpu is SLOWER by -FailPercent or more, or when fewer than
  -Rounds rounds have a valid A and B run. A run is valid when the host exits 0, prints the timing line and its log
  shows the GPU renderer with VDP1 on the GPU at the case's resolution for the whole run (Get-PerfGpuFallback: a run
  that fell back to software also exits 0 with a timing line). -Api software times the software renderer through
  the same core instead (the path of a frontend without Vulkan): no --vulkan --gpu-vdp1 --no-validation, 1x only, and a
  run is valid when its log shows the software renderer and no hardware frame (Get-PerfSwFallback); there total
  and cpu are the same figure. Writes gpu_measure.csv (every run),
  gpu_measure-summary.csv, gpu_measure.md, rejected.csv, provenance.json and logs\ (each run's stderr); its earlier
  outputs in -Out are deleted first. The self-check fails when the A-vs-A spread of total or of cpu exceeds
  -SelfCheckLimit, or when a round of it has no valid pair.
  Exit 0 no case fails; 1 a case fails by the slowdown rule and every case was measured; 2 a script error, a missing
  ROM, BIOS, state or brimir_vkhost.exe, or a case with too few valid pairs (whatever the other cases show); 3 the
  self-check failed.
  -Api opengl runs a side on the OpenGL renderer instead (VDP2 and VDP1 on the GPU at the case's internal resolution,
  VDP1 upscaling at the core's default, on; plan 4b):
    brimir_vkhost --bios <bios> --fixed-date --opengl --no-validation --hash --game <rom> --load-state <state>
        --warmup <the window's> --frames <Frames> [--internal-resolution <N>]
  (--no-validation: a context without the debug flag, as a frontend's). -Api takes one API (both builds) or two (A's,
  B's) of vulkan, opengl and software: -Api vulkan,opengl times A on Vulkan and B on OpenGL (A and B may be one
  build; D14's speed record: -Api vulkan,opengl -Scales 1,4). A run on OpenGL is valid when its log shows the OpenGL
  VDP renderer with VDP1 on the GPU on the compute frame output, every frame a hardware frame at the case's scale and
  VDP1 upscaling never switched off (Get-PerfGlFallback -Scale). With two different APIs the
  verdicts, the FAIL column and the exit code still apply the gate's slowdown rule, across two different renderers:
  they are not a regression verdict (read the table; gpu_measure.md and the console say so), and the self-check covers
  A's API only. Without -Api (vulkan) the runs, outputs and exit codes are those of the Vulkan timing above.
  -FreshCopies (regression_gate.ps1's re-measure of a lone game's slowdown; not with -SelfCheck): before every run,
  the warm-up and re-runs included, its build's brimir_vkhost.exe, every DLL beside it, the core and provenance.json
  are copied into a new <Out>\copies\<tag>, and 0-3 further copies of the core (spacers; a seeded random number, the
  seed in gpu_measure.md) are mapped as images by this script, so the run's core lands at another base: Windows maps
  a new image at the base the copy before had once that copy is gone. The copy runs, then the spacers are released
  and the directory removed. A case is then SLOWER when its median B/A is above 1 and faster below
  (Get-PerfMedianVerdict: no 80 % same-sign rule); the slowdown rule and the exit codes are as above. gpu_measure.csv
  gains spacers and, last, coreBase: the core's module base of the run ('vkhost: core module base 0x...', or read
  from the process for a host too old to log it); gpu_measure.md counts the distinct bases per case and side.
.EXAMPLE
  tools\perf\gpu_measure.ps1 -A <base bin> -B <new bin> -SelfCheck
  tools\perf\gpu_measure.ps1 -A <base bin> -B <new bin> -Games vf2,burning -Scales 4 -Rounds 10
  tools\perf\gpu_measure.ps1 -A <bin> -B <bin> -Api vulkan,opengl -Scales 1,4 -SelfCheck
  tools\perf\gpu_measure.ps1 -A <base bin> -B <new bin> -Api software -Games gh,vf2,sfz3 -SelfCheck
#>
param(
    [Parameter(Mandatory)][string]$A,
    [Parameter(Mandatory)][string]$B,
    [string[]]$Games = @('rally', 'vf2', 'pdz', 'burning', 'gh', 'sfz3'),
    [string[]]$Scales = @('1', '4'),   # internal resolutions (1-4); 1 with -Api software
    [int]$Rounds = 6,
    [int]$Frames = 1200,
    [double]$FailPercent = 2,          # a case SLOWER by this much or more (total or cpu) fails
    [string]$Affinity = '',            # hex mask; default: one logical CPU per physical core, without CPU 0's core
    [double]$MaxLoad = 5,              # % CPU used by others before a run
    [int]$QuietWaitSeconds = 120,
    [switch]$RequireQuiet,             # fail instead of running (flagged) when the machine stays busy
    [double]$OutlierPercent = 8,       # a run this far from its cell's median total is re-run
    [int]$MaxReruns = 3,
    [switch]$SelfCheck,
    [string[]]$SelfCheckGames = @('gh'),
    [int]$SelfCheckRounds = 4,
    [double]$SelfCheckLimit = 3,       # max paired spread (max - min of B/A, %) of total and of cpu in the self-check
    [string]$Records = $(if ($env:BRIMIR_PERF_RECORDS) { $env:BRIMIR_PERF_RECORDS } else { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\docs\superpowers\records\2026-11-11-perf-recon')) }),
    [string]$Roms = 'F:\OneDrive\Roms\saturn',
    [string]$BiosDir = '',             # default: <repo>\tests\fixtures
    [string]$Out = '',
    [string[]]$Api = @('vulkan'),      # vulkan, opengl or software for both builds, or two: A's and B's (software: 1x only, no hardware context, the core's software renderer)
    [switch]$FreshCopies               # every run on a new copy of its build, verdicts by the median
)
$ErrorActionPreference = 'Stop'
try {
    . (Join-Path $PSScriptRoot 'common.ps1')
    if ($FreshCopies -and $SelfCheck) { throw '-FreshCopies cannot be combined with -SelfCheck' }
    if (-not $BiosDir) { $BiosDir = Join-Path $PerfRepo 'tests\fixtures' }

    # A list parameter as names: 'a,b' in one string (pwsh -File) or an array.
    function Split-GpuList([string[]]$List) {
        return @($List | ForEach-Object { $_.Split(',') } | ForEach-Object { $_.Trim() } | Where-Object { $_ } | Select-Object -Unique)
    }

    function Select-GpuGames([string[]]$List) {
        $known = @($PerfWindows.Keys | Where-Object { $PerfWindows[$_].game })
        $names = Split-GpuList $List
        if (-not $names.Count) { throw "No game given (known: $($known -join ', '))" }
        foreach ($n in $names) {
            if ($known -notcontains $n) { throw "Unknown game '$n' (known: $($known -join ', '))" }
        }
        return $names
    }

    function Get-GpuHost([string]$BinDir) {
        $exe = Join-Path $BinDir 'brimir_vkhost.exe'
        if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing brimir_vkhost.exe: $exe" }
        return (Resolve-Path -LiteralPath $exe).Path
    }

    $gameList = @(Select-GpuGames $Games)
    $scGames = @(if ($SelfCheck) { Select-GpuGames $SelfCheckGames })
    $scaleList = @(Split-GpuList $Scales | ForEach-Object {
            $n = 0
            if (-not [int]::TryParse($_, [ref]$n) -or $n -lt 1 -or $n -gt 4) { throw "Invalid scale '$_' (1-4)" }
            $n
        })
    if (-not $scaleList.Count) { throw 'No scale given (1-4)' }
    $apiList = @(@($Api | ForEach-Object { $_.Split(',') } | ForEach-Object { $_.Trim() } | Where-Object { $_ }))
    if ($apiList.Count -lt 1 -or $apiList.Count -gt 2) { throw "-Api takes one API (both builds) or two (A's, B's)" }
    foreach ($n in $apiList) {
        if ('vulkan', 'opengl', 'software' -cnotcontains $n) { throw "Unknown API '$n' (vulkan, opengl, software)" }
    }
    $apis = @{ A = $apiList[0]; B = $apiList[-1] }
    $defaultApi = $apis.A -eq 'vulkan' -and $apis.B -eq 'vulkan'
    if ($apiList -contains 'software') {
        if (-not $PSBoundParameters.ContainsKey('Scales')) { $scaleList = @(1) }
        if (@($scaleList | Where-Object { $_ -ne 1 }).Count) { throw "The software renderer has no internal resolution: -Scales $($scaleList -join ',') (1 only)" }
    }
    # The renderer a run must stay on, for the rejection notes: GPU (Vulkan, OpenGL) or software.
    $rendererNames = @{ vulkan = 'GPU'; opengl = 'GPU'; software = 'software' }
    $rendererName = @($apis.A, $apis.B | ForEach-Object { $rendererNames[$_] } | Select-Object -Unique) -join ' or '
    if ($Rounds -lt 2) { throw '-Rounds must be at least 2' }
    if ($SelfCheckRounds -lt 2) { throw '-SelfCheckRounds must be at least 2: a result needs two paired rounds' }
    if ($Rounds -lt 5) { Write-Warning "Only $Rounds rounds: the verdict needs 5 or more to be meaningful" }
    # Every input before the first run: a missing file must fail the script, not a case an hour in.
    $vkhost = @{ A = Get-GpuHost $A; B = Get-GpuHost $B }
    foreach ($g in @($gameList + $scGames | Select-Object -Unique)) {
        $w = $PerfWindows[$g]
        foreach ($p in @((Join-Path $Roms $w.game), (Join-Path $BiosDir $BiosFiles[$w.region]), (Join-Path $Records "states\$g.state"))) {
            if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Missing input for game ${g}: $p" }
        }
    }
    if (-not $Out) { $Out = Join-Path $PerfScratch ("perf-gpu-measure\" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
    New-Item -ItemType Directory -Force $Out, (Join-Path $Out 'logs') | Out-Null
    $Out = (Resolve-Path -LiteralPath $Out).Path
    # Results of an earlier run into the same directory would read as this run's after an early exit.
    Remove-Item -Path (Join-Path $Out 'logs\*') -Recurse -Force
    # Copies an earlier -FreshCopies run left behind when it was stopped.
    $copies = Join-Path $Out 'copies'
    if ($FreshCopies -and (Test-Path -LiteralPath $copies)) { Remove-Item -LiteralPath $copies -Recurse -Force }
    'gpu_measure.csv', 'gpu_measure-summary.csv', 'gpu_measure.md', 'rejected.csv', 'selfcheck.csv', 'selfcheck-summary.csv', 'provenance.json' |
        ForEach-Object { Join-Path $Out $_ } | Where-Object { Test-Path -LiteralPath $_ } | Remove-Item -Force

    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $mask = Get-PerfAffinityMask $Affinity
    $maskCpus = @(for ($c = 0; $c -lt 64; $c++) { if ($mask -band (1L -shl $c)) { $c } })
    $power = ((powercfg /getactivescheme) -join ' ').Trim()

    $prov = [ordered]@{
        A = Get-PerfHostProvenance $vkhost.A; B = Get-PerfHostProvenance $vkhost.B
        cpu = "$($cpu.Name.Trim()) ($([int]$cpu.NumberOfCores) cores, $([int]$cpu.NumberOfLogicalProcessors) logical)"
        gpu = (@(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) (driver $($_.DriverVersion))" }) -join '; ')
        affinity = ('0x{0:X}' -f $mask); affinityCpus = ($maskCpus -join ','); priority = 'High'
        powerScheme = $power; maxLoad = $MaxLoad; rounds = $Rounds; frames = $Frames
        games = ($gameList -join ','); scales = ($scaleList -join ','); failPercent = $FailPercent
        api = if ($apis.A -eq $apis.B) { $apis.A } else { "A $($apis.A), B $($apis.B)" }
    }
    $prov | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out 'provenance.json') -Encoding utf8
    foreach ($side in 'A', 'B') {
        $p = $prov[$side]
        $note = if ($p.status) { '  DIRTY build (git status recorded in gpu_measure.md)' } else { '' }
        if ($p.warning) { $note += "  WARNING: $($p.warning)" }
        Write-Host "${side}: $($p.commit)  vkhost $($p.vkhostSha256.Substring(0, 16))  core $(if ($p.coreSha256) { $p.coreSha256.Substring(0, 16) } else { '(none found)' })  ($(Split-Path $p.vkhost))$note"
    }
    Write-Host "CPU affinity $($prov.affinity) (CPUs $($prov.affinityCpus)), High priority; $power"
    if (-not $defaultApi) { Write-Host "API: $($prov.api)" }
    Write-Host "out: $Out"

    # -FreshCopies: what a run's copy of its build holds, by host: brimir_vkhost.exe, every DLL beside it, the core
    # where Get-PerfHostProvenance found it (beside the host or in ..\lib; the copy has it beside the host, where the
    # host looks first) and provenance.json.
    $copyFiles = @{}
    $spacerCore = @{}
    $spacerSeed = 0
    $spacerRng = $null
    if ($FreshCopies) {
        foreach ($side in 'A', 'B') {
            $p = $prov[$side]
            $bin = Split-Path $p.vkhost
            $files = @($p.vkhost) + @(Get-ChildItem -LiteralPath $bin -File -Filter '*.dll' | ForEach-Object FullName)
            if ($p.core) { $files += $p.core }
            $built = Join-Path $bin 'provenance.json'
            if (Test-Path -LiteralPath $built) { $files += $built }
            $copyFiles[$p.vkhost] = @($files | Select-Object -Unique)
            $spacerCore[$p.vkhost] = $p.core
        }
        $spacerSeed = Get-Random -Minimum 1 -Maximum ([int]::MaxValue)
        $spacerRng = [Random]::new($spacerSeed)
        if (-not ('PerfSpacer' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PerfSpacer {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr LoadLibraryExW(string path, IntPtr file, uint flags);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool FreeLibrary(IntPtr module);
    // LOAD_LIBRARY_AS_IMAGE_RESOURCE: mapped as an image (its own base), nothing run, no import resolved.
    public static IntPtr Map(string path) { return LoadLibraryExW(path, IntPtr.Zero, 0x20); }
}
'@
        }
        Write-Host ("Fresh copies: every run copies its build into a new directory first, 0-3 spacer images " +
            "(seed $spacerSeed); verdicts by the median")
    }

    # A new copy of the build of $Exe in <Out>\copies\<Tag> (a new image section with new physical pages); returns its
    # directory. Windows maps a new image at the base the copy before had, once that copy is gone, so the copy is
    # pushed to another base by 0-3 spacers (New-GpuSpacers).
    function New-GpuFreshCopy([string]$Exe, [string]$Tag) {
        $dir = Join-Path $Out "copies\$Tag"
        New-Item -ItemType Directory -Force $dir | Out-Null
        foreach ($f in $copyFiles[$Exe]) { Copy-Item -LiteralPath $f -Destination $dir }
        return $dir
    }

    # Spacers for a run on a fresh copy: a random number (0-3, from the seeded $spacerRng) of further copies of the
    # core in <Dir>\spacers, mapped as images by this process for the run (New-GpuSpacers before it, Remove-GpuSpacers
    # after). Each takes a base, so the run's core lands at another one (gpu_measure.csv: spacers, coreBase).
    function New-GpuSpacers([string]$Exe, [string]$Dir) {
        $n = $spacerRng.Next(0, 4)
        $held = [Collections.Generic.List[IntPtr]]::new()
        if (-not $n -or -not $spacerCore[$Exe]) { return [pscustomobject]@{ count = 0; handles = $held } }
        $sp = Join-Path $Dir 'spacers'
        New-Item -ItemType Directory -Force $sp | Out-Null
        try {
            for ($k = 0; $k -lt $n; $k++) {
                $f = Join-Path $sp "spacer$k.dll"
                Copy-Item -LiteralPath $spacerCore[$Exe] -Destination $f
                $h = [PerfSpacer]::Map($f)
                if ($h -eq [IntPtr]::Zero) {
                    $why = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                    throw "Cannot map the spacer $f (error $why)"
                }
                $held.Add($h)
            }
        } catch {
            # A copy or a map that failed: the spacers held so far are released before the error goes on.
            foreach ($x in $held) { [void][PerfSpacer]::FreeLibrary($x) }
            throw
        }
        return [pscustomobject]@{ count = $n; handles = $held }
    }

    function Remove-GpuSpacers($Spacers) {
        foreach ($h in $Spacers.handles) { [void][PerfSpacer]::FreeLibrary($h) }
    }

    # One pinned, High-priority vkhost run on a quiet machine on $HostApi (vulkan, opengl, software); returns its parsed
    # row. total and cpu are NaN without a timing line, and for a run that did not stay on the renderer timed (the GPU
    # renderer at $Scale, or the software renderer; rejected, with the reason): that run's times are another renderer's.
    # The frame hashes on stdout are not kept.
    function Invoke-GpuRun([string]$Build, [string]$Exe, [string]$Game, [int]$Scale, [string]$Tag, [string]$HostApi) {
        $w = $PerfWindows[$Game]
        $hostArgParams = @{
            HostApi = $HostApi; Bios = (Join-Path $BiosDir $BiosFiles[$w.region]); Rom = (Join-Path $Roms $w.game)
            State = (Join-Path $Records "states\$Game.state"); Warmup = $w.warmup; Frames = $Frames; Scale = $Scale
        }
        $hostArgs = Get-GpuMeasureHostArgs @hostArgParams
        $copy = if ($FreshCopies) { New-GpuFreshCopy $Exe $Tag } else { '' }
        $spacers = $null
        try {
            $pinned = @{
                Mask = $mask; MaxLoad = $MaxLoad; WaitSeconds = $QuietWaitSeconds; RequireQuiet = $RequireQuiet
            }
            if ($copy) {
                $spacers = New-GpuSpacers $Exe $copy
                $copyExe = Join-Path $copy 'brimir_vkhost.exe'
                $run = Invoke-PerfPinnedRun $copyExe $hostArgs @pinned -ModuleName 'brimir_libretro.dll'
            } else {
                $run = Invoke-PerfPinnedRun $Exe $hostArgs @pinned
            }
        } finally {
            if ($spacers) { Remove-GpuSpacers $spacers }
            if ($copy) { Remove-Item -LiteralPath $copy -Recurse -Force }
        }
        # The base the host logged, else (a host from before that line) the one read from the process.
        $coreBase = Get-PerfCoreBase $run.stderr
        if (-not $coreBase) { $coreBase = $run.moduleBase }
        $m = [regex]::Match($run.stderr, 'vkhost: timing: ([\d.]+) ms/frame \(([\d.]+) without the host readback\)')
        $fallback = if ($run.exit -ne 0 -or -not $m.Success) { '' }
            elseif ($HostApi -eq 'opengl') { Get-PerfGlFallback $run.stderr -Scale $Scale }
            elseif ($HostApi -eq 'software') { Get-PerfSwFallback $run.stderr }
            else { Get-PerfGpuFallback $run.stderr $Scale }
        $log = $run.stderr
        if ($fallback) { $log += "gpu_measure: run rejected, not on the $($rendererNames[$HostApi]) renderer at ${Scale}x: $fallback`n" }
        Set-Content -LiteralPath (Join-Path $Out "logs\$Tag.txt") -Value $log
        $timed = $m.Success -and -not $fallback
        return [pscustomobject]@{
            tag = $Tag; game = $Game; scale = $Scale; build = $Build
            total = if ($timed) { [double]$m.Groups[1].Value } else { [double]::NaN }
            cpu = if ($timed) { [double]$m.Groups[2].Value } else { [double]::NaN }
            load = $run.load; wait = $run.wait; busy = $run.busy; exit = $run.exit; fallback = $fallback
            spacers = if ($spacers) { $spacers.count } else { '' }; coreBase = $coreBase
        }
    }

    # A run that counts: exit 0 and both figures of the timing line, on the renderer timed.
    function Test-GpuRunValid($Row) {
        return $Row.exit -eq 0 -and $Row.total -gt 0 -and $Row.cpu -gt 0
    }

    # What is wrong with a run, for the progress lines.
    function Get-GpuRunNote($Row) {
        return $(if ($Row.busy) { "  BUSY $($Row.load) %" }) + $(if ($Row.exit) { "  EXIT $($Row.exit)" }) +
            $(if ($Row.fallback) { "  REJECTED, not on the $rendererName renderer: $($Row.fallback)" })
    }

    # The slowdown rule on a summary row: total or cpu SLOWER by FailPercent or more.
    function Test-GpuCaseSlower($Case) {
        return (Test-PerfSlowdownFails $Case.total_verdict $Case.total_change $FailPercent) -or
            (Test-PerfSlowdownFails $Case.cpu_verdict $Case.cpu_change $FailPercent)
    }

    function Write-GpuRow($Row, [string]$Csv) {
        if (-not (Test-Path -LiteralPath $Csv)) {
            'tag,round,game,scale,build,total,cpu,load,wait,busy,exit,status,spacers,coreBase' | Set-Content $Csv
        }
        ($Row.tag, $Row.round, $Row.game, $Row.scale, $Row.build, $Row.total, $Row.cpu,
            $Row.load, $Row.wait, $Row.busy, $Row.exit, $Row.status, $Row.spacers, $Row.coreBase) -join ',' |
            Add-Content $Csv
    }

    # Paired rounds: A then B in odd rounds, B then A in even rounds. $Exes maps A/B to the hosts, $Apis to their APIs.
    function Invoke-GpuRounds($Exes, $Apis, [string[]]$GameSet, [int[]]$ScaleSet, [int]$RoundCount, [string]$Prefix, [string]$Csv) {
        $rows = [System.Collections.Generic.List[object]]::new()
        for ($r = 1; $r -le $RoundCount; $r++) {
            foreach ($g in $GameSet) {
                foreach ($sc in $ScaleSet) {
                    foreach ($side in $(if ($r % 2) { 'A', 'B' } else { 'B', 'A' })) {
                        $row = Invoke-GpuRun $side $Exes[$side] $g $sc "$Prefix$g-${sc}x-$side-r$r" $Apis[$side]
                        $row | Add-Member round $r
                        $row | Add-Member status 'used'
                        $rows.Add($row)
                        Write-GpuRow $row $Csv
                        Write-Host ("{0}r{1} {2,-8} {3}x {4}: total {5,7:n3}  cpu {6,7:n3} ms/frame{7}" -f $Prefix, $r, $g, $sc, $side, $row.total, $row.cpu,
                            (Get-GpuRunNote $row))
                    }
                }
            }
        }
        return ,$rows
    }

    # Re-runs a run that failed (non-zero exit, no timing line or not on the renderer timed), started on a busy machine
    # (load above MaxLoad after QuietWaitSeconds), or lies more than OutlierPercent from its cell's median total (median
    # of the cell's quiet runs), up to MaxReruns times each; the last try is used in its round. Rejected runs go to
    # $Rejected.
    function Invoke-GpuReruns($Rows, $Exes, $Apis, [string[]]$GameSet, [int[]]$ScaleSet, [string]$Prefix, $Rejected) {
        foreach ($g in $GameSet) {
            foreach ($sc in $ScaleSet) {
                foreach ($side in 'A', 'B') {
                    $cell = @($Rows | Where-Object { $_.game -eq $g -and $_.scale -eq $sc -and $_.build -eq $side -and $_.status -eq 'used' })
                    $quiet = @($cell | Where-Object { -not $_.busy -and (Test-GpuRunValid $_) })
                    $med = Get-PerfMedian ([double[]]@($(if ($quiet.Count) { $quiet.total } else { $cell.total })))
                    foreach ($run in $cell) {
                        $try = 0
                        $current = $run
                        while ($try -lt $MaxReruns -and (-not (Test-GpuRunValid $current) -or $current.busy -or
                                [math]::Abs($current.total / $med - 1) * 100 -gt $OutlierPercent)) {
                            $try++
                            $current.status = 'rejected'
                            $Rejected.Add($current)
                            $redo = Invoke-GpuRun $side $Exes[$side] $g $sc "$Prefix$g-${sc}x-$side-r$($run.round)-rerun$try" $Apis[$side]
                            $redo | Add-Member round $run.round
                            $redo | Add-Member status 'used'
                            $Rows.Add($redo)
                            Write-Host ("{0}rerun r{1} {2,-8} {3}x {4}: {5:n3} -> {6:n3} ms/frame (median {7:n3}){8}" -f $Prefix, $run.round, $g, $sc, $side,
                                $current.total, $redo.total, $med, (Get-GpuRunNote $redo))
                            $current = $redo
                        }
                    }
                }
            }
        }
    }

    # Per game x scale: the paired B/A ratios of total and cpu over the rounds with a valid A and B run (pairs). A case
    # fails on a slowdown of FailPercent or more in either metric, or with fewer pairs than rounds.
    function Get-GpuSummary($Rows, [string[]]$GameSet, [int[]]$ScaleSet, [int]$RoundCount) {
        foreach ($g in $GameSet) {
            foreach ($sc in $ScaleSet) {
                $s = [ordered]@{ game = $g; scale = $sc }
                $used = @($Rows | Where-Object { $_.game -eq $g -and $_.scale -eq $sc -and $_.status -eq 'used' -and (Test-GpuRunValid $_) })
                foreach ($side in 'A', 'B') {
                    $s["${side}_total"] = [math]::Round((Get-PerfMedian ([double[]]@($used | Where-Object build -eq $side | ForEach-Object total))), 3)
                }
                $pairs = @(foreach ($r in @($used | ForEach-Object round | Sort-Object -Unique)) {
                        $ra = $used | Where-Object { $_.round -eq $r -and $_.build -eq 'A' } | Select-Object -First 1
                        $rb = $used | Where-Object { $_.round -eq $r -and $_.build -eq 'B' } | Select-Object -First 1
                        if ($ra -and $rb) { [pscustomobject]@{ total = $rb.total / $ra.total; cpu = $rb.cpu / $ra.cpu } }
                    })
                foreach ($metric in 'total', 'cpu') {
                    $ratios = [double[]]@($pairs | ForEach-Object $metric)
                    $v = if ($FreshCopies) { Get-PerfMedianVerdict $ratios } else { Get-PerfRatioVerdict $ratios }
                    foreach ($k in 'change', 'min', 'max', 'spread', 'sameSign', 'verdict') { $s["${metric}_$k"] = $v.$k }
                }
                $s.pairs = $pairs.Count
                $s.fails = (Test-GpuCaseSlower $s) -or $pairs.Count -lt $RoundCount
                [pscustomobject]$s
            }
        }
    }

    $csv = Join-Path $Out 'gpu_measure.csv'
    $sw = [Diagnostics.Stopwatch]::StartNew()

    # One discarded run per build (caches, disc image, shader and pipeline caches, clocks).
    foreach ($side in 'A', 'B') {
        $warm = Invoke-GpuRun $side $vkhost[$side] $gameList[0] $scaleList[0] "warmup-$side" $apis[$side]
        Write-Host "warm-up run $side done (discarded)$(Get-GpuRunNote $warm)"
    }

    $rejected = [System.Collections.Generic.List[object]]::new()
    $selfCheckResult = $null
    if ($SelfCheck) {
        $scExes = @{ A = $vkhost.A; B = $vkhost.A }
        $scApis = @{ A = $apis.A; B = $apis.A }
        $scCsv = Join-Path $Out 'selfcheck.csv'
        $scRows = Invoke-GpuRounds $scExes $scApis $scGames $scaleList $SelfCheckRounds 'selfcheck-' $scCsv
        Invoke-GpuReruns $scRows $scExes $scApis $scGames $scaleList 'selfcheck-' $rejected
        Remove-Item -LiteralPath $scCsv
        $scRows | ForEach-Object { Write-GpuRow $_ $scCsv }
        $selfCheckResult = @(Get-GpuSummary $scRows $scGames $scaleList $SelfCheckRounds)
        $selfCheckResult | Export-Csv (Join-Path $Out 'selfcheck-summary.csv') -NoTypeInformation
        $selfCheckResult | Format-Table game, scale, A_total, total_change, total_min, total_max, total_spread, cpu_change, cpu_min, cpu_max, cpu_spread, pairs -AutoSize | Out-String | Write-Host
        # A cell without a result (verdict n/a, spread NaN) or with a round missing must fail too: the maximum below
        # skips NaN.
        $scMissing = @($selfCheckResult | Where-Object { $_.pairs -lt $SelfCheckRounds -or $_.total_verdict -eq 'n/a' -or
                [double]::IsNaN($_.total_spread) -or [double]::IsNaN($_.cpu_spread) } | ForEach-Object { "$($_.game) $($_.scale)x" })
        if ($scMissing.Count) {
            Write-Host "SELF-CHECK FAILED: no complete A vs A result for $($scMissing -join ', ') (fewer than $SelfCheckRounds valid pairs, and at least two are needed; see logs)" -ForegroundColor Red
            exit 3
        }
        $worst = ($selfCheckResult | ForEach-Object { $_.total_spread; $_.cpu_spread } | Measure-Object -Maximum).Maximum
        if ($worst -gt $SelfCheckLimit) {
            Write-Host ("SELF-CHECK FAILED: A vs A paired spread {0:n2} % > {1} % (total or cpu): the machine is too noisy to measure" -f $worst, $SelfCheckLimit) -ForegroundColor Red
            exit 3
        }
        Write-Host ("self-check OK: A vs A paired spread of total and of cpu at most {0:n2} %" -f $worst) -ForegroundColor Green
    }

    $rows = Invoke-GpuRounds $vkhost $apis $gameList $scaleList $Rounds '' $csv
    Invoke-GpuReruns $rows $vkhost $apis $gameList $scaleList '' $rejected
    Remove-Item -LiteralPath $csv
    $rows | ForEach-Object { Write-GpuRow $_ $csv }
    $rejected | ForEach-Object { Write-GpuRow $_ (Join-Path $Out 'rejected.csv') }
    if ($FreshCopies -and (Test-Path -LiteralPath $copies)) { Remove-Item -LiteralPath $copies -Recurse -Force }
    $sw.Stop()

    $summary = @(Get-GpuSummary $rows $gameList $scaleList $Rounds)
    $summary | Export-Csv (Join-Path $Out 'gpu_measure-summary.csv') -NoTypeInformation
    $slow = @($summary | Where-Object { Test-GpuCaseSlower $_ })
    $short = @($summary | Where-Object { $_.pairs -lt $Rounds })
    $f = { param($v) if ($v -is [double] -and [double]::IsNaN($v)) { '-' } else { '{0:n2}' -f $v } }
    $busy = @($rows | Where-Object { $_.status -eq 'used' -and $_.busy }).Count
    # Without -Api: the Vulkan timing's text as it always was.
    $text = Get-GpuMeasureApiText $prov.A.commit $prov.B.commit $apis.A $apis.B
    $rule = 'Verdict faster/SLOWER needs the same sign in >= 80 % of the rounds.'
    if ($FreshCopies) {
        $rule = 'Verdict by the median alone (-FreshCopies): SLOWER above 0 %, faster below 0 %, noise at ' +
            'exactly 0 % (no same-sign rule).'
    }
    $md = @($text.title, '',
        "$Rounds paired rounds (A,B / B,A alternating), $($text.ran), in game from the recon states, $Frames frames per case after the window's warmup, CPUs $($prov.affinityCpus) at High priority, $power. GPU: $($prov.gpu). Wall $([math]::Round($sw.Elapsed.TotalMinutes)) min; $($rejected.Count) runs rejected and re-run (failed, started above $MaxLoad % background load, or > $OutlierPercent % from the cell median; self-check included); $busy used runs still started above $MaxLoad %.", '',
        "$($text.metric), medians over the rounds in the A and B columns. Change = median over rounds of B/A - 1, [min..max] over the rounds. $rule A case fails (FAIL) when total or cpu is SLOWER by $FailPercent % or more, or with fewer than $Rounds valid pairs (rounds with a valid A and B run). A run is valid when the host exits 0, prints its timing line and $($text.valid).", '')
    if ($text.mixed) { $md += @($text.mixed, '') }
    if ($FreshCopies) {
        $md += @(("Fresh copies: before every run (warm-up and re-runs included) its build's brimir_vkhost.exe, the " +
                "DLLs beside it, the core and provenance.json were copied into a new directory under $Out\copies, " +
                'and this script mapped 0-3 further copies of the core as images (spacers; the number drawn from ' +
                "a random generator seeded $spacerSeed) so that the run's core lands at another base; the copy " +
                'ran, then the spacers were released and the directory removed. Each run so has its own image of ' +
                "the core (its own section and physical pages; gpu_measure.csv's spacers and coreBase give the " +
                'spacers and the base of each run). The flip fixed per DLL image within a session (R-4a-3) is so ' +
                'no longer fixed per build, and the median follows the code''s effect.'), '')
        # Per game x scale case, as the gate's re-measure counts them (Get-GateCoreBases).
        $md += 'Core bases of the used runs, per case:'
        foreach ($g in $gameList) {
            foreach ($sc in $scaleList) {
                $seen = foreach ($side in 'A', 'B') {
                    $bases = @($rows | Where-Object { $_.game -eq $g -and $_.scale -eq $sc -and $_.build -eq $side -and
                            $_.status -eq 'used' -and $_.coreBase } | ForEach-Object coreBase | Sort-Object -Unique)
                    "${side}: $($bases.Count) distinct$(if ($bases.Count) { " ($($bases -join ', '))" })"
                }
                $md += "- $g ${sc}x: $($seen -join ', ')"
            }
        }
        $md += ''
    }
    foreach ($side in 'A', 'B') {
        $p = $prov[$side]
        $st = if ($null -eq $p.status) { '(no provenance.json)' } elseif ($p.status) { 'DIRTY: ' + (($p.status -split "`r?`n" | Where-Object { $_ }) -join '; ') } else { 'clean' }
        $md += "${side}: $($p.commit), ``git status --porcelain`` at build: $st$(if ($p.warning) { "; WARNING: $($p.warning)" }); $($p.vkhost) $($p.vkhostSha256); $(if ($p.coreSha256) { "$($p.core) $($p.coreSha256)" } else { 'no brimir_libretro.dll found beside the host or in ..\lib' })"
        $md += ''
    }
    if ($selfCheckResult) {
        $md += "Self-check A vs A ($SelfCheckRounds rounds): " + (($selfCheckResult | ForEach-Object { "$($_.game) $($_.scale)x total $(& $f $_.total_change) % [$(& $f $_.total_min)..$(& $f $_.total_max)], cpu $(& $f $_.cpu_change) % [$(& $f $_.cpu_min)..$(& $f $_.cpu_max)]" }) -join '; ')
        $md += ''
    }
    $md += @('| game | scale | A total | B total | total change % [min..max] | same sign | total verdict | cpu change % [min..max] | same sign | cpu verdict | pairs | result |',
        '|---|---|---|---|---|---|---|---|---|---|---|---|')
    $md += $summary | ForEach-Object {
        "| $($_.game) | $($_.scale)x | $(& $f $_.A_total) | $(& $f $_.B_total) | $(& $f $_.total_change) [$(& $f $_.total_min)..$(& $f $_.total_max)] | $($_.total_sameSign) | $($_.total_verdict) | $(& $f $_.cpu_change) [$(& $f $_.cpu_min)..$(& $f $_.cpu_max)] | $($_.cpu_sameSign) | $($_.cpu_verdict) | $($_.pairs) | $(if ($_.fails) { 'FAIL' } else { '' }) |"
    }
    if ($rejected.Count) {
        $md += @('', ('Rejected runs: ' + (($rejected | ForEach-Object { "$($_.tag) $(& $f $_.total)" }) -join ', ')))
    }
    $md | Set-Content (Join-Path $Out 'gpu_measure.md') -Encoding utf8
    $md | Write-Host
    Write-Host ("{0} runs in {1:n1} min; results in {2}" -f $rows.Count, $sw.Elapsed.TotalMinutes, $Out)
    $case = { param($list) ($list | ForEach-Object { "$($_.game) $($_.scale)x" }) -join ', ' }
    if ($slow.Count) { Write-Host "FAILED: SLOWER by $FailPercent % or more: $(& $case $slow)" -ForegroundColor Red }
    if ($short.Count) { Write-Host "NOT MEASURED: fewer than $Rounds valid pairs for $(& $case $short) (runs failed, printed no timing line or were not on the $rendererName renderer; see logs)" -ForegroundColor Red }
    if ($text.mixed) { Write-Host $text.mixed -ForegroundColor Yellow }
    # An unmeasured case decides: the run is incomplete, whatever the measured cases show.
    if ($short.Count) { exit 2 }
    if ($slow.Count) { exit 1 }
    exit 0
} catch {
    Write-Host "gpu_measure.ps1 error: $_" -ForegroundColor Red
    Write-Host $_.ScriptStackTrace
    # The fresh copies of a run that stopped (each run removes its own; this is the directory they were made in).
    if ($FreshCopies -and $copies -and (Test-Path -LiteralPath $copies)) {
        Remove-Item -LiteralPath $copies -Recurse -Force -ErrorAction SilentlyContinue
    }
    exit 2
}
