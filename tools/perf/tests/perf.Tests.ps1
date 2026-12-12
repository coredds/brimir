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
