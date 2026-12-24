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
    It 'is noise when 4 of 6 rounds have the sign of the median (below 80 %)' {
        $v = Get-PerfRatioVerdict ([double[]]@(1.03, 1.04, 1.02, 1.05, 0.99, 0.98))
        $v.verdict | Should Be 'noise'
        $v.sameSign | Should Be '4/6'
        (Get-PerfRatioVerdict ([double[]]@(0.97, 0.96, 0.98, 0.95, 1.01, 1.02))).verdict | Should Be 'noise'
    }
    It 'is noise when the median is exactly 1: no round has its sign' {
        $v = Get-PerfRatioVerdict ([double[]]@(1, 1, 1))
        $v.verdict | Should Be 'noise'; $v.change | Should Be 0; $v.sameSign | Should Be '0/3'
        $v = Get-PerfRatioVerdict ([double[]]@(0.97, 1, 1.03))
        $v.verdict | Should Be 'noise'; $v.change | Should Be 0; $v.sameSign | Should Be '0/3'
    }
}
Describe 'Get-PerfMedianVerdict' {
    # The gate's re-measure on fresh copies (regression_gate.ps1): the sfz3 flip (about +-3.7 % per DLL image) becomes
    # per-run noise about the code's effect, so the 80 % same-sign rule is blind and the median decides.
    It 'is SLOWER for a real +2 % with the flip on fresh copies, which fails the 2 % rule' {
        $v = Get-PerfMedianVerdict ([double[]]@(1.057, 1.02, 1.02, 0.983, 1.02, 1.057, 1.02, 0.983, 1.02, 1.02, 1.02))
        $v.verdict | Should Be 'SLOWER'
        $v.change | Should Be 2
        Test-PerfSlowdownFails $v.verdict $v.change 2 | Should Be $true
    }
    It 'reads the flip alone as no change, which does not fail' {
        $v = Get-PerfMedianVerdict ([double[]]@(1.037, 1, 1, 0.963, 1, 1, 1.037, 1, 0.963, 1, 1))
        $v.change | Should Be 0
        $v.verdict | Should Be 'noise'
        Test-PerfSlowdownFails $v.verdict $v.change 2 | Should Be $false
    }
    It 'is faster for a median below 1, whatever the signs of the other rounds' {
        $v = Get-PerfMedianVerdict ([double[]]@(1.03, 0.99, 0.98, 1.04, 0.99))
        $v.verdict | Should Be 'faster'; $v.change | Should Be -1
    }
    It 'is SLOWER where the 80 % rule says noise' {
        $r = [double[]]@(1.03, 1.04, 1.02, 1.05, 0.99, 0.98)
        (Get-PerfRatioVerdict $r).verdict | Should Be 'noise'
        (Get-PerfMedianVerdict $r).verdict | Should Be 'SLOWER'
    }
    It 'is n/a with fewer than two ratios' {
        (Get-PerfMedianVerdict ([double[]]@(1.10))).verdict | Should Be 'n/a'
        (Get-PerfMedianVerdict ([double[]]@())).verdict | Should Be 'n/a'
    }
    It 'keeps the range and the spread of Get-PerfRatioVerdict' {
        $v = Get-PerfMedianVerdict ([double[]]@(1.01, 1.03))
        $v.min | Should Be 1; $v.max | Should Be 3; $v.spread | Should Be 2; $v.sameSign | Should Be '2/2'
    }
}
Describe 'Get-PerfQuantile' {
    It 'is linear between the two closest ranks, the median at 0.5' {
        $v = [double[]]@(5, 1, 4, 2, 3)
        Get-PerfQuantile $v 0.25 | Should Be 2
        Get-PerfQuantile $v 0.5 | Should Be (Get-PerfMedian $v)
        Get-PerfQuantile ([double[]]@(1, 2, 3, 4)) 0.25 | Should Be 1.75
        Get-PerfQuantile ([double[]]@(1, 2, 3, 4)) 0 | Should Be 1
        Get-PerfQuantile ([double[]]@(1, 2, 3, 4)) 1 | Should Be 4
        Get-PerfQuantile ([double[]]@(7)) 0.25 | Should Be 7
    }
    It 'leaves NaN out, and is NaN without values' {
        Get-PerfQuantile ([double[]]@(1, [double]::NaN, 2, 3, 4)) 0.25 | Should Be 1.75
        [double]::IsNaN((Get-PerfQuantile ([double[]]@()) 0.25)) | Should Be $true
    }
}
Describe 'Get-PerfLowerQuartileChange' {
    It "gives each side's 25th percentile and B's over A's as a change in percent" {
        $q = Get-PerfLowerQuartileChange ([double[]]@(10, 10, 10, 10, 11)) ([double[]]@(10.3, 10.3, 10.3, 10.3, 9))
        $q.a | Should Be 10; $q.b | Should Be 10.3; $q.change | Should Be 3
    }
    It "is not pulled down by a slow mode on A's side only, where the median of the ratios is" {
        # 6 of 11 A runs slow by 4 %, B 2.5 % slower than A's fast runs: the median passes, the quartiles do not
        $a = [double[]]@(1.04, 1.04, 1, 1, 1.04, 1, 1.04, 1, 1.04, 1.04, 1)
        $b = [double[]]@(1..11 | ForEach-Object { 1.025 })
        $ratios = [double[]]@(0..10 | ForEach-Object { $b[$_] / $a[$_] })
        (Get-PerfMedianVerdict $ratios).change | Should BeLessThan 2
        (Get-PerfLowerQuartileChange $a $b).change | Should Be 2.5
    }
    It 'is NaN when a side has no value' {
        [double]::IsNaN((Get-PerfLowerQuartileChange ([double[]]@()) ([double[]]@(1, 2))).change) | Should Be $true
        [double]::IsNaN((Get-PerfLowerQuartileChange ([double[]]@(1, 2)) ([double[]]@())).change) | Should Be $true
    }
}
Describe 'Get-PerfCoreBase' {
    It "reads the base of brimir_vkhost's core module" {
        $log = "vkhost: core module base 0x7ffb12340000`r`nvkhost: core Brimir 0.1`r`n"
        Get-PerfCoreBase $log | Should Be '0x7ffb12340000'
    }
    It 'is empty without the line' {
        Get-PerfCoreBase "vkhost: core Brimir 0.1`n" | Should Be ''
        Get-PerfCoreBase '' | Should Be ''
    }
}
Describe 'The timing scripts refuse -SelfCheckRounds below 2' {
    # Each script in a child PowerShell, with bin directories that hold no build: it must stop at the parameter, before
    # it looks for its inputs.
    $pwsh = (Get-Process -Id $PID).Path
    foreach ($script in 'measure.ps1', 'gpu_measure.ps1') {
        It "$script stops at the start, with the reason" {
            $out = & $pwsh -NoProfile -File (Join-Path $PSScriptRoot "..\$script") -A $TestDrive -B $TestDrive -SelfCheck -SelfCheckRounds 1 2>&1 | Out-String
            $LASTEXITCODE | Should Not Be 0
            $out | Should Match '-SelfCheckRounds must be at least 2'
        }
    }
}
Describe 'gpu_measure.ps1 -Api software' {
    # In a child PowerShell, with bin directories that hold no build: it must stop at the parameter.
    $pwsh = (Get-Process -Id $PID).Path
    It 'refuses an internal resolution above 1x, with the reason' {
        $out = & $pwsh -NoProfile -File (Join-Path $PSScriptRoot '..\gpu_measure.ps1') -A $TestDrive -B $TestDrive -Api software -Scales 4 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match 'software renderer has no internal resolution'
    }
    It 'refuses an API it does not know, naming software among the known' {
        $out = & $pwsh -NoProfile -File (Join-Path $PSScriptRoot '..\gpu_measure.ps1') -A $TestDrive -B $TestDrive -Api metal 2>&1 | Out-String
        $LASTEXITCODE | Should Not Be 0
        $out | Should Match "Unknown API 'metal' \(vulkan, opengl, software\)"
    }
    It 'refuses a scale above 1x when one side runs software' {
        $out = & $pwsh -NoProfile -File (Join-Path $PSScriptRoot '..\gpu_measure.ps1') -A $TestDrive -B $TestDrive -Api 'vulkan,software' -Scales '1,4' 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match 'software renderer has no internal resolution'
    }
}
Describe 'Get-GpuMeasureHostArgs' {
    $common = { param($r) Get-GpuMeasureHostArgs -HostApi $r -Bios 'b.bin' -Rom 'g.chd' -State 's.state' -Warmup 120 -Frames 1200 }
    It 'gives the Vulkan arguments gpu_measure.ps1 has always used' {
        (& $common vulkan) -join ' ' | Should Be '--bios b.bin --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game g.chd --load-state s.state --warmup 120 --frames 1200'
        (Get-GpuMeasureHostArgs -HostApi vulkan -Bios 'b.bin' -Rom 'g.chd' -State 's.state' -Warmup 120 -Frames 1200 -Scale 4) -join ' ' |
            Should Be '--bios b.bin --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game g.chd --load-state s.state --warmup 120 --frames 1200 --internal-resolution 4'
    }
    It 'gives the software renderer without a Vulkan context' {
        (& $common software) -join ' ' | Should Be '--bios b.bin --fixed-date --hash --game g.chd --load-state s.state --warmup 120 --frames 1200'
    }
    It 'keeps a path with spaces as one argument' {
        $a = Get-GpuMeasureHostArgs -HostApi software -Bios 'C:\a b\bios.bin' -Rom 'g.chd' -State 's.state' -Warmup 1 -Frames 2
        $a[1] | Should Be 'C:\a b\bios.bin'
    }
    It 'refuses an internal resolution with the software renderer, and an API it does not know' {
        { Get-GpuMeasureHostArgs -HostApi software -Bios 'b' -Rom 'g' -State 's' -Warmup 1 -Frames 2 -Scale 2 } | Should Throw 'software renderer has no internal resolution'
        { Get-GpuMeasureHostArgs -HostApi metal -Bios 'b' -Rom 'g' -State 's' -Warmup 1 -Frames 2 } | Should Throw "Unknown API 'metal'"
    }
}
Describe 'Get-PerfSwFallback' {
    # Lines of a brimir_vkhost run without --vulkan (68dded3): the software renderer, every frame a software frame.
    $report = "[core info] [Brimir] Device report: renderer software; GPU `"none`"; Vulkan API none (renderer needs 1.2); host threads 16; fallback `"none`"`n"
    $frames = "vkhost: recorded 1200 frames (0 hardware), warmup 120`n"
    $end = "vkhost: timing: 7.331 ms/frame (7.331 without the host readback), 1200 frames`n"
    It 'accepts a run on the software renderer' { Get-PerfSwFallback ($report + $frames + $end) | Should Be '' }
    It 'rejects a run on another renderer' {
        $log = $report.Replace('renderer software', 'renderer vulkan') + $frames + $end
        Get-PerfSwFallback $log | Should Match 'renderer vulkan'
    }
    It 'rejects a run with hardware frames' {
        Get-PerfSwFallback ($report + "vkhost: recorded 1200 frames (1200 hardware), warmup 120`n" + $end) | Should Match '1200 hardware'
    }
    It 'rejects a log without the device report or the frame count' {
        Get-PerfSwFallback ($frames + $end) | Should Match 'Device report'
        Get-PerfSwFallback ($report + $end) | Should Match 'recorded'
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
    It 'reads where the run mapped a module with -ModuleName, and nothing without' {
        $wait = @('/c', 'ping -n 2 127.0.0.1 >nul')
        $r = Invoke-PerfPinnedRun $env:ComSpec $wait $mask 100 0 -ModuleName 'kernel32.dll'
        $r.exit | Should Be 0
        $r.moduleBase | Should Match '^0x[0-9a-f]+$'
        (Invoke-PerfPinnedRun $env:ComSpec @('/c', 'exit 0') $mask 100 0).moduleBase | Should Be ''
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
Describe 'Get-PerfGlFallback' {
    # Lines of brimir_vkhost --opengl runs (f76318e; the VDP1 lines plan 3b's): the plain run, and what each kind of
    # fallback logs. $active holds both renderer lines of a run with VDP1 on the GPU; $summary is its statistics line,
    # logged when the renderer detaches.
    $ready = "[core info] [Brimir] OpenGL frame output ready`n"
    $vdp2 = "[core info] [Brimir] OpenGL VDP2 renderer active`n"
    $vdp1 = "[core info] [Brimir] OpenGL VDP1 renderer active (VDP1 on the GPU)`n"
    $active = $vdp2 + $vdp1
    $at = "[core info] [Brimir] Internal resolution: frames at 1x (requested 1x)`n"
    $summary = "[core info] [Brimir] VDP1 on the GPU: 1199 ops-only submits, 0 sync submits (reads 0, saves 0, detaches 0, dumps 0; 0.000 ms, max 0.000 ms), fence waits (reads 0, saves 0; 0.000 ms, max 0.000 ms), refused 0 (output 0), readback slices 2398, merged 2398 (1.234 ms)`n"
    $end = $summary + "vkhost: recorded 1200 frames (1200 hardware), warmup 120`nvkhost: timing: 9.089 ms/frame (7.717 without the host readback), 1200 frames`n"
    $endSw = "vkhost: recorded 1200 frames (1200 hardware), warmup 120`nvkhost: timing: 9.089 ms/frame (7.717 without the host readback), 1200 frames`n"
    It 'accepts a run on the OpenGL VDP renderer with VDP1 on the GPU' {
        Get-PerfGlFallback ($ready + $active + $at + $end) | Should Be ''
    }
    It 'rejects VDP1 in software, VDP1 on the GPU unavailable or no statistics line' {
        Get-PerfGlFallback ($ready + $vdp2 + $at + $end) | Should Match "0 'OpenGL VDP1 renderer active \(VDP1 on the GPU\)'"
        $log = $ready + $vdp2 + "[core warn] [Brimir] VDP1 on the GPU unavailable; VDP1 in software`n" + $at + $endSw
        Get-PerfGlFallback $log | Should Match 'VDP1 on the GPU unavailable'
        Get-PerfGlFallback ($ready + $active + $at + $endSw) | Should Match "0 'VDP1 on the GPU: \.\.\.' statistics lines"
    }
    It 'rejects a second VDP1 statistics line (a second renderer)' {
        Get-PerfGlFallback ($ready + $active + $at + $summary + $end) | Should Match "2 'VDP1 on the GPU: \.\.\.' statistics lines"
    }
    It 'accepts a software-VDP1 case on the OpenGL VDP2 renderer, and only with VDP1 in software' {
        Get-PerfGlFallback ($ready + $vdp2 + $at + $endSw) -SoftwareVdp1 | Should Be ''
        Get-PerfGlFallback ($ready + $active + $at + $endSw) -SoftwareVdp1 | Should Match "1 'OpenGL VDP1 renderer active \(VDP1 on the GPU\)'"
        Get-PerfGlFallback ($ready + $vdp2 + $at + $end) -SoftwareVdp1 | Should Match "1 'VDP1 on the GPU: \.\.\.' statistics lines"
    }
    It 'rejects the software renderer and the draw-only output' {
        $log = "[core warn] [Brimir] OpenGL renderer unavailable, falling back to software: the frontend refused an OpenGL 4.3 core context`n" + $end
        Get-PerfGlFallback $log | Should Match 'falling back to software'
        $log = "[core warn] [Brimir] OpenGL compute frame output unavailable (OpenGL 3.3 < 4.3); using draw-only frame output`n" + $at + $end
        Get-PerfGlFallback $log | Should Match 'using draw-only frame output'
    }
    It 'rejects a renderer that could not attach or left' {
        $log = $ready + "[core warn] [Brimir] OpenGL VDP2 renderer unavailable (x); software renderer with the GPU frame output`n" + $at + $end
        Get-PerfGlFallback $log | Should Match 'OpenGL VDP2 renderer unavailable'
        Get-PerfGlFallback ($ready + $active + $at + "[core info] [Brimir] OpenGL VDP2 renderer off`n" + $end) | Should Match 'renderer off'
    }
    It 'rejects a second context, a missing renderer line and frames that are not hardware frames' {
        Get-PerfGlFallback ($ready + $active + $at + $ready + $active + $end) | Should Match "2 'OpenGL frame output ready'"
        Get-PerfGlFallback ($ready + $at + $end) | Should Match "0 'OpenGL VDP2 renderer active'"
        Get-PerfGlFallback ($ready + $active + $at + $summary + "vkhost: recorded 1200 frames (1199 hardware), warmup 120`n") | Should Match 'not every frame'
        Get-PerfGlFallback ($ready + $active + $at + $summary) | Should Match 'recorded N frames'
    }
    It 'rejects another scale, or no scale line' {
        Get-PerfGlFallback ($ready + $active + "[core info] [Brimir] Internal resolution: frames at 1x (requested 2x)`n" + $end) | Should Match 'requested 2x'
        Get-PerfGlFallback ($ready + $active + $end) | Should Match 'Internal resolution'
    }
    # Plan 4b: OpenGL at 2x-4x with VDP1 upscaling (the core's lines, as on Vulkan: gpu_vdp_renderer_core.cpp).
    $surface = "[core warn] [Brimir] VDP1 upscaling: sprite surface at 4x (80 MiB)`n"
    $at4 = "[core info] [Brimir] Internal resolution: frames at 4x (requested 4x)`n"
    It 'accepts a 4x run with VDP1 upscaling on at -Scale 4, and only there' {
        Get-PerfGlFallback ($surface + $ready + $active + $at4 + $end) -Scale 4 | Should Be ''
        Get-PerfGlFallback ($surface + $ready + $active + $at4 + $end) |
            Should Match 'frames at 4x \(requested 4x\), not 1x'
    }
    It 'rejects a 4x run whose frames were at another scale' {
        $at2 = "[core info] [Brimir] Internal resolution: frames at 2x (requested 4x)`n"
        Get-PerfGlFallback ($surface + $ready + $active + $at4 + $at2 + $end) -Scale 4 | Should Match 'frames at 2x'
    }
    It 'rejects a 4x run whose VDP1 upscaling went off, or whose sprite surface could not be allocated' {
        $off = "[core warn] [Brimir] VDP1 upscaling off at 4x: the GPU is short of memory`n"
        Get-PerfGlFallback ($surface + $ready + $active + $at4 + $off + $end) -Scale 4 |
            Should Match 'VDP1 upscaling off at 4x: the GPU is short of memory'
        $failed = '[core warn] [Brimir] VDP1 upscaling: the 4x sprite surface could not be allocated ' +
            "(out of memory); VDP1 upscaling off at this internal resolution`n"
        Get-PerfGlFallback ($failed + $ready + $active + $at4 + $end) -Scale 4 |
            Should Match 'the 4x sprite surface could not be allocated'
    }
    It 'keeps the 1x judgement without -Scale' {
        Get-PerfGlFallback ($ready + $active + $at + $end) -Scale 1 | Should Be ''
        Get-PerfGlFallback ($ready + $active + $at + $end) -Scale 4 |
            Should Match 'frames at 1x \(requested 1x\), not 4x'
    }
}
Describe 'Get-PerfProbeStat' {
    # brimir_vkhost --probe's summary lines (tools/vkhost/main.cpp PrintProbeSummary: %-14s, then median max mean p99).
    It 'reads the mean and the 99th percentile of a probe line' {
        $s = Get-PerfProbeStat "vkhost: probe: frame_gpu_us   median 5.0 max 9.0 mean 5.2 p99 8.1`n" 'frame_gpu_us'
        $s.mean | Should Be 5.2
        $s.p99 | Should Be 8.1
    }
    It 'takes the named line among the others' {
        $log = "vkhost: probe: vdp1_record_us median 1.0 max 2.0 mean 1.1 p99 1.9`r`n" +
            "vkhost: probe: vdp1_gpu_us    median 310.5 max 470.0 mean 320.25 p99 455.5`r`n" +
            "vkhost: probe: frame_gpu_us   median 5.0 max 9.0 mean 5.2 p99 8.1`r`n"
        $s = Get-PerfProbeStat $log 'vdp1_gpu_us'
        $s.mean | Should Be 320.25
        $s.p99 | Should Be 455.5
    }
    It 'is $null without the line' {
        Get-PerfProbeStat "vkhost: probe: vdp1_gpu_us    median 1.0 max 2.0 mean 1.1 p99 1.9`n" 'frame_gpu_us' |
            Should Be $null
        Get-PerfProbeStat '' 'vdp1_gpu_us' | Should Be $null
    }
}
Describe 'Get-PerfPassStat' {
    # brimir_vkhost --probe-passes' summary lines (PrintPassSummary: %-16s, then mean median p99 max active).
    It 'reads the mean and the 99th percentile of a pass line' {
        $log = "vkhost: passes: nx_total         mean 1.0 median 0.9 p99 2.0 max 2.5 active 600 active_mean 1.0`n" +
            "vkhost: passes: all_total        mean 4.1 median 4.0 p99 7.7 max 9.9 active 600 active_mean 4.1`n"
        $s = Get-PerfPassStat $log 'all_total'
        $s.mean | Should Be 4.1
        $s.p99 | Should Be 7.7
    }
    It 'is $null without the line' {
        Get-PerfPassStat "vkhost: passes: 600 VDP2 frames`n" 'all_total' | Should Be $null
    }
}
Describe 'New-GpuProbeRow' {
    # gpu_probe.csv's row of one case: the figures of an accepted case; none of a rejected one, whichever run failed.
    $vdp1 = [pscustomobject]@{ mean = 320.25; p99 = 455.5 }
    $frame = [pscustomobject]@{ mean = 621.6; p99 = 4936.4 }
    $pass = [pscustomobject]@{ mean = 492.0; p99 = 519.5 }
    $figures = 'cpu', 'vdp1_gpu_mean', 'vdp1_gpu_p99', 'frame_gpu_mean', 'frame_gpu_p99', 'passes_mean', 'passes_p99'
    It 'has the CSV columns in order' {
        $r = New-GpuProbeRow 'opengl' 'gh' 4 5.636 $vdp1 $frame $null @()
        ($r.PSObject.Properties.Name -join ',') | Should Be ('api,game,scale,cpu,vdp1_gpu_mean,vdp1_gpu_p99,' +
            'frame_gpu_mean,frame_gpu_p99,passes_mean,passes_p99,rejected')
    }
    It 'keeps every figure of an accepted case' {
        $r = New-GpuProbeRow 'vulkan' 'gh' 1 5.255 $vdp1 $null $pass @()
        $r.cpu | Should Be 5.255
        $r.vdp1_gpu_mean | Should Be 320.25
        $r.vdp1_gpu_p99 | Should Be 455.5
        $r.frame_gpu_mean | Should Be ''
        $r.passes_mean | Should Be 492.0
        $r.passes_p99 | Should Be 519.5
        $r.rejected | Should Be ''
    }
    It 'clears the probe run''s figures when the --probe-passes run is rejected' {
        $r = New-GpuProbeRow 'vulkan' 'gh' 4 5.669 $vdp1 $null $null @('--probe-passes run: exit 1')
        foreach ($k in $figures) { $r.$k | Should Be '' }
        $r.rejected | Should Be '--probe-passes run: exit 1'
    }
    It 'clears vdp1_gpu_us and cpu when an OpenGL run has no frame_gpu_us line' {
        $why = @("no 'vkhost: probe: frame_gpu_us' line")
        $r = New-GpuProbeRow 'opengl' 'gh' 4 5.636 $vdp1 $null $null $why
        foreach ($k in $figures) { $r.$k | Should Be '' }
        $r.rejected | Should Be "no 'vkhost: probe: frame_gpu_us' line"
    }
    It 'joins the reasons of both runs' {
        $r = New-GpuProbeRow 'vulkan' 'gh' 2 $null $null $null $null @('exit 1', '--probe-passes run: exit 1')
        $r.rejected | Should Be 'exit 1; --probe-passes run: exit 1'
        foreach ($k in $figures) { $r.$k | Should Be '' }
    }
}
Describe 'gpu_probe.ps1' {
    # In a child PowerShell with a bin directory that holds no build: it must stop before any run.
    $pwsh = (Get-Process -Id $PID).Path
    $script = Join-Path $PSScriptRoot '..\gpu_probe.ps1'
    It 'refuses an unknown API' {
        $out = & $pwsh -NoProfile -File $script -Bin $TestDrive -Api metal 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match "Unknown API 'metal'"
    }
    It 'stops at a missing host, before any run' {
        $out = & $pwsh -NoProfile -File $script -Bin $TestDrive -Api opengl -Scales '1,4' 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match 'Missing brimir_vkhost\.exe'
    }
    It 'refuses a scale outside 1-4' {
        $out = & $pwsh -NoProfile -File $script -Bin $TestDrive -Scales 5 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match "Invalid scale '5'"
    }
}
Describe 'Get-GpuMeasureHostArgs' {
    It 'builds the Vulkan run as before -Api existed' {
        (Get-GpuMeasureHostArgs 'vulkan' 'b.bin' 'g.chd' 's.state' 120 1200 1) -join ' ' |
            Should BeExactly '--bios b.bin --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game g.chd --load-state s.state --warmup 120 --frames 1200'
        (Get-GpuMeasureHostArgs 'vulkan' 'b.bin' 'g.chd' 's.state' 1000 600 4) -join ' ' |
            Should BeExactly '--bios b.bin --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game g.chd --load-state s.state --warmup 1000 --frames 600 --internal-resolution 4'
    }
    It 'builds the OpenGL run' {
        (Get-GpuMeasureHostArgs 'opengl' 'b.bin' 'g.chd' 's.state' 120 1200 1) -join ' ' |
            Should BeExactly '--bios b.bin --fixed-date --opengl --no-validation --hash --game g.chd --load-state s.state --warmup 120 --frames 1200'
    }
    It 'keeps arguments with spaces as one element' {
        $a = Get-GpuMeasureHostArgs 'vulkan' 'C:\x y\b.bin' 'C:\r\G H (USA).chd' 's.state' 120 1200 1
        $a[1] | Should BeExactly 'C:\x y\b.bin'
        $a[8] | Should BeExactly 'C:\r\G H (USA).chd'
    }
}
Describe 'Get-GpuMeasureApiText' {
    It 'keeps the Vulkan report text without -Api' {
        $t = Get-GpuMeasureApiText 'c1' 'c2' 'vulkan' 'vulkan'
        $t.title | Should BeExactly '# gpu_measure: A c1 vs B c2'
        $t.ran | Should BeExactly 'Vulkan (`--vulkan --gpu-vdp1 --no-validation`)'
        $t.valid | Should BeExactly "its log shows the GPU renderer with VDP1 on the GPU at the case's scale for the whole run"
        $t.mixed | Should BeExactly ''
        $t.metric | Should BeExactly "total = ms/frame of the recorded frames with the host's readback of every frame (its wait for the GPU and its copy), cpu = without the readback; both are the host's means"
    }
    It 'describes the software renderer when both run software' {
        $t = Get-GpuMeasureApiText 'c1' 'c2' 'software' 'software'
        $t.title | Should BeExactly '# gpu_measure: A c1 (software) vs B c2 (software)'
        $t.ran | Should BeExactly 'the software renderer through the core (no `--vulkan`)'
        $t.valid | Should BeExactly 'its log shows the software renderer and no hardware frame'
        $t.metric | Should Match '^total = cpu = '
        $t.mixed | Should BeExactly ''
    }
    It 'names each side''s renderer when one side runs software' {
        $t = Get-GpuMeasureApiText 'c1' 'c1' 'opengl' 'software'
        $t.ran | Should BeExactly 'A on OpenGL (`--opengl --no-validation`), B on the software renderer through the core (no `--vulkan`)'
        $t.valid | Should Match 'software: the software renderer and no hardware frame'
        $t.mixed | Should Match 'two different renderers \(A opengl, B software\)'
    }
    It 'names the API of both sides when both run OpenGL, with no mixed-API note' {
        $t = Get-GpuMeasureApiText 'c1' 'c2' 'opengl' 'opengl'
        $t.title | Should BeExactly '# gpu_measure: A c1 (opengl) vs B c2 (opengl)'
        $t.ran | Should BeExactly 'OpenGL (`--opengl --no-validation`)'
        $t.mixed | Should BeExactly ''
    }
    It "judges an OpenGL run at the case's scale" {
        $t = Get-GpuMeasureApiText 'c1' 'c1' 'vulkan' 'opengl'
        $t.valid | Should Match ('OpenGL: the VDP2 renderer on the compute frame output, every frame a hardware ' +
            "frame at the case's scale")
        $t.valid | Should Not Match '1x'
        (Get-GpuMeasureApiText 'c1' 'c1' 'opengl' 'software').valid | Should Not Match '1x'
    }
    It 'says that a mixed-API verdict is not a regression verdict, and what the self-check covers' {
        $t = Get-GpuMeasureApiText 'c1' 'c1' 'vulkan' 'opengl'
        $t.title | Should BeExactly '# gpu_measure: A c1 (vulkan) vs B c1 (opengl)'
        $t.ran | Should BeExactly 'A on Vulkan (`--vulkan --gpu-vdp1 --no-validation`), B on OpenGL (`--opengl --no-validation`)'
        $t.mixed | Should Match 'two different renderers \(A vulkan, B opengl\)'
        $t.mixed | Should Match 'not a regression verdict'
        $t.mixed | Should Match 'read the table'
        $t.mixed | Should Match "self-check \(-SelfCheck\) covers A's API \(vulkan\) only"
    }
}
Describe 'gpu_measure.ps1 -Api' {
    # In a child PowerShell with bin directories that hold no build: it must stop at the parameter.
    $pwsh = (Get-Process -Id $PID).Path
    $script = Join-Path $PSScriptRoot '..\gpu_measure.ps1'
    It 'refuses an unknown API' {
        $out = & $pwsh -NoProfile -File $script -A $TestDrive -B $TestDrive -Api metal 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match "Unknown API 'metal'"
    }
    It 'takes OpenGL at 1x and 4x (D14), and stops at the missing host instead' {
        $out = & $pwsh -NoProfile -File $script -A $TestDrive -B $TestDrive -Api 'vulkan,opengl' -Scales '1,4' 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match 'Missing brimir_vkhost\.exe'
        $out | Should Not Match '1x only'
    }
    It 'refuses more than two APIs' {
        $out = & $pwsh -NoProfile -File $script -A $TestDrive -B $TestDrive -Api 'vulkan,opengl,vulkan' -Scales 1 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match 'one API'
    }
}
Describe 'gpu_measure.ps1 -FreshCopies' {
    # In a child PowerShell with bin directories that hold no build: it must stop at the parameter.
    $pwsh = (Get-Process -Id $PID).Path
    $script = Join-Path $PSScriptRoot '..\gpu_measure.ps1'
    It 'refuses -SelfCheck, with the reason' {
        $out = & $pwsh -NoProfile -File $script -A $TestDrive -B $TestDrive -FreshCopies -SelfCheck 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match '-FreshCopies cannot be combined with -SelfCheck'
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
    It 'names the case files of each side' {
        Remove-Item (Join-Path $n 'vf2_4x.txt')
        $r = Compare-GateHashDirs $b $n
        ($r.baseNames -join ',') | Should Be 'bios_1x,vf2_4x'
        ($r.newNames -join ',') | Should Be 'bios_1x'
    }
}
Describe 'Read-GateCaseList' {
    It 'reads the case names of cases.txt, one per line' {
        $f = Join-Path $TestDrive 'cases.txt'
        "bios_1x`n vf2_4x `n`n" | Set-Content $f
        (@(Read-GateCaseList $f) -join ',') | Should Be 'bios_1x,vf2_4x'
    }
    It 'is empty without the file' { @(Read-GateCaseList (Join-Path $TestDrive 'none\cases.txt')).Count | Should Be 0 }
}
Describe 'gpu_hash_runs.ps1 writes its case list' {
    # The script in a child PowerShell, with a host that exits at once (whoami.exe under the host's name) and a -Roms
    # directory without a game: every BIOS case runs and fails, every game is skipped.
    $bin = Join-Path $TestDrive 'bin'; $roms = Join-Path $TestDrive 'roms'; $out = Join-Path $TestDrive 'hash'
    New-Item -ItemType Directory $bin, $roms | Out-Null
    Copy-Item (Join-Path $env:SystemRoot 'System32\whoami.exe') (Join-Path $bin 'brimir_vkhost.exe')
    & (Get-Process -Id $PID).Path -NoProfile -File (Join-Path $PSScriptRoot '..\gpu_hash_runs.ps1') -Out $out -Bin $bin -Games -Roms $roms *> $null
    $code = $LASTEXITCODE
    $names = @(Read-GateCaseList "$out-logs\cases.txt")
    $files = @(Get-ChildItem -LiteralPath $out -Filter '*.txt' | ForEach-Object BaseName)
    It 'names every case it set out to run, the cases of a skipped game included' {
        $code | Should Be 1
        $names.Count | Should Be 51
        @($names | Select-Object -Unique).Count | Should Be 51
        foreach ($n in 'bios_1x', 'bios_2x_dump', 'rally_1x', 'sfz3_4x', 'vf2_state_1x_dump', 'pdz_state_2x_runahead', 'astal_state_4x') {
            ($names -contains $n) | Should Be $true
        }
    }
    It 'keeps the list out of the compared files' {
        $files.Count | Should Be 14
        @($files | Where-Object { $_ -notlike 'bios_*' }).Count | Should Be 0
    }
    It 'is an error for the gate, on both sides alike: a case of the list has no file' {
        $s = Get-GateHashStatus 1 1 (Compare-GateHashDirs $out $out) $names $names
        $s.status | Should Be 'error'; $s.detail | Should Match 'base run: exit 1, no case file for rally_1x'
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
    It 'is an error without an exit code, although every pair is the same' {
        $s = Get-GateProveStatus $null @(& $rows) $cases
        $s.status | Should Be 'error'; $s.detail | Should Be 'no exit code'
        (Get-GateProveStatus '' @(& $rows) $cases).status | Should Be 'error'
    }
}
Describe 'Get-GateHashStatus' {
    # The cases each run set out to run (its cases.txt), and a result of Compare-GateHashDirs for the case files the
    # two sides have.
    $list = 'bios_1x', 'vf2_4x', 'gh_state_4x'
    $c = { param([string[]]$base = $list, [string[]]$new = $list, [string[]]$differing = @())
        $all = @($base + $new | Where-Object { $_ } | Sort-Object -Unique)
        $m = @($all | Where-Object { $base -notcontains $_ -or $new -notcontains $_ })
        [pscustomobject]@{ cases = $all.Count; baseCases = @($base).Count; newCases = @($new).Count; baseNames = @($base); newNames = @($new)
            differing = @($differing); missing = $m; ok = $all.Count -gt 0 -and -not @($differing).Count -and -not $m.Count } }
    $hash = { param($baseExit, $newExit, $compare, [string[]]$baseList = $list, [string[]]$newList = $list)
        Get-GateHashStatus $baseExit $newExit $compare $baseList $newList }
    $short = 'bios_1x', 'gh_state_4x'
    It 'passes two complete runs with the same files' {
        $s = & $hash 0 0 (& $c)
        $s.status | Should Be 'pass'; $s.detail | Should Be '3 cases identical'
    }
    It 'fails a differing case, and names it' {
        $s = & $hash 0 0 (& $c $list $list 'vf2_4x')
        $s.status | Should Be 'fail'; $s.detail | Should Match 'differing: vf2_4x'
    }
    It 'is an error when a case of the list has no file on one side' {
        $s = & $hash 0 0 (& $c $list $short)
        $s.status | Should Be 'error'; $s.detail | Should Be 'new run: no case file for vf2_4x'
    }
    It 'is an error when both runs are short alike: the same files on both sides, a case of the list on neither' {
        $s = & $hash 0 0 (& $c $short $short)
        $s.status | Should Be 'error'
        $s.detail | Should Be 'base run: no case file for vf2_4x; new run: no case file for vf2_4x'
    }
    It 'is an error on a case file that is not in the list' {
        $s = & $hash 0 0 (& $c ($list + 'extra_1x') ($list + 'extra_1x'))
        $s.status | Should Be 'error'; $s.detail | Should Match 'base run: unexpected case file extra_1x'
    }
    It 'is an error when a run left no case list' {
        $s = & $hash 0 0 (& $c) @() $list
        $s.status | Should Be 'error'; $s.detail | Should Be 'base run: no case list (cases.txt)'
        (& $hash 0 0 (& $c) $list $null).detail | Should Be 'new run: no case list (cases.txt)'
    }
    It 'is an error when the two runs set out to run different cases, each complete by its own list' {
        $s = & $hash 0 0 (& $c $list $short) $list $short
        $s.status | Should Be 'error'; $s.detail | Should Match 'the two runs have different case lists: vf2_4x'
    }
    It 'is an error for two runs without a case' {
        (& $hash 0 0 (& $c @() @())).status | Should Be 'error'
        (& $hash 0 0 (& $c @() @()) @() @()).status | Should Be 'error'
    }
    It 'fails a run that exits 1 with a file for every case (a case failed), even with the same files' {
        (& $hash 1 0 (& $c)).status | Should Be 'fail'
        $s = & $hash 0 1 (& $c)
        $s.status | Should Be 'fail'; $s.detail | Should Match 'new run: exit 1 \(a case failed\)'
    }
    It 'is an error when a run exits 1 and a case has no file (a game was skipped)' {
        $s = & $hash 1 1 (& $c $short $short)
        $s.status | Should Be 'error'; $s.detail | Should Match 'base run: exit 1, no case file for vf2_4x'
    }
    It 'is an error when a run exits with another code' {
        (& $hash 2 0 (& $c)).status | Should Be 'error'
        (& $hash 0 5 (& $c)).status | Should Be 'error'
        (& $hash 2 1 (& $c)).status | Should Be 'error'
    }
    It 'is an error when a run failed before it wrote its case list' {
        $s = & $hash 2 0 (& $c @() $list) @() $list
        $s.status | Should Be 'error'; $s.detail | Should Match '^base run: exit 2'
    }
    It 'is an error when a run exits 1 and left no case file' {
        $s = & $hash 0 1 (& $c $list @())
        $s.status | Should Be 'error'; $s.detail | Should Match 'new run: exit 1, no case file for bios_1x, vf2_4x, gh_state_4x'
    }
    It 'is an error without an exit code, although the files are the same' {
        $s = & $hash $null 0 (& $c)
        $s.status | Should Be 'error'; $s.detail | Should Be 'base run: no exit code'
        (& $hash 0 '' (& $c)).detail | Should Be 'new run: no exit code'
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
    It 'is an error without an exit code, although no row is slower' {
        $s = & $measure $null (& $swRows)
        $s.status | Should Be 'error'; $s.detail | Should Be 'no exit code'
        (& $gpu '' (& $vkRows)).status | Should Be 'error'
    }
}
Describe 'Get-GateCheckNames' {
    It 'names the five checks in the order the gate runs them' {
        (Get-GateCheckNames) -join ',' | Should Be 'sw-output,vk-output,sw-speed,sw-dll-speed,vk-speed'
    }
}
Describe 'Get-GateGameWindows' {
    It 'keeps the windows that load a game, in their order' {
        (Get-GateGameWindows @('gh', 'bios', 'vf2', 'sfz3')) -join ',' | Should Be 'gh,vf2,sfz3'
    }
    It 'is empty when no window loads a game' { @(Get-GateGameWindows @('bios')).Count | Should Be 0 }
}
Describe 'regression_gate.ps1 -Skip' {
    # In a child PowerShell: every parameter is checked before the first build, -Skip before -Rounds.
    $pwsh = (Get-Process -Id $PID).Path
    $gate = Join-Path $PSScriptRoot '..\regression_gate.ps1'
    It 'knows sw-dll-speed' {
        $out = & $pwsh -NoProfile -File $gate -Base HEAD -Skip 'sw-dll-speed' -Rounds 1 -Out (Join-Path $TestDrive 'gate1') 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match '-Rounds must be at least 2'
    }
    It 'names sw-dll-speed among the known checks' {
        $out = & $pwsh -NoProfile -File $gate -Base HEAD -Skip 'sw-dll' -Out (Join-Path $TestDrive 'gate2') 2>&1 | Out-String
        $LASTEXITCODE | Should Be 2
        $out | Should Match "Unknown check 'sw-dll'.*sw-dll-speed"
    }
    It 'refuses software windows without a game while sw-dll-speed runs, and not when it is skipped' {
        $out = & $pwsh -NoProfile -File $gate -Base HEAD -SwWindows 'bios' -Rounds 1 -Out (Join-Path $TestDrive 'gate3') 2>&1 | Out-String
        $out | Should Match 'sw-dll-speed needs a window with a game'
        $out = & $pwsh -NoProfile -File $gate -Base HEAD -SwWindows 'bios' -Skip 'sw-dll-speed' -Rounds 1 -Out (Join-Path $TestDrive 'gate4') 2>&1 | Out-String
        $out | Should Match '-Rounds must be at least 2'
    }
}
Describe 'Test-GateSameSource' {
    $head = 'b' * 40
    It 'is true for a clean tree at the base commit' { Test-GateSameSource $head $head '' | Should Be $true }
    It 'is true when the tree has untracked files only' {
        Test-GateSameSource $head $head '?? ocr_result.json' | Should Be $true
        Test-GateSameSource $head $head "?? ocr_result.json`r`n?? notes/" | Should Be $true
    }
    It 'is false when the tree has a change to a tracked file' {
        Test-GateSameSource $head $head " M src/gpu/x.cpp`n?? ocr_result.json" | Should Be $false
        Test-GateSameSource $head $head 'A  src/gpu/new.cpp' | Should Be $false
        Test-GateSameSource $head $head ' D tools/perf/prove.ps1' | Should Be $false
    }
    It 'is false for another commit, clean or not' {
        Test-GateSameSource $head ('c' * 40) '' | Should Be $false
        Test-GateSameSource $head ('c' * 40) '?? ocr_result.json' | Should Be $false
    }
    It 'is true for two builds without a recorded commit: they cannot be told apart' {
        Test-GateSameSource '' '' '' | Should Be $true
        Test-GateSameSource '(no provenance.json)' '(no provenance.json)' '' | Should Be $true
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
    $pass = & $checks pass, pass, pass, pass
    It 'names the parameters of a run that passed with other parameters than the defaults' {
        Get-GateVerdict $pass -Changed '-Rounds 2', '-SwWindows gh' | Should Be 'GATE: PASS (reduced: -Rounds 2 -SwWindows gh)'
        Get-GateVerdict $pass -Changed @() | Should Be 'GATE: PASS'
        Get-GateExitCode $pass | Should Be 0
    }
    It 'names them only on PASS' {
        Get-GateVerdict @(& $checks pass, fail, pass, pass) -Changed '-Rounds 2' | Should Be 'GATE: FAIL'
        Get-GateVerdict @(& $checks pass, pass, skipped, skipped) -Changed '-Rounds 2' | Should Be 'GATE: INCOMPLETE (skipped: sw-speed, vk-speed)'
    }
    $nothing = 'nothing to compare: base and tree are the same commit'
    It 'is INCOMPLETE, never PASS, when base and tree are the same source' {
        Get-GateVerdict $pass -SameSource $true | Should Be "GATE: INCOMPLETE ($nothing)"
        Get-GateVerdict $pass -Changed '-Rounds 2' -SameSource $true | Should Be "GATE: INCOMPLETE ($nothing)"
        Get-GateVerdict @(& $checks pass, pass, skipped, skipped) -SameSource $true | Should Be "GATE: INCOMPLETE ($nothing; skipped: sw-speed, vk-speed)"
    }
    It 'is FAIL when a check of a source against itself failed or ended with an error' {
        Get-GateVerdict @(& $checks pass, fail, pass, pass) -SameSource $true | Should Be 'GATE: FAIL'
        Get-GateVerdict @(& $checks error, pass, pass, pass) -SameSource $true | Should Be 'GATE: FAIL'
    }
    # The three situations of a tree whose four checks passed, from the two builds' commits and the tree's
    # `git status --porcelain` at build.
    $gate = { param($base, $tree, $status)
        $same = Test-GateSameSource $base $tree $status
        "$(Get-GateExitCode $pass -SameSource $same) $(Get-GateVerdict $pass -SameSource $same)" }
    It 'does not pass a clean tree compared with its own commit' {
        & $gate ('b' * 40) ('b' * 40) '?? ocr_result.json' | Should Be "3 GATE: INCOMPLETE ($nothing)"
    }
    It 'passes a tree with uncommitted tracked changes against its HEAD' {
        & $gate ('b' * 40) ('b' * 40) ' M src/gpu/x.cpp' | Should Be '0 GATE: PASS'
    }
    It 'passes a branch whose commit differs from its base, whatever its binaries (docs or scripts only)' {
        & $gate ('b' * 40) ('c' * 40) '' | Should Be '0 GATE: PASS'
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
Describe 'Get-GateRemeasureGame' {
    $row = { param($game, $scale, $total = 'noise', $totalChange = 0.4, $cpu = 'noise', $cpuChange = -0.2)
        [pscustomobject]@{ game = $game; scale = $scale; total_verdict = $total; total_change = $totalChange
            cpu_verdict = $cpu; cpu_change = $cpuChange } }
    $m = 'total', 'cpu'
    It 'names the one game whose rows failed by the slowdown rule' {
        $rows = @((& $row sfz3 1 SLOWER 3.9 SLOWER 3.9), (& $row gh 1))
        Get-GateRemeasureGame $rows $m 2 | Should Be 'sfz3'
        $rows = @((& $row sfz3 1 SLOWER 3.9), (& $row sfz3 4 noise 0.1 SLOWER 2.2), (& $row gh 1))
        Get-GateRemeasureGame $rows $m 2 | Should Be 'sfz3'
    }
    It 'reads the rows of a summary CSV (every value a string)' {
        $csv = Join-Path $TestDrive 'remeasure.csv'
        @((& $row sfz3 1 SLOWER 3.9 SLOWER 3.9), (& $row gh 1)) | Export-Csv $csv -NoTypeInformation
        Get-GateRemeasureGame @(Import-Csv $csv) $m 2 | Should Be 'sfz3'
    }
    It 'names none when two games failed' {
        Get-GateRemeasureGame @((& $row sfz3 1 SLOWER 3.9), (& $row burning 1 SLOWER 2.1)) $m 2 | Should Be ''
    }
    It 'names none when a metric was not measured' {
        Get-GateRemeasureGame @((& $row sfz3 1 SLOWER 3.9), (& $row gh 1 noise 0.4 'n/a' ([double]::NaN))) $m 2 |
            Should Be ''
        Get-GateRemeasureGame @((& $row sfz3 1 SLOWER 3.9 'n/a' ([double]::NaN))) $m 2 | Should Be ''
    }
    It 'names none without a failure' {
        Get-GateRemeasureGame @((& $row sfz3 1 SLOWER 1.9), (& $row gh 1)) $m 2 | Should Be ''
        Get-GateRemeasureGame @() $m 2 | Should Be ''
    }
}
Describe 'Get-GateCoreBases' {
    $run = { param($scale, $build, $base, $status = 'used')
        [pscustomobject]@{ game = 'sfz3'; scale = $scale; build = $build; status = $status; coreBase = $base } }
    It "counts each side's distinct bases over its used runs, per game x scale case" {
        $runs = @((& $run 1 A '0x7ff93c300000'), (& $run 1 A '0x7ff93bbb0000'), (& $run 1 A '0x7ff93c300000'),
            (& $run 1 A '0x7ff900000000' 'rejected'), (& $run 1 B ''), (& $run 1 B '0x7ff93c410000'),
            (& $run 4 A '0x7ff93a610000'), (& $run 4 B '0x7ff93c410000'), (& $run 4 B '0x7ff945140000'))
        $b = @(Get-GateCoreBases $runs)
        $b.Count | Should Be 2
        $b[0].case | Should Be 'sfz3 1'
        $b[0].A -join ',' | Should Be '0x7ff93bbb0000,0x7ff93c300000'
        $b[0].B -join ',' | Should Be '0x7ff93c410000'
        $b[1].case | Should Be 'sfz3 4'
        $b[1].A -join ',' | Should Be '0x7ff93a610000'
        $b[1].B -join ',' | Should Be '0x7ff93c410000,0x7ff945140000'
    }
    It 'gives one entry per case asked for, none for a case without runs' {
        $b = @(Get-GateCoreBases @((& $run 1 A '0x1'), (& $run 1 B '0x2')) @('sfz3 1', 'sfz3 4'))
        ($b | ForEach-Object case) -join ',' | Should Be 'sfz3 1,sfz3 4'
        @($b[1].A).Count + @($b[1].B).Count | Should Be 0
    }
    It 'reads gpu_measure.csv, and gives none without rows' {
        $csv = Join-Path $TestDrive 'runs.csv'
        @([pscustomobject]@{ tag = 't'; game = 'sfz3'; scale = 1; build = 'B'; status = 'used'; spacers = 2
                coreBase = '0x1' }) | Export-Csv $csv -NoTypeInformation
        $b = @(Get-GateCoreBases @(Import-Csv $csv) @('sfz3 1'))
        @($b[0].B).Count | Should Be 1
        @(Get-GateCoreBases @()).Count | Should Be 0
    }
}
Describe 'Get-GateRemeasuredStatus' {
    $first = [pscustomobject]@{ status = 'fail'; detail = 'sfz3 1 total 3.9 %' }
    $how = 're-measured: sfz3 on fresh copies of both builds, 11 rounds, by the median and the lower quartiles'
    $varied = [pscustomobject]@{ A = @('0x1', '0x2', '0x3'); B = @('0x4', '0x5', '0x6', '0x7') }
    $seen = 'core bases A: 3 distinct (0x1, 0x2, 0x3), B: 4 distinct (0x4, 0x5, 0x6, 0x7)'
    $pass = [pscustomobject]@{ status = 'pass'; detail = '1 case, none SLOWER by 2 % or more in total or cpu' }
    $fig = { param($case, $metric, $median, $quartile)
        [pscustomobject]@{ case = $case; metric = $metric; median = $median; quartile = $quartile } }
    # The lower quartiles pass: B's over A's below 2 %
    $figs = @((& $fig 'sfz3 1' total -0.95 -0.05), (& $fig 'sfz3 1' cpu -1.26 -0.1))
    $figText = ('figures sfz3 1 total median -0.95 %, lower quartile -0.05 %; sfz3 1 cpu median -1.26 %, lower ' +
        'quartile -0.1 %')
    It 'passes when the re-measure passes by the median and the lower quartiles and the bases varied on both sides' {
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $varied $figs 2
        $s.status | Should Be 'pass'
        $s.detail | Should Be "sfz3 1 total 3.9 %; ${how}: pass ($($pass.detail)); $figText; $seen"
    }
    It 'fails a real slowdown the re-measure confirms' {
        $second = [pscustomobject]@{ status = 'fail'; detail = 'sfz3 1 total 2.3 %' }
        $s = Get-GateRemeasuredStatus $first $second 'sfz3' $varied $figs 2
        $s.status | Should Be 'fail'
        $s.detail | Should Be "sfz3 1 total 3.9 %; ${how}: fail (sfz3 1 total 2.3 %); $figText; $seen"
    }
    It 'takes a re-measure that was not measured or ended with an error as it is, when the bases varied' {
        $nm = [pscustomobject]@{ status = 'not-measured'; detail = 'sfz3 1 cpu not measured' }
        (Get-GateRemeasuredStatus $first $nm 'sfz3' $varied $figs 2).status | Should Be 'not-measured'
        $err = [pscustomobject]@{ status = 'error'; detail = 'no exit code' }
        $s = Get-GateRemeasuredStatus $first $err 'sfz3' $varied $figs 2
        $s.status | Should Be 'error'
        $s.detail | Should Be "sfz3 1 total 3.9 %; ${how}: error (no exit code); $figText; $seen"
        $s = Get-GateRemeasuredStatus $first ([pscustomobject]@{ status = 'error'; detail = '' }) 'sfz3' $varied $figs 2
        $s.detail | Should Be "sfz3 1 total 3.9 %; ${how}: error; $figText; $seen"
    }
    It 'keeps the failure when a side saw fewer than 3 bases: one shared base can favour B' {
        $one = [pscustomobject]@{ A = @('0x1'); B = @('0x1') }
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $one $figs 2
        $s.status | Should Be 'fail'
        $s.detail | Should Be ("sfz3 1 total 3.9 %; ${how}: pass ($($pass.detail)); $figText; core bases A: 1 " +
            'distinct (0x1), B: 1 distinct (0x1); re-measure inconclusive: core bases did not vary (A: 1 ' +
            'distinct, B: 1 distinct)')
        $two = [pscustomobject]@{ A = $varied.A; B = @('0x4', '0x5') }
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $two $figs 2
        $s.status | Should Be 'fail'
        $s.detail | Should Match 'core bases did not vary \(A: 3 distinct, B: 2 distinct\)$'
    }
    It 'keeps the failure without bases, whatever the re-measure says' {
        $none = [pscustomobject]@{ A = @(); B = @() }
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $none $figs 2
        $s.status | Should Be 'fail'
        $s.detail | Should Match 'core bases A: 0 distinct, B: 0 distinct; re-measure inconclusive: .*\(A: 0 distinct'
        $err = [pscustomobject]@{ status = 'error'; detail = 'no exit code' }
        (Get-GateRemeasuredStatus $first $err 'sfz3' $null $figs 2).status | Should Be 'fail'
    }
    It 'keeps the failure when the median passes but a lower quartile does not, naming it' {
        # The flip on A's side only pulls the median down; B's lower quartile over A's still shows the slowdown
        $slow = @((& $fig 'sfz3 1' total 1.2 0.4), (& $fig 'sfz3 1' cpu 1.7 2.9))
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $varied $slow 2
        $s.status | Should Be 'fail'
        $s.detail | Should Be ("sfz3 1 total 3.9 %; ${how}: pass ($($pass.detail)); figures sfz3 1 total median " +
            '1.2 %, lower quartile 0.4 %; sfz3 1 cpu median 1.7 %, lower quartile 2.9 %; ' + $seen +
            "; lower quartiles not passed: sfz3 1 cpu 2.9 % (B's over A's, 2 % or more fails)")
        $at = @((& $fig 'sfz3 1' cpu 1.7 2))
        (Get-GateRemeasuredStatus $first $pass 'sfz3' $varied $at 2).status | Should Be 'fail'
        (Get-GateRemeasuredStatus $first $pass 'sfz3' $varied $at 2.5).status | Should Be 'pass'
    }
    It 'keeps the failure when a lower quartile was not measured, or there are no figures' {
        $nan = @((& $fig 'sfz3 1' total -0.95 -0.05), (& $fig 'sfz3 1' cpu -1.26 ([double]::NaN)))
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $varied $nan 2
        $s.status | Should Be 'fail'
        $s.detail | Should Match "lower quartile n/a; .*; lower quartiles not passed: sfz3 1 cpu n/a \(B's over A's"
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $varied @() 2
        $s.status | Should Be 'fail'
        $s.detail | Should Match "; figures none; .*; lower quartiles not passed: none measured "
        (Get-GateRemeasuredStatus $first $pass 'sfz3' $varied $null 2).status | Should Be 'fail'
    }
    It 'names both reasons when the bases did not vary and a lower quartile failed' {
        $one = [pscustomobject]@{ A = @('0x1'); B = @('0x1') }
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $one @((& $fig 'sfz3 1' cpu 1.7 2.9)) 2
        $s.status | Should Be 'fail'
        $s.detail | Should Match ('; re-measure inconclusive: core bases did not vary \(A: 1 distinct, B: 1 ' +
            'distinct\); lower quartiles not passed: sfz3 1 cpu 2\.9 %')
    }
    $case = { param($name, $a, $b) [pscustomobject]@{ case = $name; A = $a; B = $b } }
    It 'gives the bases per case, and decides on them when every case varied on both sides' {
        $bases = @((& $case 'sfz3 1' @('0x1', '0x2', '0x3') @('0x4', '0x5', '0x6')),
            (& $case 'sfz3 4' @('0x1', '0x2', '0x7') @('0x4', '0x5', '0x8')))
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $bases $figs 2
        $s.status | Should Be 'pass'
        $s.detail | Should Be ("sfz3 1 total 3.9 %; ${how}: pass ($($pass.detail)); $figText; core bases sfz3 1: " +
            'A: 3 ' +
            'distinct (0x1, 0x2, 0x3), B: 3 distinct (0x4, 0x5, 0x6); sfz3 4: A: 3 distinct (0x1, 0x2, 0x7), B: 3 ' +
            'distinct (0x4, 0x5, 0x8)')
    }
    It 'keeps the failure when one case saw fewer than 3 bases on a side, naming that case' {
        $bases = @((& $case 'sfz3 1' @('0x1', '0x2', '0x3') @('0x4', '0x5', '0x6')),
            (& $case 'sfz3 4' @('0x1', '0x2') @('0x4', '0x5', '0x6')))
        $s = Get-GateRemeasuredStatus $first $pass 'sfz3' $bases $figs 2
        $s.status | Should Be 'fail'
        $s.detail |
            Should Match '; re-measure inconclusive: core bases did not vary \(sfz3 4: A: 2 distinct, B: 3 distinct\)$'
    }
}
Describe 'Resolve-GateSpeedCheck' {
    # The decision of regression_gate.ps1's sw-dll-speed and vk-speed, with the re-measure mocked: it records the game
    # it was called with and returns a summary and the runs' bases.
    $row = { param($game, $scale, $total = 'noise', $totalChange = 0.4, $cpu = 'noise', $cpuChange = -0.2)
        [pscustomobject]@{ game = $game; scale = $scale; total_verdict = $total; total_change = $totalChange
            cpu_verdict = $cpu; cpu_change = $cpuChange } }
    # The re-measure's gpu_measure.csv rows: sfz3 at 1x and 4x, each case's runs at the bases given (-A4, -B4: 4x's
    # own, else the same as 1x's), every run's total and cpu 5 ms (the lower quartiles pass).
    $runs = { param([string[]]$a, [string[]]$b, [string[]]$a4 = $a, [string[]]$b4 = $b)
        foreach ($c in @(@(1, 'A', $a), @(1, 'B', $b), @(4, 'A', $a4), @(4, 'B', $b4))) {
            foreach ($base in $c[2]) {
                [pscustomobject]@{ game = 'sfz3'; scale = $c[0]; build = $c[1]; status = 'used'; coreBase = $base
                    total = '5'; cpu = '5' }
            }
        } }
    $cases = 'gh 1', 'gh 4', 'sfz3 1', 'sfz3 4'
    $m = 'total', 'cpu'
    $flip = @((& $row gh 1), (& $row gh 4), (& $row sfz3 1 SLOWER 3.9 SLOWER 3.9), (& $row sfz3 4))
    $first = Get-GateSpeedStatus -Exit 1 -Rows $flip -Cases $cases -Metrics $m -FailPercent 2 -ResultCodes 0, 1
    $resolve = { param($first, $rows, $result)
        $calls = [Collections.Generic.List[string]]::new()
        $mock = { param($game) $calls.Add($game); $result }.GetNewClosure()
        $s = Resolve-GateSpeedCheck $first $rows $cases $m 2 $mock
        $s | Add-Member calls ($calls -join ',') -PassThru }
    $ok = @((& $row sfz3 1 noise 0.1), (& $row sfz3 4))
    $spread = & $runs ('0x1', '0x2', '0x3') ('0x4', '0x5', '0x6')
    $same = & $runs ('0x1', '0x1') ('0x1', '0x1')
    $judge = @{ Metrics = $m; FailPercent = 2; ResultCodes = @(0, 1) }
    It 're-measures the named game only, and a pass with varied bases makes the check pass' {
        $s = & $resolve $first $flip @{ exit = 0; rows = $ok; runs = $spread; run = 'r2' }
        $s.calls | Should Be 'sfz3'
        $s.status | Should Be 'pass'; $s.game | Should Be 'sfz3'; $s.run | Should Be 'r2'
        $s.detail | Should Match '^sfz3 1 total 3\.9 %; sfz3 1 cpu 3\.9 %; re-measured: sfz3 .*: pass \(2 cases, '
    }
    It "judges the re-measure on the game's cases alone" {
        $short = @{ exit = 0; rows = @((& $row sfz3 1)); runs = $spread }
        $s = & $resolve $first $flip $short
        $s.status | Should Be 'error'
        $s.detail | Should Match 'error \(1 rows for 2 cases; no row for sfz3 4\)'
    }
    It 'keeps the failure, with the inconclusive detail, when the bases did not vary' {
        $s = & $resolve $first $flip @{ exit = 0; rows = $ok; runs = $same }
        $s.calls | Should Be 'sfz3'
        $s.status | Should Be 'fail'
        $s.detail | Should Match ('; re-measure inconclusive: core bases did not vary \(sfz3 1: A: 1 distinct, ' +
            'B: 1 distinct; sfz3 4: A: 1 distinct, B: 1 distinct\)')
    }
    It "keeps the failure when the bases varied over the game's runs but not in one case" {
        # A's 1x runs saw 0x1 and 0x2, its 4x runs 0x3 alone: 3 distinct pooled, fewer than 3 in each case.
        $pooled = & $runs ('0x1', '0x2', '0x1') ('0x4', '0x5', '0x6') ('0x3', '0x3', '0x3') ('0x4', '0x5', '0x6')
        @((Get-GateCoreBases $pooled | ForEach-Object A) | Sort-Object -Unique).Count | Should Be 3
        $s = & $resolve $first $flip @{ exit = 0; rows = $ok; runs = $pooled }
        $s.calls | Should Be 'sfz3'
        $s.status | Should Be 'fail'
        $s.detail | Should Match ('; re-measure inconclusive: core bases did not vary \(sfz3 1: A: 2 distinct, ' +
            'B: 3 distinct; sfz3 4: A: 1 distinct, B: 3 distinct\)$')
        $mixed = & $runs ('0x1', '0x2', '0x3') ('0x4', '0x5', '0x6') ('0x1', '0x2', '0x2') ('0x4', '0x5', '0x6')
        $s = & $resolve $first $flip @{ exit = 0; rows = $ok; runs = $mixed }
        $s.status | Should Be 'fail'
        $s.detail | Should Match 'core bases did not vary \(sfz3 4: A: 2 distinct, B: 3 distinct\)$'
    }
    It 'fails a slowdown the re-measure confirms' {
        $slow = @((& $row sfz3 1 SLOWER 2.3), (& $row sfz3 4))
        $s = & $resolve $first $flip @{ exit = 1; rows = $slow; runs = $spread }
        $s.status | Should Be 'fail'
        $s.detail | Should Match ': fail \(sfz3 1 total 2\.3 %\)'
    }
    It 'keeps the first status, without a re-measure, for two failing games or a metric not measured' {
        $two = @((& $row gh 1 SLOWER 2.5), (& $row gh 4), (& $row sfz3 1 SLOWER 3.9), (& $row sfz3 4))
        $f2 = Get-GateSpeedStatus -Exit 1 -Rows $two -Cases $cases -Metrics $m -FailPercent 2 -ResultCodes 0, 1
        $s = & $resolve $f2 $two @{ exit = 0; rows = $ok }
        $s.calls | Should Be ''
        $s.status | Should Be 'fail'; $s.game | Should Be ''
        $s.detail | Should Be 'gh 1 total 2.5 %; sfz3 1 total 3.9 %'
        $nm = @((& $row gh 1 noise 0.1 'n/a' ''), (& $row gh 4), (& $row sfz3 1 SLOWER 3.9), (& $row sfz3 4))
        $f3 = Get-GateSpeedStatus -Exit 1 -Rows $nm -Cases $cases -Metrics $m -FailPercent 2 -ResultCodes 0, 1
        $s = & $resolve $f3 $nm @{ exit = 0; rows = $ok }
        $s.calls | Should Be ''
        $s.status | Should Be 'fail'; $s.detail | Should Be 'gh 1 cpu not measured; sfz3 1 total 3.9 %'
    }
    It 'keeps a pass, an error or a self-check that failed as it is' {
        $clean = @((& $row gh 1), (& $row gh 4), (& $row sfz3 1), (& $row sfz3 4))
        foreach ($exit in 0, 2, 3) {
            $f = Get-GateSpeedStatus -Exit $exit -Rows $clean -Cases $cases @judge
            $s = & $resolve $f $clean @{ exit = 0; rows = $ok }
            $s.calls | Should Be ''
            $s.status | Should Be $f.status
        }
    }
    # The stage 4b gate's vk-speed re-measure (Task 13, regression_gate.md): sfz3's cpu per round on fresh copies of
    # both builds, as its gpu_measure.csv recorded them. A was slow in 5 of its 11 1x runs (5.375-5.398 ms), B in none.
    $task13 = @'
round,scale,cpuA,baseA,cpuB,baseB
1,1,5.385,0x7ffa95a90000,5.169,0x7ffa97110000
2,1,5.38,0x7ffa95a90000,5.18,0x7ffa97110000
3,1,5.258,0x7ffa973b0000,5.192,0x7ffa95b10000
4,1,5.184,0x7ffa96b50000,5.188,0x7ffa86760000
5,1,5.193,0x7ffa96b50000,5.208,0x7ffa86760000
6,1,5.375,0x7ffa95a90000,5.187,0x7ffa95b10000
7,1,5.193,0x7ffa973b0000,5.218,0x7ffa97110000
8,1,5.175,0x7ffa973b0000,5.207,0x7ffa96610000
9,1,5.175,0x7ffa962f0000,5.189,0x7ffa86760000
10,1,5.397,0x7ffa95a90000,5.206,0x7ffa95b10000
11,1,5.398,0x7ffa973b0000,5.173,0x7ffa97110000
1,4,5.777,0x7ffa962f0000,5.765,0x7ffa95b10000
2,4,5.786,0x7ffa973b0000,5.743,0x7ffa97110000
3,4,5.804,0x7ffa973b0000,5.773,0x7ffa95b10000
4,4,5.751,0x7ffa96b50000,5.773,0x7ffa95b10000
5,4,5.728,0x7ffa96b50000,5.783,0x7ffa96610000
6,4,5.792,0x7ffa973b0000,5.76,0x7ffa96610000
7,4,5.791,0x7ffa962f0000,5.729,0x7ffa95b10000
8,4,5.963,0x7ffa95a90000,5.766,0x7ffa97110000
9,4,5.757,0x7ffa96b50000,5.752,0x7ffa95b10000
10,4,5.772,0x7ffa96b50000,5.744,0x7ffa86760000
11,4,5.737,0x7ffa973b0000,5.727,0x7ffa95b10000
'@ | ConvertFrom-Csv
    # The re-measure of $Scales with every B run's cpu times $BScale: its runs and its summary rows, the median of the
    # rounds' B/A ratios as gpu_measure.ps1 -FreshCopies makes them.
    $task13Remeasure = { param([double]$BScale, [string[]]$Scales)
        $rounds = @($task13 | Where-Object { $Scales -contains $_.scale })
        $runs = foreach ($r in $rounds) {
            foreach ($side in 'A', 'B') {
                $cpu = [double]$r."cpu$side" * $(if ($side -eq 'B') { $BScale } else { 1 })
                [pscustomobject]@{ game = 'sfz3'; scale = $r.scale; round = $r.round; build = $side; status = 'used'
                    cpu = "$cpu"; coreBase = $r."base$side" }
            }
        }
        $rows = foreach ($sc in $Scales) {
            $ratios = [double[]]@($rounds | Where-Object scale -eq $sc |
                    ForEach-Object { [double]$_.cpuB * $BScale / [double]$_.cpuA })
            $v = Get-PerfMedianVerdict $ratios
            [pscustomobject]@{ game = 'sfz3'; scale = $sc; cpu_verdict = $v.verdict; cpu_change = $v.change }
        }
        @{ exit = 0; rows = @($rows); runs = @($runs) }
    }
    $cpuRow = { param($scale, $verdict, $change)
        [pscustomobject]@{ game = 'sfz3'; scale = $scale; cpu_verdict = $verdict; cpu_change = $change } }
    It "passes Task 13's re-measure as recorded: the medians and the lower quartiles below 2 %" {
        $c = 'sfz3 1', 'sfz3 4'
        $rows = @((& $cpuRow 1 SLOWER 2.02), (& $cpuRow 4 SLOWER 1.3))
        $f = Get-GateSpeedStatus -Exit 1 -Rows $rows -Cases $c -Metrics cpu -FailPercent 2 -ResultCodes 0, 1
        $result = & $task13Remeasure 1 @('1', '4')
        $s = Resolve-GateSpeedCheck $f $rows $c @('cpu') 2 { param($game) $result }.GetNewClosure()
        $s.status | Should Be 'pass'
        $s.detail | Should Match '; figures sfz3 1 cpu median -1\.26 %, lower quartile -0\.1 %; sfz3 4 cpu median '
    }
    It "fails Task 13's 1x re-measure with every B 3 % slower: the median passes, the lower quartile does not" {
        # The flip on A's side pulls the median of the cpu B/A ratios to +1.71 %, below the 2 % rule; B's lower quartile
        # over A's is +2.9 %
        $c = @('sfz3 1')
        $rows = @((& $cpuRow 1 SLOWER 2.02))
        $f = Get-GateSpeedStatus -Exit 1 -Rows $rows -Cases $c -Metrics cpu -FailPercent 2 -ResultCodes 0, 1
        $result = & $task13Remeasure 1.03 @('1')
        $result.rows[0].cpu_change | Should BeLessThan 2
        $s = Resolve-GateSpeedCheck $f $rows $c @('cpu') 2 { param($game) $result }.GetNewClosure()
        $s.status | Should Be 'fail'
        $s.detail | Should Match ': pass \(1 case, none SLOWER by 2 % or more in cpu\); figures sfz3 1 cpu median 1\.71'
        $s.detail | Should Match "; lower quartiles not passed: sfz3 1 cpu 2\.9 % \(B's over A's, 2 % or more fails\)$"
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
    It 'is 3, never 0, when base and tree are the same source' {
        Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'pass' }) -SameSource $true | Should Be 3
        Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'skipped' }) -SameSource $true | Should Be 3
    }
    It 'is 1 or 2, not 3, when a check of a source against itself failed or ended with an error' {
        Get-GateExitCode @(@{ name = 'a'; status = 'pass' }, @{ name = 'b'; status = 'fail' }) -SameSource $true | Should Be 1
        Get-GateExitCode @(@{ name = 'a'; status = 'not-measured' }) -SameSource $true | Should Be 1
        Get-GateExitCode @(@{ name = 'a'; status = 'error' }) -SameSource $true | Should Be 2
        Get-GateExitCode @() -SameSource $true | Should Be 2
    }
}
