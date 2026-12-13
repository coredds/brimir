# Tests of the timing pieces in common.ps1 (Pester 3.4 syntax): Invoke-Pester tools/perf/tests
. (Join-Path $PSScriptRoot '..\common.ps1')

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
}
