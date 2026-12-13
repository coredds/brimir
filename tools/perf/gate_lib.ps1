# The decisions of regression_gate.ps1, as functions without side effects (dot-sourced after common.ps1; tested in
# tests\perf.Tests.ps1). See tools/perf/README.md.

# Two result directories of gpu_hash_runs.ps1, by their <case>.txt files: the count of case names in either directory
# and on each side, the names whose files differ, the names present on one side only. ok needs at least one case: two
# empty or missing directories compare nothing.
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
        cases = $names.Count; baseCases = $files.base.Count; newCases = $files.new.Count; differing = $differing; missing = $missing
        ok = $names.Count -gt 0 -and -not $differing.Count -and -not $missing.Count
    }
}

# The case of a result row (prove.csv, measure-summary.csv, gpu_measure-summary.csv): 'window mode' or 'game scale',
# from the columns the row has.
function Get-GateCaseName($Row) {
    if ($Row.PSObject.Properties.Name -contains 'window') { return "$($Row.window) $($Row.mode)" }
    return "$($Row.game) $($Row.scale)"
}

# What the rows of a result lack against the cases its check asked for; '' only with exactly one row for every case.
# A result with fewer rows has not looked at every case, so it must not pass.
function Get-GateRowGap($Rows, [string[]]$Cases) {
    $have = @($Rows | Where-Object { $null -ne $_ } | ForEach-Object { Get-GateCaseName $_ })
    $missing = @($Cases | Where-Object { $have -notcontains $_ })
    $extra = @($have | Where-Object { $Cases -notcontains $_ } | Sort-Object -Unique)
    if ($have.Count -and $have.Count -eq @($Cases).Count -and -not $missing.Count -and -not $extra.Count) { return '' }
    return "$($have.Count) rows for $(@($Cases).Count) cases$(if ($missing.Count) { "; no row for $($missing -join ', ')" })$(if ($extra.Count) { "; unexpected $($extra -join ', ')" })"
}

# The status of the sw-output check from prove.ps1's exit code and the rows of prove.csv, for the window x mode pairs
# ($Cases) the run was to compare: pass on exit 0 with a row for every pair and every row 'same'; fail on exit 1 with a
# differing row; anything else is an error (no result, a short result, an exit code and rows that disagree).
function Get-GateProveStatus([int]$Exit, $Rows, [string[]]$Cases) {
    $rows = @($Rows | Where-Object { $null -ne $_ })
    if (-not $rows.Count) { return [pscustomobject]@{ status = 'error'; detail = 'no result' } }
    $gap = Get-GateRowGap $rows $Cases
    if ($gap) { return [pscustomobject]@{ status = 'error'; detail = $gap } }
    $bad = @($rows | Where-Object { $_.result -cne 'same' } | ForEach-Object { "$(Get-GateCaseName $_): $($_.first)" })
    if ($Exit -eq 0 -and -not $bad.Count) { return [pscustomobject]@{ status = 'pass'; detail = "$($rows.Count) window x mode pairs identical" } }
    if ($Exit -eq 1 -and $bad.Count) { return [pscustomobject]@{ status = 'fail'; detail = $bad -join '; ' } }
    return [pscustomobject]@{ status = 'error'; detail = $(if ($bad.Count) { $bad -join '; ' } else { 'no pair differs in the result' }) }
}

# The status of the vk-output check from the exit codes of the two gpu_hash_runs.ps1 runs and their comparison
# (Compare-GateHashDirs). A run that exits 1 had a case that failed or was skipped: fail, whatever the files show.
# Another exit code, or exit 1 without a case file, is a run that failed itself: error. Else pass only when the
# comparison is ok.
function Get-GateHashStatus([int]$BaseExit, [int]$NewExit, $Compare) {
    $status = 'pass'
    $notes = @()
    foreach ($side in 'base', 'new') {
        $exit = if ($side -eq 'base') { $BaseExit } else { $NewExit }
        if ($exit -eq 0) { continue }
        if ($exit -eq 1 -and [int]$Compare."${side}Cases" -gt 0) {
            if ($status -eq 'pass') { $status = 'fail' }
            $notes += "$side run: exit 1 (a case failed or was skipped)"
        } else {
            $status = 'error'
            $notes += "$side run: exit $exit$(if ($exit -eq 1) { ', no case file' })"
        }
    }
    if ($status -eq 'error') { return [pscustomobject]@{ status = 'error'; detail = $notes -join '; ' } }
    if (@($Compare.differing).Count) { $notes += "differing: $($Compare.differing -join ', ')" }
    if (@($Compare.missing).Count) { $notes += "on one side only: $($Compare.missing -join ', ')" }
    if (-not $Compare.cases) { $notes += 'no case to compare' }
    if ($Compare.ok -ne $true) { $status = 'fail' }
    if ($status -eq 'pass') { return [pscustomobject]@{ status = 'pass'; detail = "$($Compare.cases) cases identical" } }
    return [pscustomobject]@{ status = 'fail'; detail = (@("$([int]$Compare.cases) cases") + $notes) -join '; ' }
}

# The status of a timing check from its script's exit code and the rows of its summary CSV, for the cases the run was
# to measure. Exit 3 is a failed self-check: not measured. $ResultCodes are the exit codes after which the summary
# holds the result (measure.ps1: 0, it has no exit code for a slowdown; gpu_measure.ps1: 0 and 1); any other is an
# error, and so is a summary without a row for every case. The slowdown rule is applied to the rows here, whatever
# the script concluded: a slowdown fails, a metric without a verdict is not measured, and exit 1 fails by itself.
function Get-GateSpeedStatus([int]$Exit, $Rows, [string[]]$Cases, [string[]]$Metrics, [double]$FailPercent, [int[]]$ResultCodes) {
    if ($Exit -eq 3) { return [pscustomobject]@{ status = 'not-measured'; detail = 'the self-check failed' } }
    if ($ResultCodes -notcontains $Exit) { return [pscustomobject]@{ status = 'error'; detail = '' } }
    $rows = @($Rows | Where-Object { $null -ne $_ })
    if (-not $rows.Count) { return [pscustomobject]@{ status = 'error'; detail = 'no result' } }
    $gap = Get-GateRowGap $rows $Cases
    if ($gap) { return [pscustomobject]@{ status = 'error'; detail = $gap } }
    $failures = @(Get-GateSpeedFailures $rows $Metrics $FailPercent)
    if ($Exit -ne 0 -or @($failures -notmatch ' not measured$').Count) { return [pscustomobject]@{ status = 'fail'; detail = $failures -join '; ' } }
    if ($failures.Count) { return [pscustomobject]@{ status = 'not-measured'; detail = $failures -join '; ' } }
    return [pscustomobject]@{ status = 'pass'; detail = "$($rows.Count) case$(if ($rows.Count -ne 1) { 's' }), none SLOWER by $FailPercent % or more in $($Metrics -join ' or ')" }
}

# The rows of a timing summary (measure-summary.csv, gpu_measure-summary.csv) that fail the gate, as
# '<case> <metric> <change> %' for a slowdown by the rule of Test-PerfSlowdownFails and '<case> <metric> not measured'
# for a metric without a result: verdict n/a, or no faster/SLOWER/noise verdict or no change at all (a column that is
# missing must not pass).
function Get-GateSpeedFailures($SummaryRows, [string[]]$Metrics, [double]$FailPercent) {
    foreach ($row in $SummaryRows) {
        $case = Get-GateCaseName $row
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

# The verdict line of gate.md, from the same decision as the exit code: PASS only for exit 0, INCOMPLETE with the
# skipped checks named for exit 3, FAIL for everything else.
function Get-GateVerdict($Checks) {
    switch (Get-GateExitCode $Checks) {
        0 { return 'GATE: PASS' }
        3 { return "GATE: INCOMPLETE (skipped: $(@($Checks | Where-Object { $_.status -ceq 'skipped' } | ForEach-Object { $_.name }) -join ', '))" }
        default { return 'GATE: FAIL' }
    }
}
