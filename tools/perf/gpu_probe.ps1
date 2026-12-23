<#
.SYNOPSIS
  Collects the GPU times of one build for D14's speed record (plan 4b): per API x game x internal resolution one
  brimir_vkhost run with --probe, pinned at High priority on a quiet machine as gpu_measure.ps1's runs, with that
  script's host arguments (Get-GpuMeasureHostArgs) plus --probe:
    brimir_vkhost --bios <bios> --fixed-date (--vulkan --gpu-vdp1 | --opengl) --no-validation --hash --game <rom>
        --load-state <state> --warmup <the window's> --frames <Frames> [--internal-resolution <N>] --probe
  With -Passes, each Vulkan case has a second run with --probe-passes in place of --probe. One discarded run per API
  comes first (the first game at the first scale). The figures, from the host's summary lines (means and 99th
  percentiles over the recorded frames, in microseconds; cpu in ms/frame):
    vdp1_gpu_us   VDP1's GPU time per VDP2 frame (GPU timestamps around its record calls; Vulkan and OpenGL);
    frame_gpu_us  OpenGL only: the GPU wall time between two GL timestamps, one before a shown frame's record and one
                  after its draw (GlOutput's frame probe). The GPU writes a timestamp when it reaches it, so the span
                  includes any time the GPU sat idle inside it while the CPU was still recording: it is the GPU time
                  of the shown frame's record and draw (an upper bound for that work); VDP1 work recorded in sync
                  submits is in vdp1_gpu_us, so frame_gpu_us + vdp1_gpu_us bounds the frame's GPU time from above.
                  The spans the host keeps are shifted, usually by one frame (the first recorded frame logs the last
                  warmup frame's, the last frame's is logged at context_destroy and dropped), which does not matter
                  for the means;
    all_total     Vulkan with -Passes only: the GPU time of every VDP1 and VDP2 pass of a frame added up (no frame
                  output pass; a timestamp after each pass, which perturbs the timing a little);
    cpu           the probe run's own ms/frame without the host readback (the probe on; context only, D14's cpu
                  figures are gpu_measure.ps1's).
  Vulkan has no whole-frame GPU time: its vdp1_gpu_us and all_total are recorded beside OpenGL's frame_gpu_us with
  that caveat (R-4b-3), and D14's bar is judged on OpenGL's own figures only, on their means: the cpu mean (1x, 4x;
  gpu_measure.ps1's) and the frame_gpu_us mean (1x-4x). The 99th percentiles are reported, not held to the bar.
  A run is rejected (its reason in the rejected column) when it does not exit 0 with a timing line, when its log does
  not show the whole run on the GPU renderer with VDP1 on the GPU at the case's scale and VDP1 upscaling never
  switched off (Get-PerfGpuFallback, Get-PerfGlFallback -Scale), when the core logged no GPU timestamps, or when a
  figure the run is for has no summary line. A case with a rejected run has every figure left empty, those of its
  other run too (New-GpuProbeRow). Writes gpu_probe.csv (api, game, scale, cpu, vdp1_gpu_mean, vdp1_gpu_p99,
  frame_gpu_mean, frame_gpu_p99, passes_mean, passes_p99, rejected), gpu_probe.md, provenance.json and logs\ (each
  run's stderr); its earlier outputs in -Out are deleted first.
  Exit 0 every run gave its figures; 2 a script error, a missing ROM, BIOS, state or brimir_vkhost.exe (checked before
  the first run), or a rejected run.
.EXAMPLE
  tools\perf\gpu_probe.ps1 -Bin <bin dir> -Passes
  tools\perf\gpu_probe.ps1 -Bin <bin dir> -Api opengl -Games gh -Scales 1,4 -Frames 600
#>
param(
    [Parameter(Mandatory)][string]$Bin,
    [string[]]$Api = @('vulkan', 'opengl'),
    [string[]]$Games = @('rally', 'vf2', 'pdz', 'burning', 'gh', 'sfz3'),
    [string[]]$Scales = @('1', '2', '3', '4'),
    [int]$Frames = 1200,
    [switch]$Passes,                   # Vulkan: a second run per case with --probe-passes (all_total)
    [string]$Out = '',
    [string]$Affinity = '',            # hex mask; default: one logical CPU per physical core, without CPU 0's core
    [double]$MaxLoad = 5,              # % CPU used by others before a run
    [int]$QuietWaitSeconds = 120,
    [switch]$RequireQuiet,             # fail instead of running (flagged) when the machine stays busy
    [string]$Records = '',             # default: $env:BRIMIR_PERF_RECORDS, else gpu_measure.ps1's recon records
    [string]$Roms = 'F:\OneDrive\Roms\saturn',
    [string]$BiosDir = ''              # default: <repo>\tests\fixtures
)
$ErrorActionPreference = 'Stop'
try {
    . (Join-Path $PSScriptRoot 'common.ps1')
    if (-not $BiosDir) { $BiosDir = Join-Path $PerfRepo 'tests\fixtures' }
    if (-not $Records) {
        $Records = if ($env:BRIMIR_PERF_RECORDS) { $env:BRIMIR_PERF_RECORDS }
            else { Join-Path $PerfRepo 'docs\superpowers\records\2026-11-11-perf-recon' }
    }

    # A list parameter as names: 'a,b' in one string (pwsh -File) or an array.
    function Split-ProbeList([string[]]$List) {
        return @($List | ForEach-Object { $_.Split(',') } | ForEach-Object { $_.Trim() } | Where-Object { $_ } |
                Select-Object -Unique)
    }

    $apiList = @(Split-ProbeList $Api)
    if (-not $apiList.Count) { throw 'No API given (vulkan, opengl)' }
    foreach ($n in $apiList) {
        if ('vulkan', 'opengl' -cnotcontains $n) { throw "Unknown API '$n' (vulkan, opengl)" }
    }
    $known = @($PerfWindows.Keys | Where-Object { $PerfWindows[$_].game })
    $gameList = @(Split-ProbeList $Games)
    if (-not $gameList.Count) { throw "No game given (known: $($known -join ', '))" }
    foreach ($n in $gameList) {
        if ($known -notcontains $n) { throw "Unknown game '$n' (known: $($known -join ', '))" }
    }
    $scaleList = @(Split-ProbeList $Scales | ForEach-Object {
            $n = 0
            if (-not [int]::TryParse($_, [ref]$n) -or $n -lt 1 -or $n -gt 4) { throw "Invalid scale '$_' (1-4)" }
            $n
        })
    if (-not $scaleList.Count) { throw 'No scale given (1-4)' }
    if ($Frames -lt 1) { throw '-Frames must be at least 1' }
    # Every input before the first run: a missing file must fail the script, not a case an hour in.
    $exe = Join-Path $Bin 'brimir_vkhost.exe'
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing brimir_vkhost.exe: $exe" }
    $vkhost = (Resolve-Path -LiteralPath $exe).Path
    foreach ($g in $gameList) {
        $w = $PerfWindows[$g]
        foreach ($p in @((Join-Path $Roms $w.game), (Join-Path $BiosDir $BiosFiles[$w.region]),
                (Join-Path $Records "states\$g.state"))) {
            if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Missing input for game ${g}: $p" }
        }
    }
    if (-not $Out) { $Out = Join-Path $PerfScratch ("perf-gpu-probe\" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
    New-Item -ItemType Directory -Force $Out, (Join-Path $Out 'logs') | Out-Null
    $Out = (Resolve-Path -LiteralPath $Out).Path
    # Results of an earlier run into the same directory would read as this run's after an early exit.
    Remove-Item -Path (Join-Path $Out 'logs\*') -Recurse -Force
    'gpu_probe.csv', 'gpu_probe.md', 'provenance.json' | ForEach-Object { Join-Path $Out $_ } |
        Where-Object { Test-Path -LiteralPath $_ } | Remove-Item -Force

    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $mask = Get-PerfAffinityMask $Affinity
    $maskCpus = @(for ($c = 0; $c -lt 64; $c++) { if ($mask -band (1L -shl $c)) { $c } })
    $power = ((powercfg /getactivescheme) -join ' ').Trim()
    $gpus = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) (driver $($_.DriverVersion))" })
    $prov = [ordered]@{
        build = Get-PerfHostProvenance $vkhost
        cpu = "$($cpu.Name.Trim()) ($([int]$cpu.NumberOfCores) cores, $([int]$cpu.NumberOfLogicalProcessors) logical)"
        gpu = $gpus -join '; '
        affinity = ('0x{0:X}' -f $mask); affinityCpus = ($maskCpus -join ','); priority = 'High'
        powerScheme = $power; maxLoad = $MaxLoad; frames = $Frames; api = ($apiList -join ',')
        games = ($gameList -join ','); scales = ($scaleList -join ','); passes = [bool]$Passes
    }
    $prov | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out 'provenance.json') -Encoding utf8
    $b = $prov.build
    $dirty = if ($b.status) { '  DIRTY build (git status recorded in gpu_probe.md)' } else { '' }
    if ($b.warning) { $dirty += "  WARNING: $($b.warning)" }
    Write-Host "build: $($b.commit)  vkhost $($b.vkhostSha256.Substring(0, 16))  ($(Split-Path $vkhost))$dirty"
    Write-Host "CPU affinity $($prov.affinity) (CPUs $($prov.affinityCpus)), High priority; $power"
    Write-Host "out: $Out"

    # One pinned, High-priority run on a quiet machine with the host arguments of gpu_measure.ps1 plus $Extra; its
    # stderr goes to logs\<Tag>.txt.
    function Invoke-ProbeRun([string]$HostApi, [string]$Game, [int]$Scale, [string[]]$Extra, [string]$Tag) {
        $w = $PerfWindows[$Game]
        $hostArgParams = @{
            HostApi = $HostApi; Bios = (Join-Path $BiosDir $BiosFiles[$w.region]); Rom = (Join-Path $Roms $w.game)
            State = (Join-Path $Records "states\$Game.state"); Warmup = $w.warmup; Frames = $Frames; Scale = $Scale
        }
        $hostArgs = Get-GpuMeasureHostArgs @hostArgParams
        $hostArgs += $Extra
        $pinned = @{ Mask = $mask; MaxLoad = $MaxLoad; WaitSeconds = $QuietWaitSeconds; RequireQuiet = $RequireQuiet }
        $run = Invoke-PerfPinnedRun $vkhost $hostArgs @pinned
        Set-Content -LiteralPath (Join-Path $Out "logs\$Tag.txt") -Value $run.stderr
        return $run
    }

    # Why a run gives no figures ('' when it does): it failed, left the GPU renderer at $Scale or VDP1 upscaling, or
    # the core measured no GPU time. Its cpu ms/frame comes back in $Timing.
    function Get-ProbeRunProblem($Run, [string]$HostApi, [int]$Scale, [ref]$Timing) {
        if ($Run.exit -ne 0) { return "exit $($Run.exit)" }
        $m = [regex]::Match($Run.stderr, 'vkhost: timing: ([\d.]+) ms/frame \(([\d.]+) without the host readback\)')
        if (-not $m.Success) { return "no 'vkhost: timing:' line" }
        $Timing.Value = [double]$m.Groups[2].Value
        $fallback = if ($HostApi -eq 'opengl') { Get-PerfGlFallback $Run.stderr -Scale $Scale }
            else { Get-PerfGpuFallback $Run.stderr $Scale }
        if ($fallback) { return "not on the GPU renderer at ${Scale}x: $fallback" }
        $none = [regex]::Match($Run.stderr, '(VDP1|OpenGL) probe: no GPU timestamps[^\r\n]*')
        if ($none.Success) { return $none.Value }
        return ''
    }

    $csv = Join-Path $Out 'gpu_probe.csv'
    $sw = [Diagnostics.Stopwatch]::StartNew()
    # One discarded run per API (caches, disc image, shader and pipeline caches, clocks).
    foreach ($a in $apiList) {
        $warm = Invoke-ProbeRun $a $gameList[0] $scaleList[0] @('--probe') "warmup-$a"
        Write-Host "warm-up run $a done (discarded)$(if ($warm.exit) { "  EXIT $($warm.exit)" })"
    }

    $rows = [Collections.Generic.List[object]]::new()
    $busy = [Collections.Generic.List[string]]::new()
    foreach ($a in $apiList) {
        foreach ($g in $gameList) {
            foreach ($sc in $scaleList) {
                $tag = "$a-$g-${sc}x"
                $why = @()
                $timing = [double]::NaN
                $run = Invoke-ProbeRun $a $g $sc @('--probe') $tag
                if ($run.busy) { $busy.Add("$tag ($($run.load) %)") }
                $problem = Get-ProbeRunProblem $run $a $sc ([ref]$timing)
                $vdp1 = $null; $frame = $null; $pass = $null
                if ($problem) { $why += $problem } else {
                    $vdp1 = Get-PerfProbeStat $run.stderr 'vdp1_gpu_us'
                    if (-not $vdp1) { $why += "no 'vkhost: probe: vdp1_gpu_us' line" }
                    if ($a -eq 'opengl') {
                        $frame = Get-PerfProbeStat $run.stderr 'frame_gpu_us'
                        if (-not $frame) { $why += "no 'vkhost: probe: frame_gpu_us' line" }
                    }
                }
                if ($Passes -and $a -eq 'vulkan') {
                    $prun = Invoke-ProbeRun $a $g $sc @('--probe-passes') "$tag-passes"
                    if ($prun.busy) { $busy.Add("$tag-passes ($($prun.load) %)") }
                    $ignored = [double]::NaN
                    $pproblem = Get-ProbeRunProblem $prun $a $sc ([ref]$ignored)
                    if ($pproblem) { $why += "--probe-passes run: $pproblem" } else {
                        $pass = Get-PerfPassStat $prun.stderr 'all_total'
                        if (-not $pass) { $why += "--probe-passes run: no 'vkhost: passes: all_total' line" }
                    }
                }
                # A rejected case keeps none of its figures (New-GpuProbeRow), those of a run that passed too
                $row = New-GpuProbeRow $a $g $sc $(if ($problem) { $null } else { $timing }) $vdp1 $frame $pass $why
                $rows.Add($row)
                $row | Export-Csv -LiteralPath $csv -NoTypeInformation -Append
                $line = '{0,-6} {1,-8} {2}x: cpu {3} ms/frame  vdp1_gpu_us {4}  frame_gpu_us {5}  all_total {6}{7}'
                Write-Host ($line -f $a, $g, $sc, $row.cpu, $row.vdp1_gpu_mean, $row.frame_gpu_mean,
                    $row.passes_mean, $(if ($row.rejected) { "  REJECTED: $($row.rejected)" }))
            }
        }
    }
    $sw.Stop()

    $d = { param($v) if ("$v" -eq '') { '-' } else { "$v" } }
    $st = if ($null -eq $b.status) { '(no provenance.json)' }
        elseif ($b.status) { 'DIRTY: ' + (($b.status -split "`r?`n" | Where-Object { $_ }) -join '; ') }
        else { 'clean' }
    $md = @("# gpu_probe: $($b.commit)", '',
        ("One run per API x game x internal resolution with ``--probe`` ($($apiList -join ', '); " +
            "$(if ($Passes) { 'with -Passes a second Vulkan run with `--probe-passes`; ' })one discarded run per API " +
            "first), in game from the recon states, $Frames frames per case after the window's warmup, " +
            "gpu_measure.ps1's host arguments, CPUs $($prov.affinityCpus) at High priority, $power. " +
            "GPU: $($prov.gpu). " +
            "Wall $([math]::Round($sw.Elapsed.TotalMinutes)) min."), '',
        ('Figures in microseconds per frame (mean and 99th percentile over the recorded frames), cpu in ms/frame. ' +
            '**frame_gpu_us** (OpenGL only) is the GPU wall time between two GL timestamps, one before a shown ' +
            "frame's record and one after its draw (GlOutput's frame probe). The GPU writes a timestamp when it " +
            'reaches it, so on GL the span includes any time the GPU sat idle inside it while the CPU was still ' +
            "recording: it is the GPU time of the shown frame's record and draw (an upper bound for that work); " +
            'VDP1 work recorded in sync submits is in vdp1_gpu_us, so frame_gpu_us + vdp1_gpu_us bounds the ' +
            "frame's GPU time from above. " +
            'The spans kept are shifted, usually by one frame (the first recorded frame logs the last warmup ' +
            "frame's; the last frame's is logged at context_destroy and dropped), which does not matter for the " +
            'means. ' +
            "**vdp1_gpu_us** is VDP1's GPU time alone (timestamps around its record calls, on both APIs)."), '',
        ('Vulkan has no whole-frame GPU time. Its **vdp1_gpu_us** and **all_total** (`--probe-passes`, a separate ' +
            'run: every VDP1 and VDP2 pass added up, no frame output pass, a timestamp after each pass, which ' +
            "perturbs the timing a little) are recorded beside OpenGL's frame_gpu_us with that caveat (R-4b-3); " +
            "they measure other spans, and D14's bar is judged on OpenGL's own figures only, on their **means**: " +
            "the cpu mean at 1x and 4x and the frame_gpu_us mean at 1x-4x. The 99th percentiles are reported, not " +
            "held to the bar. **cpu** is the probe run's own ms/frame without the host readback, the probe on: " +
            "context only, D14's cpu figures are gpu_measure.ps1's. A rejected case (the rejected column) shows no " +
            'figure, those of its other run too.'), '',
        ("Build: $($b.commit), ``git status --porcelain`` at build: $st" +
            "$(if ($b.warning) { "; WARNING: $($b.warning)" }); $vkhost $($b.vkhostSha256)"),
        '')
    if ($busy.Count) { $md += @("Runs started above $MaxLoad % background load: $($busy -join ', ')", '') }
    $md += @(('| api | game | scale | cpu ms | vdp1_gpu_us mean | p99 | frame_gpu_us mean | p99 | all_total mean ' +
            '| p99 | rejected |'), '|---|---|---|---|---|---|---|---|---|---|---|')
    foreach ($r in $rows) {
        $cells = foreach ($v in $r.cpu, $r.vdp1_gpu_mean, $r.vdp1_gpu_p99, $r.frame_gpu_mean, $r.frame_gpu_p99,
                $r.passes_mean, $r.passes_p99) { & $d $v }
        $md += "| $($r.api) | $($r.game) | $($r.scale)x | $($cells -join ' | ') | $($r.rejected) |"
    }
    $md | Set-Content (Join-Path $Out 'gpu_probe.md') -Encoding utf8
    $md | Write-Host
    $rejected = @($rows | Where-Object { $_.rejected })
    Write-Host ("{0} cases in {1:n1} min; results in {2}" -f $rows.Count, $sw.Elapsed.TotalMinutes, $Out)
    if ($rejected.Count) {
        $list = ($rejected | ForEach-Object { "$($_.api) $($_.game) $($_.scale)x" }) -join ', '
        Write-Host "REJECTED: $list (see the rejected column and logs)" -ForegroundColor Red
        exit 2
    }
    exit 0
} catch {
    Write-Host "gpu_probe.ps1 error: $_" -ForegroundColor Red
    Write-Host $_.ScriptStackTrace
    exit 2
}
