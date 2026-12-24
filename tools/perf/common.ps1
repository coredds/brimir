# Shared by baseline.ps1, prove.ps1, measure.ps1, gpu_measure.ps1, gpu_probe.ps1, gpu_hash_runs.ps1 and
# regression_gate.ps1 (dot-sourced; gate_lib.ps1 and tests\perf.Tests.ps1 use it too): the recon windows, scratch system
# directories, build provenance, the timing pieces (CPU load, affinity mask, the pinned run on a quiet machine, paired
# verdict, the slowdown rule), brimir_vkhost's arguments, the check that its run stayed on the GPU or the software
# renderer and the figures of its --probe and --probe-passes summaries. See tools/perf/README.md.

# Decimal points in CSV and markdown whatever the host locale.
[cultureinfo]::CurrentCulture = [cultureinfo]::InvariantCulture

$PerfRepo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$PerfScratch = Join-Path $env:TEMP 'opencode'
$BiosFiles = @{ us = 'mpr-17933.bin'; jp = 'Sega Saturn BIOS v1.01 (JAP).bin' }

# The recon windows (records report.md "Content and windows"): BIOS region, disc image, recon state, warmup frames.
# bios runs the US BIOS menu with no disc; every other window loads states\<name>.state and the RTC file in sys\<name>.
$PerfWindows = [ordered]@{
    bios    = @{ region = 'us'; game = ''; warmup = 300 }
    rally   = @{ region = 'us'; game = 'Sega Rally Championship (USA).chd'; warmup = 1000 }
    vf2     = @{ region = 'jp'; game = 'Virtua Fighter 2 (Japan) (Rev B).chd'; warmup = 120 }
    burning = @{ region = 'us'; game = 'Burning Rangers (USA).chd'; warmup = 120 }
    pdz     = @{ region = 'us'; game = 'Panzer Dragoon II Zwei (USA).chd'; warmup = 120 }
    megamix = @{ region = 'us'; game = 'Fighters Megamix (USA).chd'; warmup = 120 }
    gh      = @{ region = 'us'; game = 'Guardian Heroes (USA).chd'; warmup = 120 }
    sfz3    = @{ region = 'jp'; game = 'Street Fighter Zero 3 (Japan).chd'; warmup = 120 }
    astal   = @{ region = 'us'; game = 'Astal (USA) (1S).chd'; warmup = 120 }
}

# threaded = the core's default; unthr = --no-threaded-vdp.
$PerfModes = [ordered]@{ thr = @(); unthr = @('--no-threaded-vdp') }

function Select-PerfWindows([string]$List) {
    if (-not $List) { return @($PerfWindows.Keys) }
    $names = $List.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ }
    foreach ($n in $names) {
        if (-not $PerfWindows.Contains($n)) { throw "Unknown window '$n' (known: $($PerfWindows.Keys -join ', '))" }
    }
    return @($names)
}

function Select-PerfModes([string]$List) {
    $names = $List.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ }
    foreach ($n in $names) {
        if (-not $PerfModes.Contains($n)) { throw "Unknown mode '$n' (known: thr, unthr)" }
    }
    return @($names)
}

function Assert-PerfInputs([string]$Records, [string]$Roms, [string]$BiosDir, [string[]]$Windows) {
    foreach ($r in $BiosFiles.Values) {
        if (-not (Test-Path -LiteralPath (Join-Path $BiosDir $r))) { throw "Missing BIOS image: $(Join-Path $BiosDir $r)" }
    }
    foreach ($n in $Windows) {
        $w = $PerfWindows[$n]
        if (-not $w.game) { continue }
        foreach ($p in @((Join-Path $Roms $w.game), (Join-Path $Records "states\$n.state"), (Join-Path $Records "sys\$n"))) {
            if (-not (Test-Path -LiteralPath $p)) { throw "Missing input for window ${n}: $p" }
        }
    }
}

# A fresh scratch system directory for one run: the window's BIOS image (copied, the original is never opened for
# writing) and its RTC file(s). Fresh per run because the core may write the RTC file back on exit.
function New-PerfSysDir([string]$Dir, [string]$Window, [string]$Records, [string]$BiosDir) {
    if (Test-Path -LiteralPath $Dir) { Remove-Item -LiteralPath $Dir -Recurse -Force }
    New-Item -ItemType Directory -Force $Dir | Out-Null
    $w = $PerfWindows[$Window]
    $bios = Join-Path $Dir $BiosFiles[$w.region]
    Copy-Item -LiteralPath (Join-Path $BiosDir $BiosFiles[$w.region]) -Destination $bios
    if ($w.game) {
        Get-ChildItem -LiteralPath (Join-Path $Records "sys\$Window") -File | Copy-Item -Destination $Dir
    }
    return $bios
}

# brimir_bench arguments for a window (without --frames and mode options). -NoWarmup: --warmup 0 (prove.ps1 hashes
# every frame from the state load or boot; it adds the window's warmup to --frames).
function Get-PerfBenchArgs([string]$Window, [string]$SysDir, [string]$Bios, [string]$Records, [string]$Roms, [switch]$NoWarmup) {
    $w = $PerfWindows[$Window]
    $a = @('--bios', $Bios)
    if ($w.game) {
        $a += @('--game', (Join-Path $Roms $w.game), '--system-dir', $SysDir, '--state', (Join-Path $Records "states\$Window.state"))
    }
    $a += @('--warmup', $(if ($NoWarmup) { '0' } else { "$($w.warmup)" }))
    return $a
}

function Get-PerfBench([string]$BinDir) {
    $exe = Join-Path $BinDir 'brimir_bench.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw "No brimir_bench.exe in $BinDir" }
    return (Resolve-Path -LiteralPath $exe).Path
}

# Provenance of a bin directory: the provenance.json written by baseline.ps1 when present, plus the bench's SHA-256.
function Get-PerfProvenance([string]$BinDir) {
    $exe = Get-PerfBench $BinDir
    $info = [ordered]@{ binDir = (Resolve-Path -LiteralPath $BinDir).Path; benchSha256 = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash }
    $prov = Join-Path $BinDir 'provenance.json'
    if (Test-Path -LiteralPath $prov) {
        $p = Get-Content -LiteralPath $prov -Raw | ConvertFrom-Json
        $info.commit = $p.commit
        $info.dirty = [bool]$p.status
        $info.status = [string]$p.status # `git status --porcelain` of the source when it was built
        $info.config = $p.cmake
        if ($p.files.'brimir_bench.exe' -and $p.files.'brimir_bench.exe' -ne $info.benchSha256) {
            $info.warning = 'brimir_bench.exe changed since provenance.json was written'
        }
    } else {
        $info.commit = '(no provenance.json)'
    }
    return [pscustomobject]$info
}

# Which build a brimir_vkhost run is: the host and the core it loads (beside it, else ..\lib, as the host looks for
# it), each with its path and SHA-256, and the commit of the provenance.json written by baseline.ps1 when present.
function Get-PerfHostProvenance([string]$Exe) {
    $dir = Split-Path $Exe
    $info = [ordered]@{ vkhost = $Exe; vkhostSha256 = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash }
    $core = Join-Path $dir 'brimir_libretro.dll'
    if (-not (Test-Path -LiteralPath $core)) { $core = [IO.Path]::GetFullPath((Join-Path $dir '..\lib\brimir_libretro.dll')) }
    if (Test-Path -LiteralPath $core) {
        $info.core = $core
        $info.coreSha256 = (Get-FileHash -LiteralPath $core -Algorithm SHA256).Hash
    }
    $built = Join-Path $dir 'provenance.json'
    if (Test-Path -LiteralPath $built) {
        $p = Get-Content -LiteralPath $built -Raw | ConvertFrom-Json
        $info.commit = $p.commit
        $info.status = [string]$p.status # `git status --porcelain` of the source when it was built
        $sha = @{ 'brimir_vkhost.exe' = $info.vkhostSha256; 'brimir_libretro.dll' = $info.coreSha256 }
        $changed = @($sha.Keys | Sort-Object | Where-Object { $sha[$_] -and $p.files.$_ -and $p.files.$_ -ne $sha[$_] })
        if ($changed.Count) { $info.warning = "$($changed -join ', ') changed since provenance.json was written" }
    } else {
        $info.commit = '(no provenance.json)'
    }
    return [pscustomobject]$info
}

function Get-PerfMedian([double[]]$Values) {
    $s = @($Values | Where-Object { -not [double]::IsNaN($_) } | Sort-Object)
    if ($s.Count -eq 0) { return [double]::NaN }
    if ($s.Count % 2) { return $s[[int][math]::Floor($s.Count / 2)] }
    return ($s[$s.Count / 2 - 1] + $s[$s.Count / 2]) / 2
}

# The $P quantile (0 to 1) of $Values without their NaNs, linear between the two closest ranks (R's type 7, Excel's
# PERCENTILE.INC: 0.5 is Get-PerfMedian's); NaN without values.
function Get-PerfQuantile([double[]]$Values, [double]$P) {
    $s = @($Values | Where-Object { -not [double]::IsNaN($_) } | Sort-Object)
    if ($s.Count -eq 0) { return [double]::NaN }
    $h = ($s.Count - 1) * $P
    $lo = [int][math]::Floor($h)
    $hi = [math]::Min($lo + 1, $s.Count - 1)
    return $s[$lo] + ($h - $lo) * ($s[$hi] - $s[$lo])
}

if (-not ('PerfCpu' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PerfCpu {
    [DllImport("kernel32.dll")] static extern bool GetSystemTimes(out long idle, out long kernel, out long user);
    // Share of all logical CPUs busy over `ms` milliseconds (kernel time includes idle time).
    public static double Load(int ms) {
        long i0, k0, u0, i1, k1, u1;
        GetSystemTimes(out i0, out k0, out u0);
        System.Threading.Thread.Sleep(ms);
        GetSystemTimes(out i1, out k1, out u1);
        double total = (k1 - k0) + (u1 - u0);
        return total > 0 ? 100.0 * (1.0 - (i1 - i0) / total) : 0.0;
    }
}
'@
}

function Format-PerfArg([string]$s) {
    if ($s -match '[\s"]') { return '"' + ($s -replace '"', '\"') + '"' }
    return $s
}

# The affinity mask of a timed run: the hex mask given, else one logical CPU per physical core without CPU 0's core
# (Windows numbers SMT siblings next to each other, so even CPUs are one per physical core).
function Get-PerfAffinityMask([string]$Affinity) {
    if ($Affinity) { return [Convert]::ToInt64($Affinity, 16) }
    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $logical = [int]$cpu.NumberOfLogicalProcessors
    $cores = [int]$cpu.NumberOfCores
    $mask = 0L
    if ($logical -eq 2 * $cores) { for ($c = 1; $c -lt $cores; $c++) { $mask = $mask -bor (1L -shl (2 * $c)) } }
    else { for ($c = 1; $c -lt $logical; $c++) { $mask = $mask -bor (1L -shl $c) } }
    return $mask
}

# Waits for a quiet machine (other processes' CPU use <= MaxLoad %) for up to WaitSeconds, returns the last load sample.
# -RequireQuiet: throws instead when the machine stays busy.
function Wait-PerfQuiet([double]$MaxLoad, [int]$WaitSeconds, [switch]$RequireQuiet) {
    $deadline = (Get-Date).AddSeconds($WaitSeconds)
    while ($true) {
        $load = [PerfCpu]::Load(1000)
        if ($load -le $MaxLoad -or (Get-Date) -gt $deadline) { break }
    }
    if ($load -gt $MaxLoad -and $RequireQuiet) { throw ("Machine busy: {0:n1} % CPU used by other processes" -f $load) }
    return $load
}

# One timed run: waits for a quiet machine (Wait-PerfQuiet), then runs $Exe pinned to $Mask at High priority. Returns
# its exit code, stdout and stderr, the load sample before the start, the seconds waited and whether it started busy.
# -ModuleName: also where the run mapped that module (moduleBase, '0x...'; '' when it never showed up), read from the
# process once it loaded it; for hosts too old to log their core's base (gpu_measure.ps1 -FreshCopies).
function Invoke-PerfPinnedRun([string]$Exe, [string[]]$Arguments, [long]$Mask, [double]$MaxLoad, [int]$WaitSeconds,
    [switch]$RequireQuiet, [string]$ModuleName = '') {
    $waitStart = Get-Date
    $load = Wait-PerfQuiet $MaxLoad $WaitSeconds -RequireQuiet:$RequireQuiet
    $wait = [math]::Round(((Get-Date) - $waitStart).TotalSeconds, 1)
    $psi = [Diagnostics.ProcessStartInfo]::new($Exe, (($Arguments | ForEach-Object { Format-PerfArg $_ }) -join ' '))
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $proc = [Diagnostics.Process]::Start($psi)
    try {
        $proc.ProcessorAffinity = [IntPtr]$Mask
        $proc.PriorityClass = [Diagnostics.ProcessPriorityClass]::High
    } catch {
        if (-not $proc.HasExited) { throw } # a process that has already exited is a failed run, not a script error
    }
    $stdout = $proc.StandardOutput.ReadToEndAsync()
    $stderr = $proc.StandardError.ReadToEndAsync()
    $moduleBase = ''
    if ($ModuleName) {
        $deadline = (Get-Date).AddSeconds(30)
        while (-not $moduleBase -and -not $proc.HasExited -and (Get-Date) -lt $deadline) {
            try {
                $proc.Refresh()
                $mod = @($proc.Modules | Where-Object { $_.ModuleName -eq $ModuleName }) | Select-Object -First 1
                if ($mod) { $moduleBase = '0x{0:x}' -f $mod.BaseAddress.ToInt64() }
            } catch {} # the module list cannot be read while the process starts or exits
            if (-not $moduleBase) { Start-Sleep -Milliseconds 20 }
        }
    }
    $proc.WaitForExit()
    return [pscustomobject]@{
        exit = $proc.ExitCode; stdout = $stdout.Result; stderr = $stderr.Result
        load = [math]::Round($load, 1); wait = $wait; busy = $load -gt $MaxLoad; moduleBase = $moduleBase
    }
}

# Why the log (stderr) of a brimir_vkhost --vulkan run does not show the whole run on the GPU renderer with VDP1 on
# the GPU at $Scale; '' when it does. A run that fell back still exits 0 with a timing line, and at 1x its frames are
# the GPU renderer's, so only the log tells. The core logs "VDP1 on the GPU: ..." once per GPU renderer with VDP1 on
# the GPU when it detaches (none: the software renderer or VDP1 in software; two: a second renderer after a context
# reset), a line when the renderer leaves or cannot attach, and "Internal resolution: frames at Mx (requested Nx)" for
# each scale its frames have (M below N: the scale could not be allocated). A run whose VDP1 upscaling went off (the
# N x sprite surface or layers could not be allocated, or were freed when the GPU ran short of memory) keeps both
# renderers and its "frames at Nx" with VDP1 drawn at 1x: the core logs "VDP1 upscaling off at ..." or "VDP1 upscaling:
# the Nx sprite surface could not be allocated ..." (gpu_vdp_renderer_core.cpp).
function Get-PerfGpuFallback([string]$Log, [int]$Scale) {
    $left = [regex]::Match($Log, 'Vulkan VDP2 renderer (off|unavailable)[^\r\n]*|VDP1 on the GPU unavailable[^\r\n]*|' +
        'VDP1 upscaling(: the \d+x sprite surface could not be allocated| off at)[^\r\n]*')
    if ($left.Success) { return $left.Value }
    $renderers = [regex]::Matches($Log, 'VDP1 on the GPU: \d+ ops-only submits').Count
    if ($renderers -ne 1) { return "$renderers 'VDP1 on the GPU: ...' summary lines (1 for a run on one GPU renderer with VDP1 on the GPU)" }
    $scales = @([regex]::Matches($Log, 'Internal resolution: frames at (\d+)x \(requested (\d+)x\)'))
    if (-not $scales.Count) { return "no 'Internal resolution: frames at' line" }
    $other = $scales | Where-Object { $_.Groups[1].Value -ne "$Scale" -or $_.Groups[2].Value -ne "$Scale" } | Select-Object -First 1
    if ($other) { return "$($other.Value), not ${Scale}x" }
    return ''
}

# Why the log (stderr) of a brimir_vkhost --opengl run does not show the whole run on the OpenGL VDP renderer with VDP1
# on the GPU and the compute frame output at $Scale; '' when it does. A run that fell back (software frames through the
# frontend's framebuffer, the draw-only output, no context, VDP1 in software) still exits 0 with a timing line. The
# core logs "OpenGL frame output ready", "OpenGL VDP2 renderer active" and "OpenGL VDP1 renderer active (VDP1 on the
# GPU)" once per context (two: a context reset), its VDP1 statistics line "VDP1 on the GPU: ..." when such a renderer
# detaches, one of the degraded lines below when it leaves the compute path or VDP1 on the GPU, and "Internal
# resolution: frames at Mx (requested Nx)" for each scale its frames have; the host logs "recorded N frames (H
# hardware)". Above 1x (plan 4b) a run whose VDP1 upscaling went off keeps its "frames at Nx" with VDP1 drawn at 1x,
# so the core's "VDP1 upscaling off at ..." and "VDP1 upscaling: the Nx sprite surface could not be allocated ..."
# lines reject it, as in Get-PerfGpuFallback. -SoftwareVdp1: a --software-vdp1 case (VDP1 in software inside the
# OpenGL VDP renderer, as gpu_hash_runs.ps1's Vulkan cases of that name, which Get-PerfGpuFallback does not judge),
# which must show neither VDP1 line.
function Get-PerfGlFallback([string]$Log, [switch]$SoftwareVdp1, [int]$Scale = 1) {
    $left = [regex]::Match($Log, '(falling back to software|frontend video driver is not OpenGL|OpenGL context unusable|' +
        'using draw-only frame output|OpenGL frame output failed|OpenGL context still live|' +
        'OpenGL VDP2 renderer (unavailable|off)|VDP1 on the GPU unavailable|' +
        'VDP1 upscaling(: the \d+x sprite surface could not be allocated| off at))[^\r\n]*')
    if ($left.Success) { return $left.Value }
    foreach ($line in 'OpenGL frame output ready', 'OpenGL VDP2 renderer active') {
        $n = [regex]::Matches($Log, [regex]::Escape($line)).Count
        if ($n -ne 1) { return "$n '$line' lines (1 for a run on one OpenGL context)" }
    }
    $want = if ($SoftwareVdp1) { 0 } else { 1 }
    $where = if ($SoftwareVdp1) { 'in software' } else { 'on the GPU' }
    $case = "$want for a run on one OpenGL context with VDP1 $where"
    $vdp1 = 'OpenGL VDP1 renderer active (VDP1 on the GPU)'
    $n = [regex]::Matches($Log, [regex]::Escape($vdp1)).Count
    if ($n -ne $want) { return "$n '$vdp1' lines ($case)" }
    $n = [regex]::Matches($Log, 'VDP1 on the GPU: \d+ ops-only submits').Count
    if ($n -ne $want) { return "$n 'VDP1 on the GPU: ...' statistics lines ($case)" }
    $frames = [regex]::Match($Log, 'vkhost: recorded (\d+) frames \((\d+) hardware\)')
    if (-not $frames.Success) { return "no 'vkhost: recorded N frames' line" }
    if ($frames.Groups[1].Value -ne $frames.Groups[2].Value) { return "$($frames.Value): not every frame a hardware frame" }
    $scales = @([regex]::Matches($Log, 'Internal resolution: frames at (\d+)x \(requested (\d+)x\)'))
    if (-not $scales.Count) { return "no 'Internal resolution: frames at' line" }
    $other = $scales | Where-Object { $_.Groups[1].Value -ne "$Scale" -or $_.Groups[2].Value -ne "$Scale" } |
        Select-Object -First 1
    if ($other) { return "$($other.Value), not ${Scale}x" }
    return ''
}

# The mean and 99th percentile ({mean, p99}, doubles) of a brimir_vkhost --probe summary line
# ('vkhost: probe: <name> median .. max .. mean M p99 P'); $null without the line.
function Get-PerfProbeStat([string]$Log, [string]$Name) {
    $m = [regex]::Match($Log, 'vkhost: probe: ' + [regex]::Escape($Name) +
        ' +median [\d.]+ max [\d.]+ mean ([\d.]+) p99 ([\d.]+)')
    if (-not $m.Success) { return $null }
    return [pscustomobject]@{ mean = [double]$m.Groups[1].Value; p99 = [double]$m.Groups[2].Value }
}

# The same from a brimir_vkhost --probe-passes summary line ('vkhost: passes: <name> mean M median .. p99 P ...').
function Get-PerfPassStat([string]$Log, [string]$Name) {
    $m = [regex]::Match($Log, 'vkhost: passes: ' + [regex]::Escape($Name) +
        ' +mean ([\d.]+) median [\d.]+ p99 ([\d.]+)')
    if (-not $m.Success) { return $null }
    return [pscustomobject]@{ mean = [double]$m.Groups[1].Value; p99 = [double]$m.Groups[2].Value }
}

# gpu_probe.ps1's CSV row of one API x game x scale case: its cpu ms/frame ($Cpu), the {mean, p99} of its vdp1_gpu_us,
# frame_gpu_us and all_total ($Vdp1, $Frame, $Pass: Get-PerfProbeStat / Get-PerfPassStat, $null for none), and why it
# was rejected ($Why, every reason; none: accepted). A rejected case keeps no figure, whichever of its runs failed: a
# figure beside a rejection would read as measured.
function New-GpuProbeRow([string]$Api, [string]$Game, [int]$Scale, $Cpu, $Vdp1, $Frame, $Pass, [string[]]$Why) {
    $reason = @($Why | Where-Object { $_ }) -join '; '
    if ($reason) { $Cpu = $Vdp1 = $Frame = $Pass = $null }
    $f = { param($s, $k) if ($s) { $s.$k } else { '' } }
    return [pscustomobject][ordered]@{
        api = $Api; game = $Game; scale = $Scale
        cpu = if ($null -eq $Cpu) { '' } else { $Cpu }
        vdp1_gpu_mean = & $f $Vdp1 'mean'; vdp1_gpu_p99 = & $f $Vdp1 'p99'
        frame_gpu_mean = & $f $Frame 'mean'; frame_gpu_p99 = & $f $Frame 'p99'
        passes_mean = & $f $Pass 'mean'; passes_p99 = & $f $Pass 'p99'
        rejected = $reason
    }
}

# Why the log (stderr) of a brimir_vkhost run without --vulkan does not show the whole run on the software renderer;
# '' when it does. The core's device report names the renderer, and the host counts the hardware frames it recorded.
function Get-PerfSwFallback([string]$Log) {
    $report = [regex]::Match($Log, 'Device report: renderer (\S+?);')
    if (-not $report.Success) { return "no 'Device report: renderer' line" }
    if ($report.Groups[1].Value -ne 'software') { return "Device report: renderer $($report.Groups[1].Value), not software" }
    $frames = [regex]::Match($Log, 'vkhost: recorded \d+ frames \((\d+) hardware\)')
    if (-not $frames.Success) { return "no 'vkhost: recorded N frames' line" }
    if ($frames.Groups[1].Value -ne '0') { return "$($frames.Groups[1].Value) hardware frames recorded" }
    return ''
}

# gpu_measure.ps1's brimir_vkhost arguments for one timed run on $HostApi: vulkan (the Vulkan renderer with VDP1 on the
# GPU at internal resolution $Scale; those the script always ran, the gate's vk-speed), opengl (the OpenGL renderer
# with VDP1 on the GPU at internal resolution $Scale, VDP1 upscaling at the core's default) or software (no hardware
# context offered, so the core runs its software renderer, which has no internal resolution). In game from $State
# after $Warmup frames, $Frames recorded.
function Get-GpuMeasureHostArgs([string]$HostApi, [string]$Bios, [string]$Rom, [string]$State, [int]$Warmup, [int]$Frames, [int]$Scale = 1) {
    if ($HostApi -notin 'vulkan', 'opengl', 'software') { throw "Unknown API '$HostApi' (vulkan, opengl, software)" }
    if ($HostApi -eq 'software' -and $Scale -ne 1) { throw "The software renderer has no internal resolution (scale $Scale)" }
    $apiArgs = switch ($HostApi) {
        'vulkan' { @('--vulkan', '--gpu-vdp1', '--no-validation') }
        'opengl' { @('--opengl', '--no-validation') }
        default { @() }
    }
    $a = @('--bios', $Bios, '--fixed-date') + $apiArgs + @('--hash', '--game', $Rom, '--load-state', $State,
        '--warmup', "$Warmup", '--frames', "$Frames")
    if ($Scale -gt 1) { $a += @('--internal-resolution', "$Scale") }
    return , $a
}

# gpu_measure.md's text that depends on the sides' APIs: the title, what ran, what the metrics are, when a run is valid,
# and for two different APIs (mixed) the note that the slowdown verdict is not a regression verdict ('' otherwise).
# Both Vulkan: the text the script always wrote.
function Get-GpuMeasureApiText([string]$CommitA, [string]$CommitB, [string]$ApiA, [string]$ApiB) {
    $ranText = @{
        vulkan = 'Vulkan (`--vulkan --gpu-vdp1 --no-validation`)'; opengl = 'OpenGL (`--opengl --no-validation`)'
        software = 'the software renderer through the core (no `--vulkan`)'
    }
    $metric = "total = ms/frame of the recorded frames with the host's readback of every frame (its wait for the GPU and its copy), cpu = without the readback; both are the host's means"
    if ($ApiA -eq 'vulkan' -and $ApiB -eq 'vulkan') {
        return [pscustomobject]@{
            title = "# gpu_measure: A $CommitA vs B $CommitB"; ran = $ranText.vulkan; mixed = ''; metric = $metric
            valid = 'its log shows the GPU renderer with VDP1 on the GPU at the case''s scale for the whole run'
        }
    }
    $mixed = ''
    if ($ApiA -ne $ApiB) {
        $mixed = "Mixed APIs: the verdicts, the FAIL column and the exit code apply the gate's slowdown rule across two different renderers (A $ApiA, B $ApiB); they are not a regression verdict, read the table. A self-check (-SelfCheck) covers A's API ($ApiA) only."
    }
    $gpuValid = 'Vulkan: VDP1 on the GPU at the case''s scale; OpenGL: the VDP2 renderer on the compute frame ' +
        'output, every frame a hardware frame at the case''s scale'
    $valid = "its log shows the whole run on the GPU renderer ($gpuValid)"
    if ($ApiA -eq 'software' -and $ApiB -eq 'software') {
        $valid = 'its log shows the software renderer and no hardware frame'
        $metric = "total = cpu = ms/frame of the recorded frames (no GPU readback on the software renderer); the host's means"
    } elseif ($ApiA -eq 'software' -or $ApiB -eq 'software') {
        $valid = "its log shows the whole run on its side's renderer ($gpuValid; software: the software renderer and " +
            'no hardware frame)'
    }
    return [pscustomobject]@{
        title = "# gpu_measure: A $CommitA ($ApiA) vs B $CommitB ($ApiB)"
        ran = if ($ApiA -eq $ApiB) { $ranText[$ApiA] } else { "A on $($ranText[$ApiA]), B on $($ranText[$ApiB])" }
        metric = $metric
        valid = $valid
        mixed = $mixed
    }
}

# The paired result of the rounds' B/A ratios: the median as a change in percent, its min..max over the rounds and a
# verdict that is faster/SLOWER only when at least 80 % of the ratios have the median's sign (n/a below two ratios).
function Get-PerfRatioVerdict([double[]]$Ratios) {
    $med = Get-PerfMedian $Ratios
    $change = 100 * ($med - 1)
    $sign = if ([double]::IsNaN($med)) { 0 } else { [math]::Sign($med - 1) } # [math]::Sign throws on NaN
    $same = @($Ratios | Where-Object { [math]::Sign($_ - 1) -eq $sign -and $sign -ne 0 }).Count
    $need = [math]::Ceiling(0.8 * $Ratios.Count)
    $verdict = if ($Ratios.Count -lt 2 -or [double]::IsNaN($med)) { 'n/a' }
        elseif ($same -ge $need -and $sign -lt 0) { 'faster' }
        elseif ($same -ge $need -and $sign -gt 0) { 'SLOWER' }
        else { 'noise' }
    $min = if ($Ratios.Count) { 100 * (($Ratios | Measure-Object -Minimum).Minimum - 1) } else { [double]::NaN }
    $max = if ($Ratios.Count) { 100 * (($Ratios | Measure-Object -Maximum).Maximum - 1) } else { [double]::NaN }
    return [pscustomobject]@{
        change = [math]::Round($change, 2)
        min = [math]::Round($min, 2)
        max = [math]::Round($max, 2)
        spread = [math]::Round($max - $min, 2)
        sameSign = "$same/$($Ratios.Count)"
        verdict = $verdict
    }
}

# Get-PerfRatioVerdict's result judged by the median alone, for runs on fresh copies of the builds (gpu_measure.ps1
# -FreshCopies): SLOWER for a median above 1, faster below 1, noise at exactly 1, n/a below two ratios. Each run there
# has its own image of the core, so the sfz3 flip (about +-3.7 %, fixed per DLL image within a session: R-4a-3) is no
# longer fixed per build; with it as per-run noise the 80 % same-sign rule would call even a real 2 % noise, while the
# median of 11 rounds follows the code's effect: a real slowdown clearly above the limit still fails, one at the limit
# only about half the time (the odds are in tools/perf/README.md). That holds while the flip strikes both sides alike;
# when it strikes one side only the median is pulled, so the gate's re-measure also needs Get-PerfLowerQuartileChange.
function Get-PerfMedianVerdict([double[]]$Ratios) {
    $v = Get-PerfRatioVerdict $Ratios
    $med = Get-PerfMedian $Ratios
    $v.verdict = if ($Ratios.Count -lt 2 -or [double]::IsNaN($med)) { 'n/a' }
        elseif ($med -gt 1) { 'SLOWER' }
        elseif ($med -lt 1) { 'faster' }
        else { 'noise' }
    return $v
}

# The lower-quartile ratio of runs on fresh copies of two builds (the gate's re-measure): each side's 25th percentile
# (Get-PerfQuantile) of its runs' $A and $B values, and B's over A's as a change in percent rounded as
# Get-PerfRatioVerdict's change (NaN when a side has no value). The sfz3 flip can strike one side's runs only (the
# stage 4b gate's re-measure: A slow in 5 of 11 runs, B in none), which pulls the median of the rounds' B/A ratios
# down by about half the flip; each side's fast runs, and so its lower quartile, stay where they are.
function Get-PerfLowerQuartileChange([double[]]$A, [double[]]$B) {
    $qa = Get-PerfQuantile $A 0.25
    $qb = Get-PerfQuantile $B 0.25
    $change = if ([double]::IsNaN($qa) -or [double]::IsNaN($qb) -or $qa -le 0) { [double]::NaN }
        else { [math]::Round(100 * ($qb / $qa - 1), 2) }
    return [pscustomobject]@{ a = $qa; b = $qb; change = $change }
}

# The core's module base a brimir_vkhost run logs ('vkhost: core module base 0x...'), as written; '' without the line.
function Get-PerfCoreBase([string]$Log) {
    $m = [regex]::Match($Log, 'vkhost: core module base (0x[0-9a-fA-F]+)')
    if ($m.Success) { return $m.Groups[1].Value }
    return ''
}

# The regression gate's rule: only a consistent slowdown (verdict SLOWER) of FailPercent or more fails.
function Test-PerfSlowdownFails([string]$Verdict, [double]$ChangePercent, [double]$FailPercent = 2) {
    return $Verdict -ceq 'SLOWER' -and $ChangePercent -ge $FailPercent
}
