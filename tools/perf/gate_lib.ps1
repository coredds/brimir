# The decisions of regression_gate.ps1, as functions without side effects (dot-sourced after common.ps1; tested in
# tests\perf.Tests.ps1). See tools/perf/README.md.

# Two result directories of gpu_hash_runs.ps1, by their <case>.txt files: the count of case names in either directory,
# the names whose files differ, the names present on one side only. ok needs at least one case: two empty or missing
# directories compare nothing.
function Compare-GateHashDirs([string]$Base, [string]$New) {
    $files = @{}
    foreach ($side in 'base', 'new') {
        $dir = if ($side -eq 'base') { $Base } else { $New }
        $files[$side] = @{}
        foreach ($f in @(Get-ChildItem -LiteralPath $dir -File -Filter '*.txt' -ErrorAction SilentlyContinue)) {
            $files[$side][$f.BaseName] = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash
        }
    }
    $names = @($files.base.Keys + $files.new.Keys | Sort-Object -Unique)
    $missing = @($names | Where-Object { -not ($files.base.ContainsKey($_) -and $files.new.ContainsKey($_)) })
    $differing = @($names | Where-Object { $missing -notcontains $_ -and $files.base[$_] -ne $files.new[$_] })
    return [pscustomobject]@{
        cases = $names.Count; differing = $differing; missing = $missing
        ok = $names.Count -gt 0 -and -not $differing.Count -and -not $missing.Count
    }
}

# The rows of a timing summary (measure-summary.csv, gpu_measure-summary.csv) that fail the gate, as
# '<case> <metric> <change> %' for a slowdown by the rule of Test-PerfSlowdownFails and '<case> <metric> not measured'
# for a metric without a result: verdict n/a, or no faster/SLOWER/noise verdict or no change at all (a column that is
# missing must not pass). The case is 'window mode' or 'game scale', from the columns the row has.
function Get-GateSpeedFailures($SummaryRows, [string[]]$Metrics, [double]$FailPercent) {
    foreach ($row in $SummaryRows) {
        $case = if ($row.PSObject.Properties.Name -contains 'window') { "$($row.window) $($row.mode)" } else { "$($row.game) $($row.scale)" }
        foreach ($m in $Metrics) {
            $verdict = [string]$row."${m}_verdict"
            $change = [string]$row."${m}_change"
            if ($verdict -cnotin 'faster', 'SLOWER', 'noise' -or -not $change) { "$case $m not measured" }
            elseif (Test-PerfSlowdownFails $verdict $change $FailPercent) { "$case $m $change %" }
        }
    }
}

# The gate's exit code from its checks (@{ name; status }): 2 an error, 1 a failure or a check that was not measured,
# 3 a skipped check, 0 only when every check passed. No check at all, or a status that is none of the five, is an
# error: it must never read as a pass.
function Get-GateExitCode($Checks) {
    $status = @($Checks | ForEach-Object { [string]$_.status })
    if (-not $status.Count -or @($status | Where-Object { $_ -cnotin 'pass', 'fail', 'error', 'not-measured', 'skipped' }).Count) { return 2 }
    if ($status -ccontains 'error') { return 2 }
    if ($status -ccontains 'fail' -or $status -ccontains 'not-measured') { return 1 }
    if ($status -ccontains 'skipped') { return 3 }
    return 0
}
