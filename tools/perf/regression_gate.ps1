<#
.SYNOPSIS
  The regression gate of a renderer branch: builds a base commit and the working tree (baseline.ps1, Release+LTO) and
  runs five checks of the tree against the base, one after the other:
    sw-output     prove.ps1 -States: the software renderer's frames, audio and states are identical;
    vk-output     gpu_hash_runs.ps1 -Games on each build: the Vulkan renderer's cases are identical, and each run has a
                  file for every case of its list (cases.txt);
    sw-speed      measure.ps1 -SelfCheck: no window x mode is SLOWER by -FailPercent or more in p50 (brimir_bench);
    sw-dll-speed  gpu_measure.ps1 -Api software -SelfCheck on the games of -SwWindows: the software renderer
                  through brimir_libretro.dll and brimir_vkhost (what a frontend runs), no game SLOWER by -FailPercent
                  or more in total or cpu;
    vk-speed      gpu_measure.ps1 -SelfCheck: no game x scale is SLOWER by -FailPercent or more in total or cpu.
  When sw-dll-speed or vk-speed fails by the slowdown rule with every case measured and every failing row of one game,
  that game alone is re-measured once: gpu_measure.ps1 -Games <game> -Rounds 11 -FreshCopies (the same -Api, -Scales
  and -FailPercent; no self-check; every run on a new copy of its build at a base varied by spacers, a case SLOWER
  when its median B/A is above 1) into <Out>\<check>-remeasure, logs\<check>-remeasure.log. Its result decides only
  when in every game x scale case each side's runs saw 3 or more distinct core bases (gpu_measure.csv's coreBase);
  otherwise the failure stands, marked 're-measure inconclusive: core bases did not vary (<case>: A: n distinct, B: m
  distinct)' for each case short of bases. Its pass by the median counts only when the lower quartiles pass too: in
  every case and metric B's 25th percentile of its runs over A's below -FailPercent; otherwise the failure stands,
  marked 'lower quartiles not passed: <case> <metric> <change> %'. The check's line gives both results, the median
  and the lower-quartile figure of every case and metric, and the bases per case. sfz3's time through the DLL flips
  by about +-3.7 % per session with identical builds (the stage 4a gate, R-4a-3), and may strike one side's runs only
  (the stage 4b gate's re-measure), which the median alone does not survive; a real slowdown clearly above
  -FailPercent still fails, one at the limit about half the time (tools/perf/README.md). Any other result of a check
  stands as it is.
  Each script runs in a child PowerShell, so the exit code read is its own; a check's status is decided in gate_lib.ps1
  from that exit code and the rows of the script's result, and a result without a row for every case the check asked
  for is an error. Writes <Out>\gate.md: the two builds, the parameters that are not at their defaults, one line per
  check and the verdict. The scripts' output is in <Out>\logs\<name>.log and their results in <Out>\sw-output,
  hash-base, hash-new, sw-speed, sw-dll-speed and vk-speed. An earlier gate.md in -Out is deleted at once, the gate's other earlier
  results there once the parameters are checked.
  Exit 0 every check passed (GATE: PASS; with parameters that are not at their defaults the verdict names them:
  GATE: PASS (reduced: -Rounds 2)); 1 a check failed, or a timing check could not be measured (GATE: FAIL); 2 a build,
  a check or the gate itself ended with an error (GATE: FAIL, or no gate.md); 3 nothing failed but the run is not a
  gate (GATE: INCOMPLETE, with the reason): a check was skipped with -Skip, or there was nothing to compare, because
  -Base is the tree's own commit and the tree has no change to a tracked file. Such a run never passes.
  -Skip, -SwWindows, -VkGames and -VkScales take one comma-separated string each: quote a list typed in a session
  (-SwWindows 'gh,vf2').
.EXAMPLE
  tools\perf\regression_gate.ps1 -Base master
.EXAMPLE
  tools\perf\regression_gate.ps1 -Base master -Skip 'sw-speed,sw-dll-speed,vk-speed'
  # the output checks alone, on a machine that is in use: exit 3 at best
#>
param(
    [string]$Base = '',                # the commit the working tree is compared with (needed)
    [string]$Out = '',                 # default: %TEMP%\opencode\gate\<timestamp>
    [string]$Skip = '',                # checks to leave out: sw-output, vk-output, sw-speed, sw-dll-speed, vk-speed
    [int]$Rounds = 6,
    [string]$SwWindows = 'gh,vf2,sfz3',
    [string]$VkGames = 'rally,vf2,pdz,burning,gh,sfz3',
    [string]$VkScales = '1,4',
    [double]$FailPercent = 2           # a timing case SLOWER by this much or more fails
)
$ErrorActionPreference = 'Stop'
try {
    . (Join-Path $PSScriptRoot 'common.ps1')
    . (Join-Path $PSScriptRoot 'gate_lib.ps1')
    $checkNames = Get-GateCheckNames
    $roms = 'F:\OneDrive\Roms\saturn'
    # The defaults of the param block above, to name the parameters of a run that is not the full gate.
    $defaults = @{}
    foreach ($p in $MyInvocation.MyCommand.ScriptBlock.Ast.ParamBlock.Parameters) {
        $defaults[$p.Name.VariablePath.UserPath] = $p.DefaultValue.SafeGetValue()
    }

    if (-not $Out) { $Out = Join-Path $PerfScratch ("gate\" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
    $Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
    # The gate.md of an earlier run into the same directory must not read as this run's verdict, however this run
    # ends. The other results there are deleted only after the parameters are checked: a typo on a rerun must not
    # cost an earlier run's results.
    $gateMd = Join-Path $Out 'gate.md'
    if (Test-Path -LiteralPath $gateMd) { Remove-Item -LiteralPath $gateMd -Force }

    # Every parameter before the first build: a wrong name must fail the gate now, not a check an hour in.
    $quote = "a list is one quoted string: 'a,b'"
    function Split-GateList([string]$List) {
        return @($List.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ } | Select-Object -Unique)
    }
    if ($args.Count) { throw "Unknown arguments: $($args -join ' ')" }
    if (-not $Base) { throw '-Base <commit> is needed: the commit the working tree is compared with' }
    $skipList = @(Split-GateList $Skip)
    foreach ($s in $skipList) {
        if ($checkNames -notcontains $s) { throw "Unknown check '$s' in -Skip (known: $($checkNames -join ', '); $quote)" }
    }
    $windows = @(Split-GateList $SwWindows)
    if (-not $windows.Count) { throw '-SwWindows names no window' }
    foreach ($w in $windows) {
        if (-not $PerfWindows.Contains($w)) { throw "Unknown window '$w' in -SwWindows (known: $($PerfWindows.Keys -join ', '); $quote)" }
    }
    $dllGames = @(Get-GateGameWindows $windows)
    if (-not $dllGames.Count -and $skipList -notcontains 'sw-dll-speed') { throw 'sw-dll-speed needs a window with a game in -SwWindows (bios has none)' }
    if ($Rounds -lt 2) { throw '-Rounds must be at least 2' }
    $knownGames = @($PerfWindows.Keys | Where-Object { $PerfWindows[$_].game })
    $games = @(Split-GateList $VkGames)
    if (-not $games.Count) { throw '-VkGames names no game' }
    foreach ($g in $games) {
        if ($knownGames -notcontains $g) { throw "Unknown game '$g' in -VkGames (known: $($knownGames -join ', '); $quote)" }
    }
    $scales = @(Split-GateList $VkScales)
    if (-not $scales.Count) { throw '-VkScales names no scale' }
    foreach ($s in $scales) {
        if ($s -notmatch '^[1-4]$') { throw "Invalid scale '$s' in -VkScales (1-4; $quote)" }
    }
    $given = [ordered]@{
        Rounds = $Rounds; SwWindows = $windows -join ','; VkGames = $games -join ','; VkScales = $scales -join ','; FailPercent = $FailPercent
    }
    $changed = @($given.Keys | Where-Object { "$($given[$_])" -ne "$($defaults[$_])" } | ForEach-Object { "-$_ $($given[$_])" })
    # The cases each result must have a row for: prove.ps1 without -Windows runs every window, and both it and
    # measure.ps1 run every mode.
    $proveCases = @(foreach ($w in $PerfWindows.Keys) { foreach ($m in $PerfModes.Keys) { "$w $m" } })
    $swCases = @(foreach ($w in $windows) { foreach ($m in $PerfModes.Keys) { "$w $m" } })
    $dllCases = @(foreach ($g in $dllGames) { "$g 1" })
    $vkCases = @(foreach ($g in $games) { foreach ($s in $scales) { "$g $s" } })

    # Results of an earlier run into the same directory would read as this run's after an early exit.
    New-Item -ItemType Directory -Force $Out | Out-Null
    'logs', 'sw-output', 'hash-base', 'hash-base-logs', 'hash-new', 'hash-new-logs', 'sw-speed', 'sw-dll-speed',
    'sw-dll-speed-remeasure', 'vk-speed', 'vk-speed-remeasure' |
        ForEach-Object { Join-Path $Out $_ } | Where-Object { Test-Path -LiteralPath $_ } | ForEach-Object { Remove-Item -LiteralPath $_ -Recurse -Force }
    New-Item -ItemType Directory -Force (Join-Path $Out 'logs') | Out-Null

    $pwsh = (Get-Process -Id $PID).Path
    $sw = [Diagnostics.Stopwatch]::StartNew()

    # One of the scripts beside this one, in a child PowerShell: its exit code is then its own (a script that fails at
    # parameter binding when called in this session leaves $LASTEXITCODE as it was). Its output is shown and kept in
    # <Out>\logs\<Name>.log.
    function Invoke-GateScript([string]$Name, [string]$Script, [string[]]$Arguments) {
        Write-Host "--- ${Name}: $Script $($Arguments -join ' ')" -ForegroundColor Cyan
        $lines = @(& $pwsh -NoProfile -File (Join-Path $PSScriptRoot $Script) @Arguments 2>&1 |
                ForEach-Object { "$_" -replace '\x1b\[[0-9;]*m' } | Tee-Object -FilePath (Join-Path $Out "logs\$Name.log") |
                ForEach-Object { Write-Host $_; $_ })
        return [pscustomobject]@{ name = $Name; script = $Script; exit = $LASTEXITCODE; lines = $lines }
    }

    # What a script that did not pass said about it, for the check's line in gate.md.
    function Get-GateReason($Run) {
        $why = @($Run.lines | Where-Object { $_ -match '^(SELF-CHECK FAILED|NOT MEASURED|FAILED|SKIPPED games|No result for|Some runs failed|\S+\.ps1 error)' })
        return "$($Run.script) exit $($Run.exit)$(if ($why.Count) { ': ' + ($why -join '; ') }) (logs\$($Run.name).log)"
    }

    # The rows of a result CSV; none when the script left no file.
    function Read-GateRows([string]$Csv) {
        return @(if (Test-Path -LiteralPath $Csv) { Import-Csv -LiteralPath $Csv })
    }

    # A check's status and the details of its line: what gate_lib.ps1 decided from the exit codes and the rows, then,
    # for a check that did not pass, what the scripts in $Runs said.
    function Get-GateLine($Status, $Runs) {
        $said = @(if ($Status.status -ne 'pass') { $Runs | Where-Object { $_ } | ForEach-Object { Get-GateReason $_ } })
        return $Status.status, ((@($Status.detail) + $said | Where-Object { $_ }) -join '; ')
    }

    # sw-dll-speed and vk-speed: gpu_measure.ps1 -SelfCheck on $GameList x $ScaleList ($ApiArgs: its -Api), judged on
    # $Cases. A failure whose slowdowns are all of one game, with every case measured, is re-measured once: that game
    # alone on fresh copies of both builds, 11 rounds, by the median and the lower quartiles (Resolve-GateSpeedCheck).
    # The re-measure decides only when the core's base varied per run on both sides in every case (3 or more distinct
    # each), and passes only when the lower quartiles pass too; else the failure stands and the re-measure is evidence
    # (Get-GateRemeasuredStatus). sfz3's time through the DLL flips by about
    # +-3.7 % per session with identical builds (R-4a-3). Every other result stands as it is.
    function Invoke-GateGpuSpeed([string]$Name, [string[]]$ApiArgs, [string[]]$GameList, [string[]]$ScaleList,
        [string[]]$Cases) {
        $metrics = 'total', 'cpu'
        $judge = @{ Metrics = $metrics; FailPercent = $FailPercent; ResultCodes = @(0, 1) }
        $dir = Join-Path $Out $Name
        $r = Invoke-GateScript $Name 'gpu_measure.ps1' (@('-A', $bins.base, '-B', $bins.new) + $ApiArgs + @(
                '-Games', ($GameList -join ','), '-Scales', ($ScaleList -join ','), '-Rounds', "$Rounds",
                '-FailPercent', "$FailPercent", '-SelfCheck', '-Out', $dir))
        $rows = Read-GateRows (Join-Path $dir 'gpu_measure-summary.csv')
        $first = Get-GateSpeedStatus -Exit $r.exit -Rows $rows -Cases $Cases @judge
        $remeasure = {
            param($game)
            Write-Host "${Name}: every slowdown is of $game; re-measuring it once on fresh copies of both builds" `
                -ForegroundColor Yellow
            $again = Join-Path $Out "$Name-remeasure"
            $r2 = Invoke-GateScript "$Name-remeasure" 'gpu_measure.ps1' (@('-A', $bins.base, '-B', $bins.new) +
                $ApiArgs + @('-Games', $game, '-Scales', ($ScaleList -join ','), '-Rounds', '11', '-FailPercent',
                    "$FailPercent", '-FreshCopies', '-Out', $again))
            @{ exit = $r2.exit; rows = Read-GateRows (Join-Path $again 'gpu_measure-summary.csv')
                runs = Read-GateRows (Join-Path $again 'gpu_measure.csv'); run = $r2 }
        }
        $s = Resolve-GateSpeedCheck $first $rows $Cases $metrics $FailPercent $remeasure
        return Get-GateLine $s @($r, $s.run)
    }

    # 1. The two builds; without both no check can run.
    $bins = @{}
    $builds = [ordered]@{}
    $buildError = ''
    $sideName = @{ base = 'base'; new = 'tree' }
    foreach ($side in 'base', 'new') {
        $r = Invoke-GateScript "build-$side" 'baseline.ps1' $(if ($side -eq 'base') { @('-Commit', $Base) } else { @('-Tree', $PerfRepo) })
        # The bin directory is baseline.ps1's last output line; taken as the last line that names a build, since a
        # line of the script's error stream may arrive after it.
        $bin = @($r.lines | ForEach-Object { $_.Trim() } | Where-Object { $_ -and [IO.File]::Exists([IO.Path]::Combine($_, 'provenance.json')) }) | Select-Object -Last 1
        if ($r.exit -ne 0 -or -not $bin) {
            $buildError = "the $($sideName[$side]) build failed: $(Get-GateReason $r)"
            break
        }
        $bins[$side] = $bin
        $builds[$side] = [pscustomobject]@{ bench = Get-PerfProvenance $bin; vkhost = Get-PerfHostProvenance (Join-Path $bin 'brimir_vkhost.exe') }
    }
    $same = @()
    $sameCommit = $false
    $sameSource = $false
    if (-not $buildError) {
        # A clean tree at the base commit: both builds are of one source, and the checks can only compare it with
        # itself. They still run (a difference between two builds of one source is a finding), but the gate cannot
        # pass.
        $sameCommit = $builds.base.bench.commit -eq $builds.new.bench.commit
        $sameSource = Test-GateSameSource $builds.base.bench.commit $builds.new.bench.commit $builds.new.bench.status
        if ($sameSource) {
            Write-Host "Nothing to compare: -Base $Base is the tree's own commit and the tree has no change to a tracked file. This run ends GATE: INCOMPLETE (exit 3) at best." -ForegroundColor Yellow
        }
        if ($builds.base.bench.benchSha256 -eq $builds.new.bench.benchSha256) { $same += 'brimir_bench.exe' }
        if ($builds.base.vkhost.vkhostSha256 -eq $builds.new.vkhost.vkhostSha256) { $same += 'brimir_vkhost.exe' }
        if ($builds.base.vkhost.coreSha256 -and $builds.base.vkhost.coreSha256 -eq $builds.new.vkhost.coreSha256) { $same += 'brimir_libretro.dll' }
    }

    # 2.-6. The checks, each returning its status (pass, fail, error, not-measured) and the details of its line.
    $checkBlocks = @{
        'sw-output' = {
            $dir = Join-Path $Out 'sw-output'
            $a = @('-Base', $bins.base, '-New', $bins.new, '-States', '-Out', $dir)
            # prove.ps1 refuses to compare a bench with itself; the gate of a tree that changes no bench code does.
            if ($same -contains 'brimir_bench.exe') { $a += '-AllowSame' }
            $r = Invoke-GateScript 'sw-output' 'prove.ps1' $a
            return Get-GateLine (Get-GateProveStatus $r.exit (Read-GateRows (Join-Path $dir 'prove.csv')) $proveCases) $r
        }
        'vk-output' = {
            $runs = @(foreach ($side in 'base', 'new') {
                    Invoke-GateScript "vk-output-$side" 'gpu_hash_runs.ps1' @('-Out', (Join-Path $Out "hash-$side"), '-Bin', $bins[$side], '-Games', '-Roms', $roms)
                })
            $c = Compare-GateHashDirs (Join-Path $Out 'hash-base') (Join-Path $Out 'hash-new')
            # The cases each run set out to run: its case files must be exactly these.
            $lists = @{}
            foreach ($side in 'base', 'new') { $lists[$side] = @(Read-GateCaseList (Join-Path $Out "hash-$side-logs\cases.txt")) }
            return Get-GateLine (Get-GateHashStatus $runs[0].exit $runs[1].exit $c $lists.base $lists.new) @($runs | Where-Object { $_.exit -ne 0 })
        }
        'sw-speed' = {
            $dir = Join-Path $Out 'sw-speed'
            $r = Invoke-GateScript 'sw-speed' 'measure.ps1' @('-A', $bins.base, '-B', $bins.new, '-Windows', ($windows -join ','), '-Rounds', "$Rounds",
                '-SelfCheck', '-SelfCheckWindows', 'gh', '-Out', $dir)
            # measure.ps1 has no exit code for a slowdown: 0 is a complete measurement, 1 a script error.
            $rows = Read-GateRows (Join-Path $dir 'measure-summary.csv')
            return Get-GateLine (Get-GateSpeedStatus -Exit $r.exit -Rows $rows -Cases $swCases -Metrics 'p50' -FailPercent $FailPercent -ResultCodes 0) $r
        }
        'sw-dll-speed' = { return Invoke-GateGpuSpeed 'sw-dll-speed' @('-Api', 'software') $dllGames @('1') $dllCases }
        'vk-speed' = { return Invoke-GateGpuSpeed 'vk-speed' @() $games $scales $vkCases }
    }
    $label = @{ pass = 'pass'; fail = 'FAIL'; error = 'ERROR'; 'not-measured' = 'NOT MEASURED'; skipped = 'skipped' }
    $checks = @(foreach ($name in $checkNames) {
            $status, $detail = if ($skipList -contains $name) { 'skipped', '' }
                elseif ($buildError) { 'error', $buildError }
                else { try { & $checkBlocks[$name] } catch { 'error', "regression_gate.ps1: $_" } }
            Write-Host "=== ${name}: $($label[$status])$(if ($detail) { " ($detail)" })" -ForegroundColor $(if ($status -eq 'pass') { 'Green' } elseif ($status -eq 'skipped') { 'Yellow' } else { 'Red' })
            @{ name = $name; status = $status; detail = $detail }
        })
    $sw.Stop()

    # 7. gate.md and the exit code.
    $code = Get-GateExitCode $checks $sameSource
    $verdict = Get-GateVerdict $checks $changed $sameSource
    $sha = { param($s) if ($s) { $s.Substring(0, 16) } else { '(none)' } }
    $md = @("# Regression gate: the working tree against $Base", '',
        "$(Get-Date -Format 'yyyy-MM-dd HH:mm'), $([math]::Round($sw.Elapsed.TotalMinutes)) min; results in $Out.", '')
    foreach ($side in $builds.Keys) {
        $b = $builds[$side]
        $st = if ($b.bench.status) { 'DIRTY: ' + ((($b.bench.status -split "`r?`n") | Where-Object { $_ } | ForEach-Object { "``$_``" }) -join '; ') } else { 'clean' }
        $md += "- $($sideName[$side])$(if ($side -eq 'base') { " (``-Base $Base``)" }): commit $($b.bench.commit), ``git status --porcelain`` at build: $st; " +
            "bench $(& $sha $b.bench.benchSha256), core $(& $sha $b.vkhost.coreSha256), vkhost $(& $sha $b.vkhost.vkhostSha256) (SHA-256); $($b.bench.binDir)" +
            $(foreach ($w in @($b.bench.warning, $b.vkhost.warning | Where-Object { $_ } | Select-Object -Unique)) { "; WARNING: $w" })
    }
    if ($buildError) { $md += "- $buildError" }
    elseif ($sameSource) {
        $md += "- base and tree are the same commit, and the tree has no change to a tracked file: the checks compared this commit with itself, so there was nothing to compare and the run cannot pass. -Base is the commit the branch started from."
    } elseif ($sameCommit) {
        $md += "- base and tree are the same commit: the gate compared this commit with the tree's uncommitted changes. It says nothing about a branch: -Base is the commit the branch started from."
    }
    if ($same.Count) { $md += "- the same file on both sides (SHA-256): $($same -join ', '). A check of it compares a build with itself." }
    if ($changed.Count) { $md += "- parameters not at their defaults: $($changed -join ' '). The bar for a renderer branch is the gate at its defaults; a pass of this run is marked ``reduced`` in the verdict." }
    $md += ''
    $md += $checks | ForEach-Object { "- $($_.name): $($label[$_.status])$(if ($_.detail) { " ($($_.detail))" })" }
    $md += @('', $verdict)
    $md | Set-Content -LiteralPath (Join-Path $Out 'gate.md') -Encoding utf8
    $md | Write-Host
    Write-Host "exit $code; $(Join-Path $Out 'gate.md')"
    exit $code
} catch {
    Write-Host "regression_gate.ps1 error: $_" -ForegroundColor Red
    Write-Host $_.ScriptStackTrace
    exit 2
}
