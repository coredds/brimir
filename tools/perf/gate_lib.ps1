# The decisions of regression_gate.ps1, as functions without side effects (dot-sourced after common.ps1; tested in
# tests\perf.Tests.ps1). See tools/perf/README.md.

# The gate's checks, in the order it runs them (the names -Skip takes).
function Get-GateCheckNames {
    return @('sw-output', 'vk-output', 'sw-speed', 'sw-dll-speed', 'vk-speed')
}

# The windows of a list that load a game (common.ps1 $PerfWindows), in their order: brimir_vkhost times games from
# their recon states, so sw-dll-speed leaves the BIOS window out.
function Get-GateGameWindows([string[]]$Windows) {
    return @($Windows | Where-Object { $PerfWindows.Contains($_) -and $PerfWindows[$_].game })
}

# A script's exit code as the gate reads it: the integer, or $null when there is none ($null, '', anything that is not
# an integer). A missing exit code must never read as 0, so no status function takes it as [int].
function Get-GateExit($Exit) {
    if ($Exit -is [int] -or $Exit -is [long]) { return [int]$Exit }
    return $null
}

# Two result directories of gpu_hash_runs.ps1, by their <case>.txt files: the count of case names in either directory
# and on each side, the names on each side, the names whose files differ, the names present on one side only. ok needs
# at least one case: two empty or missing directories compare nothing.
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
        cases = $names.Count; baseCases = $files.base.Count; newCases = $files.new.Count
        baseNames = @($files.base.Keys | Sort-Object); newNames = @($files.new.Keys | Sort-Object)
        differing = $differing; missing = $missing
        ok = $names.Count -gt 0 -and -not $differing.Count -and -not $missing.Count
    }
}

# The cases a gpu_hash_runs.ps1 run set out to run: the names in its <Out>-logs\cases.txt, one per line. None when the
# run left no such file.
function Read-GateCaseList([string]$Path) {
    return @(if (Test-Path -LiteralPath $Path) { Get-Content -LiteralPath $Path | ForEach-Object { $_.Trim() } | Where-Object { $_ } })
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
# differing row; anything else is an error (no exit code, no result, a short result, an exit code and rows that
# disagree).
function Get-GateProveStatus($Exit, $Rows, [string[]]$Cases) {
    $Exit = Get-GateExit $Exit
    if ($null -eq $Exit) { return [pscustomobject]@{ status = 'error'; detail = 'no exit code' } }
    $rows = @($Rows | Where-Object { $null -ne $_ })
    if (-not $rows.Count) { return [pscustomobject]@{ status = 'error'; detail = 'no result' } }
    $gap = Get-GateRowGap $rows $Cases
    if ($gap) { return [pscustomobject]@{ status = 'error'; detail = $gap } }
    $bad = @($rows | Where-Object { $_.result -cne 'same' } | ForEach-Object { "$(Get-GateCaseName $_): $($_.first)" })
    if ($Exit -eq 0 -and -not $bad.Count) { return [pscustomobject]@{ status = 'pass'; detail = "$($rows.Count) window x mode pairs identical" } }
    if ($Exit -eq 1 -and $bad.Count) { return [pscustomobject]@{ status = 'fail'; detail = $bad -join '; ' } }
    return [pscustomobject]@{ status = 'error'; detail = $(if ($bad.Count) { $bad -join '; ' } else { 'no pair differs in the result' }) }
}

# The status of the vk-output check from the exit codes of the two gpu_hash_runs.ps1 runs, the cases each set out to
# run (its cases.txt, Read-GateCaseList) and the comparison of their case files (Compare-GateHashDirs). The case files
# of each side must be exactly its list, and the two lists the same: otherwise two runs that are short alike would
# compare as identical. So a run without an exit code or with another than 0 and 1, a run without a list, a case of
# the list without a file (a skipped game, a run that stopped), a file that is not in the list and two different lists
# are errors. A run that exits 1 with a file for every case had a case that failed: fail, whatever the files show.
# Else pass only when the comparison is ok.
function Get-GateHashStatus($BaseExit, $NewExit, $Compare, [string[]]$BaseList, [string[]]$NewList) {
    $lists = @{ base = @($BaseList | Where-Object { $_ }); new = @($NewList | Where-Object { $_ }) }
    $errors = @()
    $notes = @()
    foreach ($side in 'base', 'new') {
        $exit = Get-GateExit $(if ($side -eq 'base') { $BaseExit } else { $NewExit })
        if ($null -eq $exit) { $errors += "$side run: no exit code"; continue }
        if ($exit -notin 0, 1) { $errors += "$side run: exit $exit"; continue }
        $have = @($Compare."${side}Names" | Where-Object { $_ })
        $gap = @()
        if (-not $lists[$side].Count) { $gap += 'no case list (cases.txt)' }
        else {
            $missing = @($lists[$side] | Where-Object { $have -notcontains $_ })
            $extra = @($have | Where-Object { $lists[$side] -notcontains $_ })
            if ($missing.Count) { $gap += "no case file for $($missing -join ', ')" }
            if ($extra.Count) { $gap += "unexpected case file $($extra -join ', ')" }
        }
        if ($gap.Count) { $errors += "$side run: $(if ($exit) { "exit $exit, " })$($gap -join '; ')" }
        elseif ($exit) { $notes += "$side run: exit $exit (a case failed)" }
    }
    if ($lists.base.Count -and $lists.new.Count) {
        $oneList = @($lists.base + $lists.new | Sort-Object -Unique | Where-Object { $lists.base -notcontains $_ -or $lists.new -notcontains $_ })
        if ($oneList.Count) { $errors += "the two runs have different case lists: $($oneList -join ', ')" }
    }
    if ($errors.Count) { return [pscustomobject]@{ status = 'error'; detail = $errors -join '; ' } }
    $status = if ($notes.Count) { 'fail' } else { 'pass' }
    if (@($Compare.differing).Count) { $notes += "differing: $($Compare.differing -join ', ')" }
    if (@($Compare.missing).Count) { $notes += "on one side only: $($Compare.missing -join ', ')" }
    if ($Compare.ok -ne $true) { $status = 'fail' }
    if ($status -eq 'pass') { return [pscustomobject]@{ status = 'pass'; detail = "$($Compare.cases) cases identical" } }
    return [pscustomobject]@{ status = 'fail'; detail = (@("$([int]$Compare.cases) cases") + $notes) -join '; ' }
}

# The status of a timing check from its script's exit code and the rows of its summary CSV, for the cases the run was
# to measure. Exit 3 is a failed self-check: not measured. $ResultCodes are the exit codes after which the summary
# holds the result (measure.ps1: 0, it has no exit code for a slowdown; gpu_measure.ps1: 0 and 1); any other is an
# error, and so are no exit code at all and a summary without a row for every case. The slowdown rule is applied to
# the rows here, whatever the script concluded: a slowdown fails, a metric without a verdict is not measured, and exit
# 1 fails by itself.
function Get-GateSpeedStatus($Exit, $Rows, [string[]]$Cases, [string[]]$Metrics, [double]$FailPercent, [int[]]$ResultCodes) {
    $Exit = Get-GateExit $Exit
    if ($null -eq $Exit) { return [pscustomobject]@{ status = 'error'; detail = 'no exit code' } }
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

# The game a failed timing check re-measures (regression_gate.ps1): the one game of Get-GateSpeedFailures' failures
# when there is at least one slowdown, no metric was not measured and every failure names that game; else ''. sfz3's
# time through the DLL flips by about +-3.7 % per session with identical builds (R-4a-3), which reads as a slowdown of
# one game; a real slowdown in more than one game, or a run that did not measure everything, is never re-measured.
function Get-GateRemeasureGame($Rows, [string[]]$Metrics, [double]$FailPercent) {
    $failures = @(Get-GateSpeedFailures @($Rows | Where-Object { $null -ne $_ }) $Metrics $FailPercent)
    if (-not $failures.Count -or @($failures -match ' not measured$').Count) { return '' }
    $games = @($failures | ForEach-Object { ($_ -split ' ')[0] } | Sort-Object -Unique)
    if ($games.Count -ne 1) { return '' }
    return $games[0]
}

# The distinct core bases of each side's used runs in a gpu_measure.csv (its rows: game, scale, build, status,
# coreBase), per game x scale case: one entry per case of $Cases ('<game> <scale>', Get-GateCaseName; without $Cases
# the cases of the rows, sorted), each @{ case; A = @(...); B = @(...) } with the bases sorted. A run without a base
# adds none, and a case without runs has none.
function Get-GateCoreBases($RunRows, [string[]]$Cases) {
    $used = @($RunRows | Where-Object { $null -ne $_ -and $_.status -eq 'used' })
    if (-not $Cases) { $Cases = @($used | ForEach-Object { Get-GateCaseName $_ } | Sort-Object -Unique) }
    foreach ($case in $Cases) {
        $entry = [ordered]@{ case = $case }
        foreach ($side in 'A', 'B') {
            $entry[$side] = @($used | Where-Object { $_.build -eq $side -and $_.coreBase -and
                    (Get-GateCaseName $_) -eq $case } | ForEach-Object { [string]$_.coreBase } | Sort-Object -Unique)
        }
        [pscustomobject]$entry
    }
}

# A number of a result row or a run (a CSV string or a number), NaN for anything else, '' and $null included: a
# missing value must never read as 0.
function ConvertTo-GateNumber($Value) {
    $d = 0.0
    $culture = [Globalization.CultureInfo]::InvariantCulture
    if ([double]::TryParse([string]$Value, [Globalization.NumberStyles]::Float, $culture, [ref]$d)) { return $d }
    return [double]::NaN
}

# The re-measure's two figures per case of $Cases ('<game> <scale>') and metric of $Metrics: median, the change of the
# case's summary row ($Rows, gpu_measure-summary.csv: <metric>_change, the median of the rounds' B/A ratios), and
# quartile, the change of B's lower quartile over A's (Get-PerfLowerQuartileChange) over the case's used runs
# ($RunRows, gpu_measure.csv: a column per metric), with the quartiles themselves (a, b). NaN for a figure that is
# missing. One @{ case; metric; median; quartile; a; b } per case and metric.
function Get-GateRemeasureFigures($Rows, $RunRows, [string[]]$Cases, [string[]]$Metrics) {
    $rows = @($Rows | Where-Object { $null -ne $_ })
    $used = @($RunRows | Where-Object { $null -ne $_ -and $_.status -eq 'used' })
    foreach ($case in $Cases) {
        $row = $rows | Where-Object { (Get-GateCaseName $_) -eq $case } | Select-Object -First 1
        $runs = @($used | Where-Object { (Get-GateCaseName $_) -eq $case })
        foreach ($m in $Metrics) {
            $median = if ($row) { ConvertTo-GateNumber $row."${m}_change" } else { [double]::NaN }
            $side = { param($s)
                [double[]]@($runs | Where-Object build -eq $s | ForEach-Object { ConvertTo-GateNumber $_.$m }) }
            $q = Get-PerfLowerQuartileChange (& $side 'A') (& $side 'B')
            [pscustomobject]@{ case = $case; metric = $m; median = $median; quartile = $q.change; a = $q.a; b = $q.b }
        }
    }
}

# A timing check's status after its re-measure ($Second, of $Game alone on fresh copies of both builds, by the median;
# $Bases, Get-GateCoreBases of its runs: one entry per case, or one without a case for the runs as a whole; $Figures,
# Get-GateRemeasureFigures of it). The re-measure decides only when the core's load address varied per run on both
# sides in every case, at least 3 distinct bases each over that case's runs: with one base shared by A and B, an effect
# of where the two layouts sit against that base can favour B, and a real slowdown would pass. Otherwise the first
# status stands and the detail says the re-measure was inconclusive, naming the cases short of bases. A pass by the
# median overturns the first status only when the lower quartiles pass too: in every case and metric B's lower
# quartile over A's below $FailPercent. The sfz3 flip can strike one side's runs only (the stage 4b gate's re-measure:
# A slow in 5 of 11 runs, B in none), which pulls the median of the B/A ratios down and lets a real slowdown of up to
# about +3.3 % pass; each side's lower quartile stays with its fast runs. Otherwise the first status stands, naming
# the case and metric whose lower quartiles failed or were not measured. The detail always holds both results, both
# figures of every case and metric, and the bases seen.
function Get-GateRemeasuredStatus($First, $Second, [string]$Game, $Bases, $Figures, [double]$FailPercent) {
    $again = "$($Second.status)$(if ($Second.detail) { " ($($Second.detail))" })"
    $how = "re-measured: $Game on fresh copies of both builds, 11 rounds, by the median and the lower quartiles"
    $num = { param([double]$v) if ([double]::IsNaN($v)) { 'n/a' } else { "$v %" } } # culture-invariant
    $figs = @($Figures | Where-Object { $null -ne $_ })
    $figText = if (-not $figs.Count) { 'none' } else {
        ($figs | ForEach-Object {
                "$($_.case) $($_.metric) median $(& $num $_.median), lower quartile $(& $num $_.quartile)" }) -join '; '
    }
    $low = @($figs | Where-Object { [double]::IsNaN($_.quartile) -or $_.quartile -ge $FailPercent } |
            ForEach-Object { "$($_.case) $($_.metric) $(& $num $_.quartile)" })
    if (-not $figs.Count) { $low = @('none measured') }
    $entries = @($Bases | Where-Object { $null -ne $_ })
    if (-not $entries.Count) { $entries = @([pscustomobject]@{ A = @(); B = @() }) }
    $seen = @()
    $short = @()
    foreach ($e in $entries) {
        $label = if ($e.case) { "$($e.case): " } else { '' }
        $n = @{}
        $parts = foreach ($side in 'A', 'B') {
            $list = @($e.$side | Where-Object { $_ })
            $n[$side] = $list.Count
            "${side}: $($list.Count) distinct$(if ($list.Count) { " ($($list -join ', '))" })"
        }
        $seen += "$label$($parts -join ', ')"
        if ($n.A -lt 3 -or $n.B -lt 3) { $short += "${label}A: $($n.A) distinct, B: $($n.B) distinct" }
    }
    $detail = "$($First.detail); ${how}: $again; figures $figText; core bases $($seen -join '; ')"
    $why = @()
    if ($short.Count) { $why += "re-measure inconclusive: core bases did not vary ($($short -join '; '))" }
    if ($Second.status -ceq 'pass' -and $low.Count) {
        $why += "lower quartiles not passed: $($low -join ', ') (B's over A's, $FailPercent % or more fails)"
    }
    if (-not $why.Count) { return [pscustomobject]@{ status = $Second.status; detail = $detail } }
    return [pscustomobject]@{ status = $First.status; detail = "$detail; $($why -join '; ')" }
}

# A failed sw-dll-speed or vk-speed check with its re-measure (regression_gate.ps1): $First is the status of the
# check's run (Get-GateSpeedStatus) and $Rows the rows of its summary, for $Cases. When Get-GateRemeasureGame names a
# game, $Remeasure is called once with it and returns that game's re-measure (@{ exit; rows: the summary rows; runs:
# the gpu_measure.csv rows; run: anything the caller needs back }), judged on that game's cases and decided by
# Get-GateRemeasuredStatus (the median and the lower quartiles). Returns status, detail, the game re-measured ('' for
# none) and the re-measure's run.
function Resolve-GateSpeedCheck($First, $Rows, [string[]]$Cases, [string[]]$Metrics, [double]$FailPercent,
    [scriptblock]$Remeasure) {
    $game = if ($First.status -ceq 'fail') { Get-GateRemeasureGame $Rows $Metrics $FailPercent } else { '' }
    if (-not $game) {
        return [pscustomobject]@{ status = $First.status; detail = $First.detail; game = ''; run = $null }
    }
    $m = & $Remeasure $game
    $gameCases = @($Cases | Where-Object { ($_ -split ' ')[0] -eq $game })
    $judge = @{ Metrics = $Metrics; FailPercent = $FailPercent; ResultCodes = @(0, 1) }
    $second = Get-GateSpeedStatus -Exit $m.exit -Rows $m.rows -Cases $gameCases @judge
    $figures = @(Get-GateRemeasureFigures $m.rows $m.runs $gameCases $Metrics)
    $s = Get-GateRemeasuredStatus $First $second $game @(Get-GateCoreBases $m.runs $gameCases) $figures $FailPercent
    return [pscustomobject]@{ status = $s.status; detail = $s.detail; game = $game; run = $m.run }
}

# Whether the gate's two builds are of one source, so that its checks compare nothing: the base and the tree are the
# same commit, and the tree's `git status --porcelain` at build has no line other than untracked files (??). A tree
# with a change to a tracked file is a real comparison with its HEAD, and so is another commit, whatever its binaries.
# Two builds without a recorded commit cannot be told apart, and count as the same.
function Test-GateSameSource([string]$BaseCommit, [string]$TreeCommit, [string]$TreeStatus) {
    if ($BaseCommit -ne $TreeCommit) { return $false }
    return -not @($TreeStatus -split "`r?`n" | Where-Object { $_.Trim() -and $_ -notmatch '^\?\? ' }).Count
}

# The gate's exit code from its checks (@{ name; status }): 2 an error, 1 a failure or a check that was not measured,
# 3 a skipped check or two builds of one source ($SameSource, Test-GateSameSource), 0 only when every check passed
# and there was something to compare. No check at all, or a status that is none of the five, is an error: it must
# never read as a pass.
function Get-GateExitCode($Checks, [bool]$SameSource) {
    $status = @($Checks | ForEach-Object { [string]$_.status })
    if (-not $status.Count -or @($status | Where-Object { $_ -cnotin 'pass', 'fail', 'error', 'not-measured', 'skipped' }).Count) { return 2 }
    if ($status -ccontains 'error') { return 2 }
    if ($status -ccontains 'fail' -or $status -ccontains 'not-measured') { return 1 }
    if ($status -ccontains 'skipped' -or $SameSource) { return 3 }
    return 0
}

# The verdict line of gate.md, from the same decision as the exit code: PASS only for exit 0, INCOMPLETE with the
# reasons (nothing to compare, the skipped checks) for exit 3, FAIL for everything else. A PASS with parameters that
# are not at their defaults ($Changed, as '-Name value') names them: it is not the full gate's.
function Get-GateVerdict($Checks, [string[]]$Changed, [bool]$SameSource) {
    switch (Get-GateExitCode $Checks $SameSource) {
        0 { return "GATE: PASS$(if (@($Changed | Where-Object { $_ }).Count) { " (reduced: $(@($Changed | Where-Object { $_ }) -join ' '))" })" }
        3 {
            $skipped = @($Checks | Where-Object { $_.status -ceq 'skipped' } | ForEach-Object { $_.name })
            $why = @($(if ($SameSource) { 'nothing to compare: base and tree are the same commit' }), $(if ($skipped.Count) { "skipped: $($skipped -join ', ')" }) | Where-Object { $_ })
            return "GATE: INCOMPLETE ($($why -join '; '))"
        }
        default { return 'GATE: FAIL' }
    }
}
