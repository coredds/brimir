# Tests of the timing pieces in common.ps1 and of the regression gate's decisions in gate_lib.ps1 (Pester 3.4 syntax):
# Invoke-Pester tools/perf/tests
. (Join-Path $PSScriptRoot '..\common.ps1')
. (Join-Path $PSScriptRoot '..\gate_lib.ps1')

Describe 'Get-PerfRatioVerdict' {
    It 'is SLOWER when at least 80 % of the rounds are slower' {
        $v = Get-PerfRatioVerdict ([double[]]@(1.03, 1.04, 1.02, 1.05, 1.03, 0.99))
        $v.verdict | Should Be 'SLOWER'
        $v.change | Should Be 3
        $v.sameSign | Should Be '5/6'
    }
    It 'is noise when the rounds disagree' {
        (Get-PerfRatioVerdict ([double[]]@(1.03, 0.97, 1.02, 0.98, 1.01, 0.99))).verdict | Should Be 'noise'
    }
    It 'is faster when at least 80 % of the rounds are faster' {
        (Get-PerfRatioVerdict ([double[]]@(0.95, 0.96, 0.94, 0.97, 0.95, 0.96))).verdict | Should Be 'faster'
    }
    It 'is n/a with fewer than two ratios' {
        (Get-PerfRatioVerdict ([double[]]@(1.10))).verdict | Should Be 'n/a'
        (Get-PerfRatioVerdict ([double[]]@())).verdict | Should Be 'n/a'
    }
    It 'reports the range and the spread' {
        $v = Get-PerfRatioVerdict ([double[]]@(1.01, 1.03))
        $v.min | Should Be 1; $v.max | Should Be 3; $v.spread | Should Be 2
    }
}
Describe 'Test-PerfSlowdownFails' {
    It 'fails a consistent slowdown of 2 % or more' { Test-PerfSlowdownFails 'SLOWER' 2.0 | Should Be $true }
    It 'passes a consistent slowdown below 2 %'    { Test-PerfSlowdownFails 'SLOWER' 1.99 | Should Be $false }
    It 'passes noise whatever the median'           { Test-PerfSlowdownFails 'noise' 5.0 | Should Be $false }
    It 'passes faster'                              { Test-PerfSlowdownFails 'faster' -4.0 | Should Be $false }
    It 'takes another limit'                        { Test-PerfSlowdownFails 'SLOWER' 1.5 1 | Should Be $true }
}
Describe 'Get-PerfAffinityMask' {
    It 'takes a hex mask' { Get-PerfAffinityMask 'F0' | Should Be 240 }
    It 'leaves out CPU 0 by default' {
        $m = Get-PerfAffinityMask ''
        $m | Should BeOfType [long]
        $m | Should Not Be 0
        ($m -band 1) | Should Be 0
    }
}
Describe 'Wait-PerfQuiet' {
    It 'returns the load when the machine is quiet enough' {
        $load = Wait-PerfQuiet 100 0
        ($load -ge 0 -and $load -le 100) | Should Be $true
    }
    It 'returns the last load when the wait runs out' { (Wait-PerfQuiet -1 0) -gt -1 | Should Be $true }
    It 'throws with -RequireQuiet when the wait runs out' {
        { Wait-PerfQuiet -1 0 -RequireQuiet } | Should Throw 'Machine busy'
    }
}
Describe 'Invoke-PerfPinnedRun' {
    $mask = Get-PerfAffinityMask ''
    It 'returns the exit code, stdout and stderr, with the load and the wait' {
        $r = Invoke-PerfPinnedRun $env:ComSpec @('/c', 'echo out& echo err 1>&2& exit 3') $mask 100 0
        $r.exit | Should Be 3
        $r.stdout.Trim() | Should Be 'out'
        $r.stderr.Trim() | Should Be 'err'
        $r.busy | Should Be $false
        ($r.load -ge 0) | Should Be $true
        ($r.wait -ge 1) | Should Be $true # one load sample of 1 s
    }
    It 'flags a run started above the load limit' {
        (Invoke-PerfPinnedRun $env:ComSpec @('/c', 'exit 0') $mask -1 0).busy | Should Be $true
    }
    It 'pins the process and raises its priority' {
        $self = '$p = [Diagnostics.Process]::GetCurrentProcess(); "$($p.ProcessorAffinity.ToInt64()) $($p.PriorityClass)"'
        $r = Invoke-PerfPinnedRun (Get-Process -Id $PID).Path @('-NoProfile', '-Command', $self) $mask 100 0
        $r.stdout.Trim() | Should Be "$mask High"
    }
    It 'takes a process that exits at once as a run, not an error' {
        1..5 | ForEach-Object { (Invoke-PerfPinnedRun $env:ComSpec @('/c', 'exit 5') $mask 100 0).exit | Should Be 5 }
    }
}
Describe 'Get-PerfHostProvenance' {
    $bin = Join-Path $TestDrive 'build\bin'
    $lib = Join-Path $TestDrive 'build\lib'
    New-Item -ItemType Directory -Force $bin, $lib | Out-Null
    $exe = Join-Path $bin 'brimir_vkhost.exe'
    Set-Content -LiteralPath $exe -Value 'host'
    $hostSha = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    It 'records the host alone when no core can be loaded' {
        $p = Get-PerfHostProvenance $exe
        ($p.PSObject.Properties.Name -join ',') | Should Be 'vkhost,vkhostSha256,commit'
        $p.vkhost | Should Be $exe
        $p.vkhostSha256 | Should Be $hostSha
        $p.commit | Should Be '(no provenance.json)'
    }
    It 'records the core in ..\lib when none is beside the host' {
        Set-Content -LiteralPath (Join-Path $lib 'brimir_libretro.dll') -Value 'lib core'
        $p = Get-PerfHostProvenance $exe
        $p.core | Should Be (Join-Path $lib 'brimir_libretro.dll')
        $p.coreSha256 | Should Be (Get-FileHash -LiteralPath (Join-Path $lib 'brimir_libretro.dll') -Algorithm SHA256).Hash
    }
    It 'prefers the core beside the host, and reads the commit of provenance.json' {
        Set-Content -LiteralPath (Join-Path $bin 'brimir_libretro.dll') -Value 'core'
        $coreSha = (Get-FileHash -LiteralPath (Join-Path $bin 'brimir_libretro.dll') -Algorithm SHA256).Hash
        @{ commit = 'abc'; status = ''; files = @{ 'brimir_vkhost.exe' = $hostSha; 'brimir_libretro.dll' = $coreSha } } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $bin 'provenance.json')
        $p = Get-PerfHostProvenance $exe
        ($p.PSObject.Properties.Name -join ',') | Should Be 'vkhost,vkhostSha256,core,coreSha256,commit,status'
        $p.core | Should Be (Join-Path $bin 'brimir_libretro.dll')
        $p.coreSha256 | Should Be $coreSha
        $p.commit | Should Be 'abc'
        $p.status | Should Be ''
    }
    It 'warns when a binary changed since provenance.json was written' {
        Set-Content -LiteralPath (Join-Path $bin 'brimir_libretro.dll') -Value 'another core'
        (Get-PerfHostProvenance $exe).warning | Should Be 'brimir_libretro.dll changed since provenance.json was written'
    }
}
Describe 'Get-PerfGpuFallback' {
    # Lines of brimir_vkhost runs (a8c72d5): the plain run, and what each kind of fallback logs. All exit 0 with a
    # timing line.
    $active = "[core info] [Brimir] Vulkan VDP2 renderer active`n[core info] [Brimir] Vulkan VDP1 renderer active (VDP1 on the GPU)`n"
    $at = { param($m, $n) "[core info] [Brimir] Internal resolution: frames at ${m}x (requested ${n}x)`n" }
    $summary = "[core info] [Brimir] VDP1 on the GPU: 0 ops-only submits, 0 sync submits (reads 0, saves 0, detaches 0, dumps 0; 0.000 ms, max 0.000 ms)`n"
    $end = "vkhost: timing: 8.012 ms/frame (5.095 without the host readback), 1200 frames`n"
    It 'accepts a run on the GPU renderer at the scale asked for' {
        Get-PerfGpuFallback ($active + (& $at 1 1) + $summary + $end) 1 | Should Be ''
        Get-PerfGpuFallback ($active + (& $at 4 4) + $summary + $end) 4 | Should Be ''
    }
    It 'rejects the software renderer (--refuse-hw: no renderer line at all)' {
        $log = "[core warn] [Brimir] Vulkan renderer unavailable, falling back to software: the frontend refused a Vulkan context`n" + $end
        Get-PerfGpuFallback $log 1 | Should Match 'VDP1 on the GPU'
    }
    It 'rejects a renderer that could not attach' {
        $log = "[core warn] [Brimir] Vulkan VDP2 renderer unavailable (creating the VDP2 GPU resources failed); software renderer with the GPU frame output`n" +
            (& $at 1 1) + $end
        Get-PerfGpuFallback $log 1 | Should Match 'Vulkan VDP2 renderer unavailable'
    }
    It 'rejects VDP1 in software' {
        $log = "[core info] [Brimir] Vulkan VDP2 renderer active`n" + (& $at 1 1) + $end
        Get-PerfGpuFallback $log 1 | Should Match 'VDP1 on the GPU'
    }
    It 'rejects a renderer that left during the run' {
        $log = $active + (& $at 1 1) + $summary + "[core info] [Brimir] Vulkan VDP2 renderer off (frame output copy-only); software renderer`n" + $end
        Get-PerfGpuFallback $log 1 | Should Match 'Vulkan VDP2 renderer off'
    }
    It 'rejects a second renderer with VDP1 in software' {
        $log = $active + (& $at 1 1) + $summary + "[core info] [Brimir] Vulkan VDP2 renderer active`n" +
            "[core warn] [Brimir] VDP1 on the GPU unavailable; VDP1 in software`n" + $end
        Get-PerfGpuFallback $log 1 | Should Match 'VDP1 on the GPU unavailable'
    }
    It 'rejects a run with more than one renderer (a context reset)' {
        Get-PerfGpuFallback ($active + (& $at 1 1) + $summary + $active + $summary + $end) 1 | Should Match '2 '
    }
    It 'rejects a scale that could not be allocated' {
        Get-PerfGpuFallback ($active + (& $at 1 4) + $summary + $end) 4 | Should Match 'frames at 1x \(requested 4x\)'
        Get-PerfGpuFallback ($active + (& $at 4 4) + (& $at 2 4) + $summary + $end) 4 | Should Match 'frames at 2x'
    }
    It 'rejects a run at another scale than the case, or without the scale line' {
        Get-PerfGpuFallback ($active + (& $at 1 1) + $summary + $end) 4 | Should Match 'frames at 1x'
        Get-PerfGpuFallback ($active + $summary + $end) 1 | Should Match 'Internal resolution'
    }
    # src/gpu/common/gpu_vdp_renderer_core.cpp: SuspendVdp1Upscaling, ApplyVdp1NxScale, SyncVdp2NxSprites. Such a run
    # keeps both renderers and 'frames at 4x', with VDP1 drawn at 1x.
    $surface = "[core warn] [Brimir] VDP1 upscaling: sprite surface at 4x (80 MiB)`n"
    $shown = "[core info] [Brimir] VDP1 upscaling: N x sprite frames shown 720, hidden 0; N x VDP1 passes shown 1526, hidden 0`n"
    It 'accepts a run with VDP1 upscaling on for the whole run' {
        Get-PerfGpuFallback ($surface + $active + (& $at 4 4) + $summary + $shown + $end) 4 | Should Be ''
    }
    It 'rejects a run whose VDP1 upscaling was suspended for lack of GPU memory' {
        $log = $surface + $active + (& $at 4 4) + "[core warn] [Brimir] VDP1 upscaling off at 4x: the GPU is short of memory`n" + $summary + $shown + $end
        Get-PerfGpuFallback $log 4 | Should Match 'VDP1 upscaling off at 4x: the GPU is short of memory'
    }
    It 'rejects a run whose N x sprite surface could not be allocated' {
        $log = "[core warn] [Brimir] VDP1 upscaling: the 4x sprite surface could not be allocated (out of device memory); VDP1 upscaling off at this internal resolution`n" +
            $active + (& $at 4 4) + $summary + $shown + $end
        Get-PerfGpuFallback $log 4 | Should Match 'the 4x sprite surface could not be allocated'
    }
    It 'rejects a run whose N x sprite layers could not be shown' {
        $log = $surface + $active + (& $at 4 4) + "[core warn] [Brimir] VDP1 upscaling off at this internal resolution`n" + $summary + $shown + $end
        Get-PerfGpuFallback $log 4 | Should Match 'VDP1 upscaling off at this internal resolution'
    }
}
Describe 'Compare-GateHashDirs' {
    BeforeEach {
        $b = Join-Path $TestDrive 'b'; $n = Join-Path $TestDrive 'n'
        Remove-Item $b, $n -Recurse -Force -ErrorAction SilentlyContinue
        New-Item -ItemType Directory $b, $n | Out-Null
        foreach ($d in $b, $n) { "exit 0`nframe 0 320x224 aa" | Set-Content (Join-Path $d 'bios_1x.txt'); "exit 0`nframe 0 320x224 bb" | Set-Content (Join-Path $d 'vf2_4x.txt') }
    }
    It 'passes identical directories' { $r = Compare-GateHashDirs $b $n; $r.ok | Should Be $true; $r.cases | Should Be 2 }
    It 'names a differing case' {
        "exit 0`nframe 0 320x224 cc" | Set-Content (Join-Path $n 'vf2_4x.txt')
        $r = Compare-GateHashDirs $b $n; $r.ok | Should Be $false; $r.differing | Should Be 'vf2_4x'
    }
    It 'fails a case missing on one side' {
        Remove-Item (Join-Path $n 'vf2_4x.txt')
        $r = Compare-GateHashDirs $b $n; $r.ok | Should Be $false; $r.missing | Should Be 'vf2_4x'
    }
    It 'fails two empty directories' {
        Remove-Item (Join-Path $b '*'), (Join-Path $n '*')
        (Compare-GateHashDirs $b $n).ok | Should Be $false
    }
    It 'fails a directory that does not exist' {
        Remove-Item $n -Recurse -Force
        $r = Compare-GateHashDirs $b $n; $r.ok | Should Be $false; $r.cases | Should Be 2; $r.missing.Count | Should Be 2
        (Compare-GateHashDirs $n $n).ok | Should Be $false
    }
    It 'counts the case files of each side' {
        Remove-Item (Join-Path $n 'vf2_4x.txt')
        $r = Compare-GateHashDirs $b $n; $r.baseCases | Should Be 2; $r.newCases | Should Be 1
    }
}
Describe 'Get-GateRowGap' {
    $cases = 'gh thr', 'gh unthr'
    $row = { param($w, $m) [pscustomobject]@{ window = $w; mode = $m } }
    It 'is empty with one row per case' { Get-GateRowGap @((& $row gh thr), (& $row gh unthr)) $cases | Should Be '' }
    It 'names a case without a row' { Get-GateRowGap @((& $row gh thr)) $cases | Should Match '1 rows for 2 cases.*no row for gh unthr' }
    It 'names a row of another case' { Get-GateRowGap @((& $row gh thr), (& $row gh unthr), (& $row vf2 thr)) $cases | Should Match 'unexpected vf2 thr' }
    It 'does not take a doubled row for the missing one' { Get-GateRowGap @((& $row gh thr), (& $row gh thr)) $cases | Should Match 'no row for gh unthr' }
    It 'does not take a doubled row as complete' { Get-GateRowGap @((& $row gh thr), (& $row gh thr), (& $row gh unthr)) $cases | Should Match '3 rows for 2 cases' }
    It 'reads game x scale rows' {
        Get-GateRowGap @([pscustomobject]@{ game = 'vf2'; scale = '4' }) @('vf2 4') | Should Be ''
        Get-GateRowGap @([pscustomobject]@{ game = 'vf2'; scale = '4' }) @('vf2 1', 'vf2 4') | Should Match 'no row for vf2 1'
    }
    It 'is never empty without rows or without cases' {
        Get-GateRowGap @() $cases | Should Match 'no row'
        Get-GateRowGap @() @() | Should Not Be ''
    }
}
Describe 'Get-GateProveStatus' {
    $cases = 'gh thr', 'gh unthr', 'vf2 thr', 'vf2 unthr'
    $rows = { param($bad) foreach ($c in $cases) { $w, $m = $c -split ' '
            [pscustomobject]@{ window = $w; mode = $m; result = $(if ($c -eq 'vf2 unthr' -and $bad) { $bad } else { 'same' }); first = $(if ($c -eq 'vf2 unthr' -and $bad) { 'frame at frame 130' } else { '' }) } } }
    It 'passes on exit 0 with every pair the same' {
        $s = Get-GateProveStatus 0 @(& $rows) $cases
        $s.status | Should Be 'pass'; $s.detail | Should Be '4 window x mode pairs identical'
    }
    It 'fails on exit 1 with a differing pair, and names it' {
        $s = Get-GateProveStatus 1 @(& $rows 'DIFF') $cases
        $s.status | Should Be 'fail'; $s.detail | Should Be 'vf2 unthr: frame at frame 130'
    }
    It 'is an error on exit 2' { (Get-GateProveStatus 2 @(& $rows 'ERROR') $cases).status | Should Be 'error' }
    It 'is an error on exit 2 even with every pair the same' { (Get-GateProveStatus 2 @(& $rows) $cases).status | Should Be 'error' }
    It 'is an error on an exit code it does not know' { (Get-GateProveStatus 5 @(& $rows) $cases).status | Should Be 'error' }
    It 'is an error without a result, whatever the exit code' {
        (Get-GateProveStatus 0 @() $cases).status | Should Be 'error'
        (Get-GateProveStatus 1 @() $cases).status | Should Be 'error'
        (Get-GateProveStatus 0 $null $cases).detail | Should Match 'no result'
    }
    It 'is an error when the exit code and the rows disagree' {
        (Get-GateProveStatus 0 @(& $rows 'DIFF') $cases).status | Should Be 'error'
        (Get-GateProveStatus 1 @(& $rows) $cases).status | Should Be 'error'
    }
    It 'is an error on a short result' {
        $s = Get-GateProveStatus 0 @(& $rows | Select-Object -First 3) $cases
        $s.status | Should Be 'error'; $s.detail | Should Match 'no row for vf2 unthr'
    }
    It 'is an error on a row without a result column' {
        (Get-GateProveStatus 0 @(& $rows | Select-Object window, mode) $cases).status | Should Be 'error'
    }
}
Describe 'Get-GateHashStatus' {
    # A result of Compare-GateHashDirs.
    $c = { param($cases, $base, $new, $differing, $missing)
        $d = @($differing | Where-Object { $_ }); $m = @($missing | Where-Object { $_ })
        [pscustomobject]@{ cases = $cases; baseCases = $base; newCases = $new; differing = $d; missing = $m; ok = $cases -gt 0 -and -not $d.Count -and -not $m.Count } }
    It 'passes two complete runs with the same files' {
        $s = Get-GateHashStatus 0 0 (& $c 51 51 51)
        $s.status | Should Be 'pass'; $s.detail | Should Be '51 cases identical'
    }
    It 'fails a differing case, and names it' {
        $s = Get-GateHashStatus 0 0 (& $c 51 51 51 'vf2_4x')
        $s.status | Should Be 'fail'; $s.detail | Should Match 'differing: vf2_4x'
    }
    It 'fails a case on one side only' {
        $s = Get-GateHashStatus 0 0 (& $c 51 51 50 $null 'vf2_4x')
        $s.status | Should Be 'fail'; $s.detail | Should Match 'on one side only: vf2_4x'
    }
    It 'fails two runs without a case' {
        $s = Get-GateHashStatus 0 0 (& $c 0 0 0)
        $s.status | Should Be 'fail'; $s.detail | Should Match 'no case to compare'
    }
    It 'fails a run that exits 1 (a case failed or was skipped), even with the same files' {
        (Get-GateHashStatus 1 0 (& $c 51 51 51)).status | Should Be 'fail'
        $s = Get-GateHashStatus 0 1 (& $c 51 51 51)
        $s.status | Should Be 'fail'; $s.detail | Should Match 'new run: exit 1'
    }
    It 'is an error when a run exits with another code' {
        (Get-GateHashStatus 2 0 (& $c 51 51 51)).status | Should Be 'error'
        (Get-GateHashStatus 0 5 (& $c 51 51 51)).status | Should Be 'error'
        (Get-GateHashStatus 2 1 (& $c 51 51 51)).status | Should Be 'error'
    }
    It 'is an error when a run exits 1 and left no case file' {
        $s = Get-GateHashStatus 0 1 (& $c 51 51 0 $null (1..51))
        $s.status | Should Be 'error'; $s.detail | Should Match 'new run: exit 1, no case file'
    }
}
Describe 'Get-GateSpeedStatus' {
    $sw = 'gh thr', 'gh unthr'
    $swRows = { param($verdict = 'noise', $change = 0.3) @(
            [pscustomobject]@{ window = 'gh'; mode = 'thr'; p50_change = 0.3; p50_verdict = 'noise' },
            [pscustomobject]@{ window = 'gh'; mode = 'unthr'; p50_change = $change; p50_verdict = $verdict }) }
    $vk = 'vf2 1', 'vf2 4'
    $vkRows = { param($totalVerdict = 'noise', $total = 0.2, $cpuVerdict = 'noise', $cpu = -0.4) @(
            [pscustomobject]@{ game = 'vf2'; scale = 1; total_change = 0.2; total_verdict = 'noise'; cpu_change = -0.4; cpu_verdict = 'faster' },
            [pscustomobject]@{ game = 'vf2'; scale = 4; total_change = $total; total_verdict = $totalVerdict; cpu_change = $cpu; cpu_verdict = $cpuVerdict }) }
    # measure.ps1: only exit 0 leaves a result; gpu_measure.ps1: 0 and 1.
    $measure = { param($exit, $rows, $limit = 2) Get-GateSpeedStatus -Exit $exit -Rows $rows -Cases $sw -Metrics 'p50' -FailPercent $limit -ResultCodes 0 }
    $gpu = { param($exit, $rows) Get-GateSpeedStatus -Exit $exit -Rows $rows -Cases $vk -Metrics 'total', 'cpu' -FailPercent 2 -ResultCodes 0, 1 }
    It 'passes a complete measurement without a slowdown' {
        $s = & $measure 0 (& $swRows)
        $s.status | Should Be 'pass'; $s.detail | Should Be '2 cases, none SLOWER by 2 % or more in p50'
        (& $gpu 0 (& $vkRows)).detail | Should Be '2 cases, none SLOWER by 2 % or more in total or cpu'
    }
    It 'passes faster, and a consistent slowdown below the limit' {
        (& $measure 0 (& $swRows 'faster' -5.2)).status | Should Be 'pass'
        (& $measure 0 (& $swRows 'SLOWER' 1.5)).status | Should Be 'pass'
        (& $gpu 0 (& $vkRows 'SLOWER' 1.9)).status | Should Be 'pass'
    }
    It 'fails a consistent slowdown of the limit or more, and names it' {
        $s = & $measure 0 (& $swRows 'SLOWER' 2.6)
        $s.status | Should Be 'fail'; $s.detail | Should Be 'gh unthr p50 2.6 %'
        $s = & $gpu 1 (& $vkRows 'SLOWER' 3.1)
        $s.status | Should Be 'fail'; $s.detail | Should Be 'vf2 4 total 3.1 %'
        (& $gpu 1 (& $vkRows 'noise' 0.2 'SLOWER' 2)).detail | Should Be 'vf2 4 cpu 2 %'
    }
    It 'takes the limit it is given' {
        (& $measure 0 (& $swRows 'SLOWER' 2.6) 3).status | Should Be 'pass'
        (& $measure 0 (& $swRows 'SLOWER' 1.5) 1).status | Should Be 'fail'
    }
    It 'fails a slower row although the script exited 0' { (& $gpu 0 (& $vkRows 'SLOWER' 3.1)).status | Should Be 'fail' }
    It 'fails on exit 1 of a script that reports a slowdown so, although no row is slower' { (& $gpu 1 (& $vkRows)).status | Should Be 'fail' }
    It 'is not measured when the self-check failed (exit 3), whatever the rows' {
        (& $measure 3 @()).status | Should Be 'not-measured'
        (& $gpu 3 (& $vkRows)).status | Should Be 'not-measured'
    }
    It 'is not measured when a metric has no verdict although the script exited 0' {
        $s = & $measure 0 (& $swRows 'n/a' ([double]::NaN))
        $s.status | Should Be 'not-measured'; $s.detail | Should Be 'gh unthr p50 not measured'
        (& $gpu 0 (& $vkRows 'noise' 0.2 'n/a' ([double]::NaN))).status | Should Be 'not-measured'
    }
    It 'is an error on exit 2 (a case without a result), whatever the rows' {
        (& $measure 2 (& $swRows 'n/a' ([double]::NaN))).status | Should Be 'error'
        (& $gpu 2 (& $vkRows)).status | Should Be 'error'
    }
    It 'is an error on exit 1 of a script that has no such result code' { (& $measure 1 (& $swRows)).status | Should Be 'error' }
    It 'is an error on an exit code it does not know' { (& $gpu 4 (& $vkRows)).status | Should Be 'error' }
    It 'is an error without a result' {
        (& $measure 0 @()).status | Should Be 'error'
        (& $measure 0 $null).detail | Should Match 'no result'
        (& $gpu 1 @()).status | Should Be 'error'
    }
    It 'is an error on a short result' {
        $s = & $measure 0 @(& $swRows | Select-Object -First 1)
        $s.status | Should Be 'error'; $s.detail | Should Match 'no row for gh unthr'
        (& $gpu 0 @(& $vkRows | Select-Object -Last 1)).detail | Should Match 'no row for vf2 1'
    }
}
Describe 'Get-GateVerdict' {
    $checks = { param([string[]]$status) $i = 0; foreach ($s in $status) { @{ name = ('sw-output', 'vk-output', 'sw-speed', 'vk-speed')[$i++]; status = $s } } }
    It 'is PASS only when every check passed' { Get-GateVerdict @(& $checks pass, pass, pass, pass) | Should Be 'GATE: PASS' }
    It 'is FAIL on a failure, an error or a check that was not measured' {
        Get-GateVerdict @(& $checks pass, fail, pass, pass) | Should Be 'GATE: FAIL'
        Get-GateVerdict @(& $checks pass, pass, error, pass) | Should Be 'GATE: FAIL'
        Get-GateVerdict @(& $checks pass, pass, pass, not-measured) | Should Be 'GATE: FAIL'
    }
    It 'is INCOMPLETE with the skipped checks named' {
        Get-GateVerdict @(& $checks pass, pass, skipped, skipped) | Should Be 'GATE: INCOMPLETE (skipped: sw-speed, vk-speed)'
        Get-GateVerdict @(& $checks skipped, skipped, skipped, skipped) | Should Be 'GATE: INCOMPLETE (skipped: sw-output, vk-output, sw-speed, vk-speed)'
    }
    It 'is FAIL, not INCOMPLETE, with a failure and a skipped check' { Get-GateVerdict @(& $checks fail, pass, pass, skipped) | Should Be 'GATE: FAIL' }
    It 'is FAIL without a check or with a status it does not know' {
        Get-GateVerdict @() | Should Be 'GATE: FAIL'
        Get-GateVerdict @(& $checks pass, pass, pass, passed) | Should Be 'GATE: FAIL'
    }
}
Describe 'Get-GateSpeedFailures' {
    It 'lists only consistent slowdowns of the limit or more' {
        $rows = @(
            [pscustomobject]@{ game = 'vf2'; scale = 4; total_verdict = 'SLOWER'; total_change = 2.4; cpu_verdict = 'noise'; cpu_change = 3.0 },
            [pscustomobject]@{ game = 'gh'; scale = 1; total_verdict = 'SLOWER'; total_change = 1.2; cpu_verdict = 'faster'; cpu_change = -1.0 })
        $f = @(Get-GateSpeedFailures $rows @('total', 'cpu') 2)
        $f.Count | Should Be 1
        $f[0] | Should Match '^vf2 4 total 2\.4'
    }
    It 'lists a metric that was not measured' {
        $rows = @([pscustomobject]@{ window = 'gh'; mode = 'thr'; p50_verdict = 'n/a'; p50_change = [double]::NaN })
        $f = @(Get-GateSpeedFailures $rows @('p50') 2)
        $f.Count | Should Be 1
        $f[0] | Should Be 'gh thr p50 not measured'
    }
    It 'reads the rows of a summary CSV (every value a string)' {
        $csv = Join-Path $TestDrive 'summary.csv'
        @([pscustomobject]@{ window = 'gh'; mode = 'thr'; p50_change = 2.5; p50_verdict = 'SLOWER' },
            [pscustomobject]@{ window = 'gh'; mode = 'unthr'; p50_change = -0.4; p50_verdict = 'noise' }) | Export-Csv $csv -NoTypeInformation
        $f = @(Get-GateSpeedFailures @(Import-Csv $csv) @('p50') 2)
        $f.Count | Should Be 1
        $f[0] | Should Be 'gh thr p50 2.5 %'
    }
    It 'takes the limit it is given' {
        $rows = @([pscustomobject]@{ window = 'gh'; mode = 'thr'; p50_verdict = 'SLOWER'; p50_change = 2.6 },
            [pscustomobject]@{ window = 'gh'; mode = 'unthr'; p50_verdict = 'SLOWER'; p50_change = 1.5 })
        @(Get-GateSpeedFailures $rows @('p50') 3).Count | Should Be 0
        (@(Get-GateSpeedFailures $rows @('p50') 2.6) -join '; ') | Should Be 'gh thr p50 2.6 %'
        (@(Get-GateSpeedFailures $rows @('p50') 1) -join '; ') | Should Be 'gh thr p50 2.6 %; gh unthr p50 1.5 %'
    }
    It 'lists a metric without a verdict or a change as not measured' {
        $rows = @([pscustomobject]@{ window = 'gh'; mode = 'thr'; p50_change = 2.5 },
            [pscustomobject]@{ window = 'vf2'; mode = 'thr'; p50_verdict = 'SLOWER'; p50_change = '' },
            [pscustomobject]@{ window = 'sfz3'; mode = 'thr'; p50_verdict = 'slower'; p50_change = 2.5 })
        $f = @(Get-GateSpeedFailures $rows @('p50') 2)
        ($f -join '; ') | Should Be 'gh thr p50 not measured; vf2 thr p50 not measured; sfz3 thr p50 not measured'
    }
}
Describe 'Get-GateExitCode' {
    It 'is 0 when every check passed'      { Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'pass' }) | Should Be 0 }
    It 'is 1 on a failure'                 { Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'fail' }) | Should Be 1 }
    It 'is 1 when a check was not measured' { Get-GateExitCode @(@{ name = 'a'; status = 'not-measured' }) | Should Be 1 }
    It 'is 3, never 0, with a skipped check' { Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'skipped' }) | Should Be 3 }
    It 'is 2 on an error, whatever else'   { Get-GateExitCode @(@{ name = 'a'; status = 'fail' }, @{ name = 'b'; status = 'error' }) | Should Be 2 }
    It 'is 1, not 3, with a failure and a skipped check' { Get-GateExitCode @(@{ name = 'a'; status = 'skipped' }, @{ name = 'b'; status = 'fail' }) | Should Be 1 }
    It 'is 2, never 0, without a check or with a status it does not know' {
        Get-GateExitCode @() | Should Be 2
        Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'passed' }) | Should Be 2
        Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b' }) | Should Be 2
    }
}
