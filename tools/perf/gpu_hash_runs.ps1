<#
.SYNOPSIS
  Per-frame hash runs of brimir_vkhost on the Vulkan renderer, for checking that a refactor changes no output. Writes
  one <case>.txt per case to -Out: the exit code, every 'frame <i> <w>x<h> <hash>' line, one
  'sync <ops-only> <total> <reads> <saves> <detaches> <dumps>' line per "VDP1 on the GPU: ..." summary the core logs
  (one per renderer: none with VDP1 in software, more than one after a reset) and, for a case with --dump-vdp1-ops,
  'dump <SHA-256 of the dump file>'. No times: compare two -Out directories with `git diff --no-index`. Raw stdout and
  stderr go to <Out>-logs, with provenance.json: the host and core that ran (path, SHA-256) and the commit of the
  build, and cases.txt: the name of every case the run set out to run, the cases of a skipped game included, written
  before the first case. Earlier *.txt files in -Out and everything in <Out>-logs are deleted first. See
  tools/perf/gpu_hash_runs.md.
  Without -Games: the BIOS cases. -Games adds each game from boot at 1x, 2x and 4x, and in-game scenes loaded from
  the recon states (-Records, <dir>\states\<window>.state) at 1x and 4x, with a VDP1 op dump, a state round-trip and
  runahead.
  Exit 0 all cases ran; 1 a case exited non-zero, printed no frame, left no dump file or was not on the GPU renderer
  with VDP1 on the GPU at its internal resolution for the whole run (its log, by Get-PerfGpuFallback: a run that fell
  back to software exits 0 too; five BIOS cases that leave it by design are not judged), or (-Games) a game was
  skipped for a missing ROM, BIOS or state; 2 a script error.
.EXAMPLE
  tools\perf\gpu_hash_runs.ps1 -Out $env:TEMP\opencode\gpu-shared\baseline-a -Games -Roms F:\OneDrive\Roms\saturn
.EXAMPLE
  tools\perf\gpu_hash_runs.ps1 -Out <dir> -Bin <bin dir> -Games -Roms F:\OneDrive\Roms\saturn -Records <records dir>
#>
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$Bin = '',
    [switch]$Games,
    [string]$Roms = '',
    [string]$BiosDir = '',
    [string]$Records = $(if ($env:BRIMIR_PERF_RECORDS) { $env:BRIMIR_PERF_RECORDS } else { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\docs\superpowers\records\2026-11-11-perf-recon')) })
)
$ErrorActionPreference = 'Stop'
try {
    . (Join-Path $PSScriptRoot 'common.ps1')
    if (-not $Bin) { $Bin = Join-Path $PerfRepo 'build\bin' }
    if (-not $BiosDir) { $BiosDir = Join-Path $PerfRepo 'tests\fixtures' }
    if ($Games -and -not $Roms) { throw '-Games needs -Roms <dir>' }
    $exe = Join-Path $Bin 'brimir_vkhost.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw "No brimir_vkhost.exe in $Bin" }
    $exe = (Resolve-Path -LiteralPath $exe).Path

    $logs = "$Out-logs"
    $common = @('--fixed-date', '--vulkan', '--hash')
    $biosArgs = @('--bios', (Join-Path $PerfRepo 'tests\fixtures\mpr-17933.bin')) + $common + @('--warmup', '60', '--frames', '300')
    $cases = [ordered]@{
        bios_1x              = @('--gpu-vdp1')
        bios_1x_swvdp1       = @('--software-vdp1')
        bios_2x              = @('--gpu-vdp1', '--internal-resolution', '2')
        bios_4x              = @('--gpu-vdp1', '--internal-resolution', '4')
        bios_2x_noup         = @('--gpu-vdp1', '--internal-resolution', '2', '--option', 'brimir_vdp1_upscaling=disabled')
        bios_2x_swvdp1       = @('--software-vdp1', '--internal-resolution', '2')
        bios_2x_roundtrip    = @('--gpu-vdp1', '--internal-resolution', '2', '--state-roundtrip', '1')
        bios_2x_runahead     = @('--gpu-vdp1', '--internal-resolution', '2', '--runahead')
        bios_2x_rollback     = @('--gpu-vdp1', '--internal-resolution', '2', '--rollback')
        bios_2x_hidden       = @('--gpu-vdp1', '--internal-resolution', '2', '--hide-every', '2')
        bios_2x_reset_in_run = @('--gpu-vdp1', '--internal-resolution', '2', '--reset-in-run', '150')
        bios_2x_reset_at     = @('--gpu-vdp1', '--internal-resolution', '2', '--reset-at', '150')
        bios_live            = @('--gpu-vdp1', '--set-option-at', '100', 'brimir_internal_resolution=2',
            '--set-option-at', '160', 'brimir_internal_resolution=4', '--set-option-at', '200', 'brimir_vdp1_upscaling=disabled',
            '--set-option-at', '240', 'brimir_internal_resolution=1')
        bios_2x_dump         = @('--gpu-vdp1', '--internal-resolution', '2',
            '--dump-vdp1-ops', '150', (Join-Path $logs 'dump-bios_2x_dump'))
    }
    # A case must run on the GPU renderer with VDP1 on the GPU at its internal resolution for the whole run, by its log
    # (Get-PerfGpuFallback in common.ps1), or it fails: a case that fell back to software or lost VDP1 upscaling on
    # both sides of a comparison would compare software with software, and pass. These cases are not judged, because
    # the function rejects what they do by design; every other case is, the game cases included.
    $notJudged = @{
        bios_1x_swvdp1       = 'VDP1 in software (--software-vdp1): no "VDP1 on the GPU" summary line'
        bios_2x_swvdp1       = 'VDP1 in software (--software-vdp1): no "VDP1 on the GPU" summary line'
        bios_2x_reset_in_run = 'a context reset: two renderers, two "VDP1 on the GPU" summary lines'
        bios_2x_reset_at     = 'a context reset: two renderers, two "VDP1 on the GPU" summary lines'
        bios_live            = 'the internal resolution is changed in the run: frames at 1x, 2x and 4x'
    }
    $runs = [ordered]@{}
    foreach ($name in $cases.Keys) { $runs[$name] = $biosArgs + $cases[$name] }
    # Every case the run sets out to run, the cases of a skipped game included (cases.txt).
    $planned = @($runs.Keys)
    $skipped = @()
    if ($Games) {
        foreach ($g in 'rally', 'vf2', 'pdz', 'burning', 'gh', 'sfz3') {
            $w = $PerfWindows[$g]
            $rom = Join-Path $Roms $w.game
            $bios = Join-Path $BiosDir $BiosFiles[$w.region]
            $a = @('--bios', $bios) + $common +
                @('--gpu-vdp1', '--game', $rom, '--warmup', '600', '--frames', '1200')
            $gameRuns = [ordered]@{
                "${g}_1x" = $a
                "${g}_2x" = $a + @('--internal-resolution', '2')
                "${g}_4x" = $a + @('--internal-resolution', '4')
            }
            $planned += @($gameRuns.Keys)
            $missing = @($rom, $bios | Where-Object { -not (Test-Path -LiteralPath $_) })
            if ($missing.Count) {
                Write-Warning "Skipping ${g}: no $($missing -join ', ')"
                $skipped += $g
                continue
            }
            foreach ($name in $gameRuns.Keys) { $runs[$name] = $gameRuns[$name] }
        }
        # In-game scenes: the boot cases mostly show logos and attract screens.
        foreach ($g in 'rally', 'vf2', 'burning', 'pdz', 'megamix', 'gh', 'sfz3', 'astal') {
            $w = $PerfWindows[$g]
            $rom = Join-Path $Roms $w.game
            $bios = Join-Path $BiosDir $BiosFiles[$w.region]
            $state = Join-Path $Records "states\$g.state"
            $s = @('--bios', $bios) + $common +
                @('--gpu-vdp1', '--game', $rom, '--load-state', $state, '--warmup', "$($w.warmup)")
            $gameRuns = [ordered]@{
                "${g}_state_1x" = $s + @('--frames', '600')
                "${g}_state_4x" = $s + @('--frames', '600', '--internal-resolution', '4')
            }
            if ($g -eq 'vf2') {
                $gameRuns['vf2_state_1x_dump'] = $s + @('--frames', '600',
                    '--dump-vdp1-ops', '300', (Join-Path $logs 'dump-vf2_state_1x_dump'))
                $gameRuns['vf2_state_2x_roundtrip'] = $s + @('--frames', '300', '--internal-resolution', '2', '--state-roundtrip', '1')
            }
            if ($g -eq 'pdz') {
                $gameRuns['pdz_state_2x_runahead'] = $s + @('--frames', '300', '--internal-resolution', '2', '--runahead')
            }
            $planned += @($gameRuns.Keys)
            $missing = @($rom, $bios, $state | Where-Object { -not (Test-Path -LiteralPath $_) })
            if ($missing.Count) {
                Write-Warning "Skipping ${g} (state cases): no $($missing -join ', ')"
                $skipped += "$g (state cases)"
                continue
            }
            foreach ($name in $gameRuns.Keys) { $runs[$name] = $gameRuns[$name] }
        }
    }

    New-Item -ItemType Directory -Force $Out, $logs | Out-Null
    # Results of an earlier run into the same directory would pass a comparison for cases not run this time.
    Remove-Item -Path (Join-Path $Out '*.txt'), (Join-Path $logs '*') -Recurse -Force
    # Before the first case, and not in -Out (it is not compared): a comparison of two runs can then check that each
    # has a file for every case it set out to run (regression_gate.ps1 does).
    $planned | Set-Content -LiteralPath (Join-Path $logs 'cases.txt') -Encoding utf8
    # Which build ran: two result directories from the same binaries compare as identical whatever the code under test.
    Get-PerfHostProvenance $exe | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $logs 'provenance.json') -Encoding utf8
    $syncPattern = 'VDP1 on the GPU: (\d+) ops-only submits, (\d+) sync submits \(reads (\d+), saves (\d+), detaches (\d+), dumps (\d+);'
    $failed = @()
    foreach ($name in $runs.Keys) {
        $a = $runs[$name]
        $stdout = Join-Path $logs "$name.out"
        $stderr = Join-Path $logs "$name.err"
        $t0 = Get-Date
        & $exe @a > $stdout 2> $stderr
        $code = $LASTEXITCODE
        $frames = @(Get-Content -LiteralPath $stdout | Where-Object { $_ -match '^frame \d+ \d+x\d+ [0-9a-f]+$' })
        $sync = @(foreach ($line in Get-Content -LiteralPath $stderr) {
                if ($line -match $syncPattern) { "sync $($Matches[1..6] -join ' ')" }
            })
        $dump = @()
        $i = [array]::IndexOf($a, '--dump-vdp1-ops') # then the frame and the directory
        if ($i -ge 0) {
            $file = Join-Path $a[$i + 2] "vdp1ops_$($a[$i + 1]).bin"
            $dump = @(if (Test-Path -LiteralPath $file) {
                    "dump $((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLower())"
                } else { 'dump missing' })
        }
        @("exit $code") + $frames + $sync + $dump | Set-Content -LiteralPath (Join-Path $Out "$name.txt") -Encoding utf8
        # Not part of <case>.txt: the same fallback on both sides must fail the run, not compare as identical.
        $fallback = ''
        if ($code -eq 0 -and -not $notJudged.ContainsKey($name)) {
            $r = [array]::IndexOf($a, '--internal-resolution') # then the scale; 1x without it
            $fallback = Get-PerfGpuFallback (Get-Content -LiteralPath $stderr -Raw) $(if ($r -ge 0) { [int]$a[$r + 1] } else { 1 })
        }
        $s = [int]((Get-Date) - $t0).TotalSeconds
        Write-Host ("{0,-22} exit {1}  frames {2,4}  sync lines {3}  {4} s{5}" -f $name, $code, $frames.Count, $sync.Count, $s,
            $(if ($fallback) { "  NOT ON THE GPU RENDERER: $fallback" }))
        if ($fallback) { $failed += "$name [not on the GPU renderer: $fallback]" }
        elseif ($code -ne 0 -or $frames.Count -eq 0 -or $dump -contains 'dump missing') { $failed += $name }
    }
    Write-Host "$($runs.Count) cases; results in $Out"
    if ($skipped.Count) {
        Write-Host "SKIPPED games (missing ROM, BIOS or state; their cases were not run): $($skipped -join ', ')" -ForegroundColor Red
    }
    if ($failed.Count) {
        Write-Host "FAILED (non-zero exit, no frame, no dump file or not on the GPU renderer): $($failed -join ', ')" -ForegroundColor Red
    }
    if ($skipped.Count -or $failed.Count) { exit 1 }
    exit 0
} catch {
    Write-Host "gpu_hash_runs.ps1 error: $_" -ForegroundColor Red
    Write-Host $_.ScriptStackTrace
    exit 2
}
