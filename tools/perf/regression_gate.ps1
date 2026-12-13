<#
.SYNOPSIS
  The regression gate of a renderer branch: builds a base commit and the working tree (baseline.ps1, Release+LTO) and
  runs four checks of the tree against the base, one after the other:
    sw-output  prove.ps1 -States: the software renderer's frames, audio and states are identical;
    vk-output  gpu_hash_runs.ps1 -Games on each build: the Vulkan renderer's cases are identical;
    sw-speed   measure.ps1 -SelfCheck: no window x mode is SLOWER by -FailPercent or more in p50;
    vk-speed   gpu_measure.ps1 -SelfCheck: no game x scale is SLOWER by -FailPercent or more in total or cpu.
  Each script runs in a child PowerShell, so the exit code read is its own. Writes <Out>\gate.md: the two builds, the
  parameters that are not at their defaults, one line per check and the verdict. The scripts' output is in
  <Out>\logs\<name>.log and their results in <Out>\sw-output, hash-base, hash-new, sw-speed and vk-speed; the gate's
  earlier results in -Out are deleted first.
  Exit 0 every check passed (GATE: PASS); 1 a check failed, or a timing check could not be measured (GATE: FAIL); 2 a
  build, a check or the gate itself ended with an error (GATE: FAIL, or no gate.md); 3 nothing failed but a check was
  skipped with -Skip (GATE: INCOMPLETE): a run with a skipped check never passes.
  -Skip, -SwWindows, -VkGames and -VkScales take one comma-separated string each: quote a list typed in a session
  (-SwWindows 'gh,vf2').
.EXAMPLE
  tools\perf\regression_gate.ps1 -Base master
.EXAMPLE
  tools\perf\regression_gate.ps1 -Base master -Skip 'sw-speed,vk-speed'
  # the output checks alone, on a machine that is in use: exit 3 at best
#>
param(
    [string]$Base = '',                # the commit the working tree is compared with (needed)
    [string]$Out = '',                 # default: %TEMP%\opencode\gate\<timestamp>
    [string]$Skip = '',                # checks to leave out: sw-output, vk-output, sw-speed, vk-speed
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
    $checkNames = 'sw-output', 'vk-output', 'sw-speed', 'vk-speed'
    $roms = 'F:\OneDrive\Roms\saturn'
    # The defaults of the param block above, to name the parameters of a run that is not the full gate.
    $defaults = @{}
    foreach ($p in $MyInvocation.MyCommand.ScriptBlock.Ast.ParamBlock.Parameters) {
        $defaults[$p.Name.VariablePath.UserPath] = $p.DefaultValue.SafeGetValue()
    }

    if (-not $Out) { $Out = Join-Path $PerfScratch ("gate\" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
    New-Item -ItemType Directory -Force $Out | Out-Null
    $Out = (Resolve-Path -LiteralPath $Out).Path
    # Results of an earlier run into the same directory would read as this run's after an early exit.
    'gate.md', 'logs', 'sw-output', 'hash-base', 'hash-base-logs', 'hash-new', 'hash-new-logs', 'sw-speed', 'vk-speed' |
        ForEach-Object { Join-Path $Out $_ } | Where-Object { Test-Path -LiteralPath $_ } | ForEach-Object { Remove-Item -LiteralPath $_ -Recurse -Force }
    New-Item -ItemType Directory -Force (Join-Path $Out 'logs') | Out-Null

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
    if ($Rounds -lt 2) { throw '-Rounds must be at least 2' }
    $windows = @(Split-GateList $SwWindows)
    if (-not $windows.Count) { throw '-SwWindows names no window' }
    foreach ($w in $windows) {
        if (-not $PerfWindows.Contains($w)) { throw "Unknown window '$w' in -SwWindows (known: $($PerfWindows.Keys -join ', '); $quote)" }
    }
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

    # A timing check from its script's run and summary CSV. $ResultCodes: the exit codes after which the summary holds
    # the result; 3 is a failed self-check and anything else an error. The gate applies the slowdown rule to the
    # summary itself, and a summary without a row has measured nothing.
    function Get-GateSpeedStatus($Run, [string]$Csv, [string[]]$Metrics, [int[]]$ResultCodes) {
        if ($Run.exit -eq 3) { return 'not-measured', (Get-GateReason $Run) }
        if ($ResultCodes -notcontains $Run.exit) { return 'error', (Get-GateReason $Run) }
        $rows = @(if (Test-Path -LiteralPath $Csv) { Import-Csv -LiteralPath $Csv })
        if (-not $rows.Count) { return 'error', "no result in $Csv; $(Get-GateReason $Run)" }
        $failures = @(Get-GateSpeedFailures $rows $Metrics $FailPercent)
        if ($Run.exit -ne 0 -or @($failures -notmatch ' not measured$').Count) {
            return 'fail', $(if ($failures.Count) { $failures -join '; ' } else { Get-GateReason $Run })
        }
        if ($failures.Count) { return 'not-measured', ($failures -join '; ') }
        return 'pass', "$($rows.Count) case$(if ($rows.Count -ne 1) { 's' }), none SLOWER by $FailPercent % or more in $($Metrics -join ' or ')"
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
    if (-not $buildError) {
        if ($builds.base.bench.benchSha256 -eq $builds.new.bench.benchSha256) { $same += 'brimir_bench.exe' }
        if ($builds.base.vkhost.vkhostSha256 -eq $builds.new.vkhost.vkhostSha256) { $same += 'brimir_vkhost.exe' }
        if ($builds.base.vkhost.coreSha256 -and $builds.base.vkhost.coreSha256 -eq $builds.new.vkhost.coreSha256) { $same += 'brimir_libretro.dll' }
    }

    # 2.-5. The checks, each returning its status (pass, fail, error, not-measured) and the details of its line.
    $checkBlocks = @{
        'sw-output' = {
            $dir = Join-Path $Out 'sw-output'
            $a = @('-Base', $bins.base, '-New', $bins.new, '-States', '-Out', $dir)
            # prove.ps1 refuses to compare a bench with itself; the gate of a tree that changes no bench code does.
            if ($same -contains 'brimir_bench.exe') { $a += '-AllowSame' }
            $r = Invoke-GateScript 'sw-output' 'prove.ps1' $a
            $csv = Join-Path $dir 'prove.csv'
            $rows = @(if (Test-Path -LiteralPath $csv) { Import-Csv -LiteralPath $csv })
            $bad = @($rows | Where-Object result -ne 'same' | ForEach-Object { "$($_.window) $($_.mode): $($_.first)" })
            if ($r.exit -eq 0 -and $rows.Count -and -not $bad.Count) { return 'pass', "$($rows.Count) window x mode pairs identical" }
            if ($r.exit -eq 1 -and $bad.Count) { return 'fail', ($bad -join '; ') }
            return 'error', ((@(Get-GateReason $r) + $(if ($rows.Count) { $bad } else { "no result in $csv" })) -join '; ')
        }
        'vk-output' = {
            $status = 'pass'
            $notes = @()
            foreach ($side in 'base', 'new') {
                $dir = Join-Path $Out "hash-$side"
                $r = Invoke-GateScript "vk-output-$side" 'gpu_hash_runs.ps1' @('-Out', $dir, '-Bin', $bins[$side], '-Games', '-Roms', $roms)
                if ($r.exit -eq 0) { continue }
                # Exit 1: a case failed or was skipped. Anything else, or no case file at all: the run itself failed.
                $ran = $r.exit -eq 1 -and @(Get-ChildItem -LiteralPath $dir -File -Filter '*.txt' -ErrorAction SilentlyContinue).Count
                if (-not $ran) { $status = 'error' } elseif ($status -eq 'pass') { $status = 'fail' }
                $notes += "${side}: $(Get-GateReason $r)"
            }
            if ($status -eq 'error') { return 'error', ($notes -join '; ') }
            $c = Compare-GateHashDirs (Join-Path $Out 'hash-base') (Join-Path $Out 'hash-new')
            if ($c.differing.Count) { $notes += "differing: $($c.differing -join ', ')" }
            if ($c.missing.Count) { $notes += "on one side only: $($c.missing -join ', ')" }
            if (-not $c.cases) { $notes += 'no case to compare' }
            if (-not $c.ok) { $status = 'fail' }
            if ($status -eq 'pass') { return 'pass', "$($c.cases) cases identical" }
            return 'fail', ((@("$($c.cases) cases") + $notes) -join '; ')
        }
        'sw-speed' = {
            $dir = Join-Path $Out 'sw-speed'
            $r = Invoke-GateScript 'sw-speed' 'measure.ps1' @('-A', $bins.base, '-B', $bins.new, '-Windows', ($windows -join ','), '-Rounds', "$Rounds",
                '-SelfCheck', '-SelfCheckWindows', 'gh', '-Out', $dir)
            # measure.ps1 has no exit code for a slowdown: 0 is a complete measurement, 1 a script error.
            return Get-GateSpeedStatus $r (Join-Path $dir 'measure-summary.csv') @('p50') @(0)
        }
        'vk-speed' = {
            $dir = Join-Path $Out 'vk-speed'
            $r = Invoke-GateScript 'vk-speed' 'gpu_measure.ps1' @('-A', $bins.base, '-B', $bins.new, '-Games', ($games -join ','), '-Scales', ($scales -join ','),
                '-Rounds', "$Rounds", '-FailPercent', "$FailPercent", '-SelfCheck', '-Out', $dir)
            return Get-GateSpeedStatus $r (Join-Path $dir 'gpu_measure-summary.csv') @('total', 'cpu') @(0, 1)
        }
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

    # 6. gate.md and the exit code.
    $code = Get-GateExitCode $checks
    $verdict = switch ($code) {
        0 { 'GATE: PASS' }
        3 { "GATE: INCOMPLETE (skipped: $(@($checks | Where-Object { $_.status -eq 'skipped' } | ForEach-Object { $_.name }) -join ', '))" }
        default { 'GATE: FAIL' }
    }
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
    if ($same.Count) { $md += "- the same file on both sides (SHA-256): $($same -join ', '). A check of it compares a build with itself." }
    if ($changed.Count) { $md += "- parameters not at their defaults: $($changed -join ' '). The bar for a renderer branch is the gate at its defaults." }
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
