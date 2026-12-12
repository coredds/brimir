<#
.SYNOPSIS
  Times two builds on the Vulkan renderer with brimir_vkhost, by measure.ps1's method: paired, interleaved rounds, every
  run pinned (one logical CPU per physical core, CPU 0's core left out) at High priority and started only on a quiet
  machine, one discarded run per build first (and with -SelfCheck an A-vs-A check). A case is a game x internal
  resolution, in game from the recon state (-Records, states\<game>.state):
    brimir_vkhost --bios <bios> --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game <rom>
        --load-state <state> --warmup <the window's> --frames <Frames> [--internal-resolution <N>]
  Two metrics, from the host's 'vkhost: timing:' line (means over the recorded frames): total, the ms/frame with the
  host's wait for the GPU and its copy of every frame, and cpu, without that readback. Per case and round the ratio B/A
  is taken; the result is the median ratio with its min..max over the rounds and a verdict that needs the same sign in
  at least 80 % of the rounds. A case fails when total or cpu is SLOWER by -FailPercent or more, or when fewer than
  -Rounds rounds have a valid A and B run. Writes gpu_measure.csv (every run), gpu_measure-summary.csv, gpu_measure.md,
  rejected.csv, provenance.json and logs\ (each run's stderr).
  Exit 0 no case fails; 1 a case fails by the slowdown rule; 2 a script error, a missing ROM, BIOS, state or
  brimir_vkhost.exe, or a case with too few valid pairs (when none fails by the slowdown rule); 3 the self-check failed.
.EXAMPLE
  tools\perf\gpu_measure.ps1 -A <base bin> -B <new bin> -SelfCheck
  tools\perf\gpu_measure.ps1 -A <base bin> -B <new bin> -Games vf2,burning -Scales 4 -Rounds 10
#>
param(
    [Parameter(Mandatory)][string]$A,
    [Parameter(Mandatory)][string]$B,
    [string[]]$Games = @('rally', 'vf2', 'pdz', 'burning', 'gh', 'sfz3'),
    [string[]]$Scales = @('1', '4'),   # internal resolutions (1-4)
    [int]$Rounds = 6,
    [int]$Frames = 1200,
    [double]$FailPercent = 2,          # a case SLOWER by this much or more (total or cpu) fails
    [string]$Affinity = '',            # hex mask; default: one logical CPU per physical core, without CPU 0's core
    [double]$MaxLoad = 5,              # % CPU used by others before a run
    [int]$QuietWaitSeconds = 120,
    [switch]$RequireQuiet,             # fail instead of running (flagged) when the machine stays busy
    [double]$OutlierPercent = 8,       # a run this far from its cell's median total is re-run
    [int]$MaxReruns = 3,
    [switch]$SelfCheck,
    [string[]]$SelfCheckGames = @('gh'),
    [int]$SelfCheckRounds = 4,
    [double]$SelfCheckLimit = 3,       # max paired spread of total (max - min of B/A, %) allowed in the self-check
    [string]$Records = $(if ($env:BRIMIR_PERF_RECORDS) { $env:BRIMIR_PERF_RECORDS } else { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\docs\superpowers\records\2026-11-11-perf-recon')) }),
    [string]$Roms = 'F:\OneDrive\Roms\saturn',
    [string]$BiosDir = '',             # default: <repo>\tests\fixtures
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
try {
    . (Join-Path $PSScriptRoot 'common.ps1')
    if (-not $BiosDir) { $BiosDir = Join-Path $PerfRepo 'tests\fixtures' }

    # A list parameter as names: 'a,b' in one string (pwsh -File) or an array.
    function Split-GpuList([string[]]$List) {
        return @($List | ForEach-Object { $_.Split(',') } | ForEach-Object { $_.Trim() } | Where-Object { $_ } | Select-Object -Unique)
    }

    function Select-GpuGames([string[]]$List) {
        $known = @($PerfWindows.Keys | Where-Object { $PerfWindows[$_].game })
        $names = Split-GpuList $List
        if (-not $names.Count) { throw "No game given (known: $($known -join ', '))" }
        foreach ($n in $names) {
            if ($known -notcontains $n) { throw "Unknown game '$n' (known: $($known -join ', '))" }
        }
        return $names
    }

    function Get-GpuHost([string]$BinDir) {
        $exe = Join-Path $BinDir 'brimir_vkhost.exe'
        if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing brimir_vkhost.exe: $exe" }
        return (Resolve-Path -LiteralPath $exe).Path
    }

    # Which build ran: the host and the core beside it (path, SHA-256) and the commit of baseline.ps1's provenance.json.
    function Get-GpuProvenance([string]$Exe) {
        $dir = Split-Path $Exe
        $info = [ordered]@{ binDir = $dir; vkhost = $Exe; vkhostSha256 = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash }
        $core = Join-Path $dir 'brimir_libretro.dll'
        if (Test-Path -LiteralPath $core) {
            $info.core = $core
            $info.coreSha256 = (Get-FileHash -LiteralPath $core -Algorithm SHA256).Hash
        }
        $built = Join-Path $dir 'provenance.json'
        if (Test-Path -LiteralPath $built) {
            $p = Get-Content -LiteralPath $built -Raw | ConvertFrom-Json
            $info.commit = $p.commit
            $info.status = [string]$p.status # `git status --porcelain` of the source when it was built
            $sha = @{ 'brimir_vkhost.exe' = $info.vkhostSha256; 'brimir_libretro.dll' = $info.coreSha256 }
            $changed = @($sha.Keys | Sort-Object | Where-Object { $sha[$_] -and $p.files.$_ -and $p.files.$_ -ne $sha[$_] })
            if ($changed.Count) { $info.warning = "$($changed -join ', ') changed since provenance.json was written" }
        } else {
            $info.commit = '(no provenance.json)'
        }
        return [pscustomobject]$info
    }

    $gameList = @(Select-GpuGames $Games)
    $scGames = @(if ($SelfCheck) { Select-GpuGames $SelfCheckGames })
    $scaleList = @(Split-GpuList $Scales | ForEach-Object {
            $n = 0
            if (-not [int]::TryParse($_, [ref]$n) -or $n -lt 1 -or $n -gt 4) { throw "Invalid scale '$_' (1-4)" }
            $n
        })
    if (-not $scaleList.Count) { throw 'No scale given (1-4)' }
    if ($Rounds -lt 2) { throw '-Rounds must be at least 2' }
    if ($Rounds -lt 5) { Write-Warning "Only $Rounds rounds: the verdict needs 5 or more to be meaningful" }
    # Every input before the first run: a missing file must fail the script, not a case an hour in.
    $vkhost = @{ A = Get-GpuHost $A; B = Get-GpuHost $B }
    foreach ($g in @($gameList + $scGames | Select-Object -Unique)) {
        $w = $PerfWindows[$g]
        foreach ($p in @((Join-Path $Roms $w.game), (Join-Path $BiosDir $BiosFiles[$w.region]), (Join-Path $Records "states\$g.state"))) {
            if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Missing input for game ${g}: $p" }
        }
    }
    if (-not $Out) { $Out = Join-Path $PerfScratch ("perf-gpu-measure\" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
    New-Item -ItemType Directory -Force $Out, (Join-Path $Out 'logs') | Out-Null
    $Out = (Resolve-Path -LiteralPath $Out).Path

    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $mask = Get-PerfAffinityMask $Affinity
    $maskCpus = @(for ($c = 0; $c -lt 64; $c++) { if ($mask -band (1L -shl $c)) { $c } })
    $power = ((powercfg /getactivescheme) -join ' ').Trim()

    $prov = [ordered]@{
        A = Get-GpuProvenance $vkhost.A; B = Get-GpuProvenance $vkhost.B
        cpu = "$($cpu.Name.Trim()) ($([int]$cpu.NumberOfCores) cores, $([int]$cpu.NumberOfLogicalProcessors) logical)"
        gpu = (@(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) (driver $($_.DriverVersion))" }) -join '; ')
        affinity = ('0x{0:X}' -f $mask); affinityCpus = ($maskCpus -join ','); priority = 'High'
        powerScheme = $power; maxLoad = $MaxLoad; rounds = $Rounds; frames = $Frames
        games = ($gameList -join ','); scales = ($scaleList -join ','); failPercent = $FailPercent
    }
    $prov | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out 'provenance.json') -Encoding utf8
    foreach ($side in 'A', 'B') {
        $p = $prov[$side]
        $note = if ($p.status) { '  DIRTY build (git status recorded in gpu_measure.md)' } else { '' }
        if ($p.warning) { $note += "  WARNING: $($p.warning)" }
        Write-Host "${side}: $($p.commit)  vkhost $($p.vkhostSha256.Substring(0, 16))  core $(if ($p.coreSha256) { $p.coreSha256.Substring(0, 16) } else { '(not beside the host)' })  ($($p.binDir))$note"
    }
    Write-Host "CPU affinity $($prov.affinity) (CPUs $($prov.affinityCpus)), High priority; $power"
    Write-Host "out: $Out"

    # Waits for a quiet machine (other processes' CPU use <= MaxLoad %), returns the last load sample.
    function Wait-PerfQuiet {
        $deadline = (Get-Date).AddSeconds($QuietWaitSeconds)
        while ($true) {
            $load = [PerfCpu]::Load(1000)
            if ($load -le $MaxLoad -or (Get-Date) -gt $deadline) { break }
        }
        if ($load -gt $MaxLoad -and $RequireQuiet) { throw ("Machine busy: {0:n1} % CPU used by other processes" -f $load) }
        return $load
    }

    # One pinned, High-priority vkhost run; returns its parsed row (total and cpu NaN without a timing line).
    function Invoke-GpuRun([string]$Build, [string]$Exe, [string]$Game, [int]$Scale, [string]$Tag) {
        $w = $PerfWindows[$Game]
        $hostArgs = @('--bios', (Join-Path $BiosDir $BiosFiles[$w.region]), '--fixed-date', '--vulkan', '--gpu-vdp1', '--no-validation', '--hash',
            '--game', (Join-Path $Roms $w.game), '--load-state', (Join-Path $Records "states\$Game.state"),
            '--warmup', "$($w.warmup)", '--frames', "$Frames")
        if ($Scale -gt 1) { $hostArgs += @('--internal-resolution', "$Scale") }
        $waitStart = Get-Date
        $load = Wait-PerfQuiet
        $wait = [math]::Round(((Get-Date) - $waitStart).TotalSeconds, 1)
        $psi = [Diagnostics.ProcessStartInfo]::new($Exe, (($hostArgs | ForEach-Object { Format-PerfArg $_ }) -join ' '))
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $proc = [Diagnostics.Process]::Start($psi)
        try {
            $proc.ProcessorAffinity = [IntPtr]$mask
            $proc.PriorityClass = [Diagnostics.ProcessPriorityClass]::High
        } catch {
            if (-not $proc.HasExited) { throw } # a host that has already exited is a failed run, not a script error
        }
        $stdout = $proc.StandardOutput.ReadToEndAsync() # the frame hashes: read so that the pipe never fills, not kept
        $stderr = $proc.StandardError.ReadToEndAsync()
        $proc.WaitForExit()
        $null = $stdout.Result
        $t = $stderr.Result
        Set-Content -LiteralPath (Join-Path $Out "logs\$Tag.txt") -Value $t
        $m = [regex]::Match($t, 'vkhost: timing: ([\d.]+) ms/frame \(([\d.]+) without the host readback\)')
        return [pscustomobject]@{
            tag = $Tag; game = $Game; scale = $Scale; build = $Build
            total = if ($m.Success) { [double]$m.Groups[1].Value } else { [double]::NaN }
            cpu = if ($m.Success) { [double]$m.Groups[2].Value } else { [double]::NaN }
            load = [math]::Round($load, 1); wait = $wait; busy = $load -gt $MaxLoad; exit = $proc.ExitCode
        }
    }

    # A run that counts: exit 0 and both figures of the timing line.
    function Test-GpuRunValid($Row) {
        return $Row.exit -eq 0 -and $Row.total -gt 0 -and $Row.cpu -gt 0
    }

    function Write-GpuRow($Row, [string]$Csv) {
        if (-not (Test-Path -LiteralPath $Csv)) { 'tag,round,game,scale,build,total,cpu,load,wait,busy,exit,status' | Set-Content $Csv }
        ($Row.tag, $Row.round, $Row.game, $Row.scale, $Row.build, $Row.total, $Row.cpu,
            $Row.load, $Row.wait, $Row.busy, $Row.exit, $Row.status) -join ',' | Add-Content $Csv
    }

    # Paired rounds: A then B in odd rounds, B then A in even rounds. $Exes maps A/B to the hosts.
    function Invoke-GpuRounds($Exes, [string[]]$GameSet, [int[]]$ScaleSet, [int]$RoundCount, [string]$Prefix, [string]$Csv) {
        $rows = [System.Collections.Generic.List[object]]::new()
        for ($r = 1; $r -le $RoundCount; $r++) {
            foreach ($g in $GameSet) {
                foreach ($sc in $ScaleSet) {
                    foreach ($side in $(if ($r % 2) { 'A', 'B' } else { 'B', 'A' })) {
                        $row = Invoke-GpuRun $side $Exes[$side] $g $sc "$Prefix$g-${sc}x-$side-r$r"
                        $row | Add-Member round $r
                        $row | Add-Member status 'used'
                        $rows.Add($row)
                        Write-GpuRow $row $Csv
                        Write-Host ("{0}r{1} {2,-8} {3}x {4}: total {5,7:n3}  cpu {6,7:n3} ms/frame{7}{8}" -f $Prefix, $r, $g, $sc, $side, $row.total, $row.cpu,
                            $(if ($row.busy) { "  BUSY $($row.load) %" } else { '' }), $(if ($row.exit) { "  EXIT $($row.exit)" } else { '' }))
                    }
                }
            }
        }
        return ,$rows
    }

    # Re-runs a run that failed (non-zero exit or no timing line), started on a busy machine (load above MaxLoad after
    # QuietWaitSeconds), or lies more than OutlierPercent from its cell's median total (median of the cell's quiet
    # runs), up to MaxReruns times each; the last try is used in its round. Rejected runs go to $Rejected.
    function Invoke-GpuReruns($Rows, $Exes, [string[]]$GameSet, [int[]]$ScaleSet, [string]$Prefix, $Rejected) {
        foreach ($g in $GameSet) {
            foreach ($sc in $ScaleSet) {
                foreach ($side in 'A', 'B') {
                    $cell = @($Rows | Where-Object { $_.game -eq $g -and $_.scale -eq $sc -and $_.build -eq $side -and $_.status -eq 'used' })
                    $quiet = @($cell | Where-Object { -not $_.busy -and (Test-GpuRunValid $_) })
                    $med = Get-PerfMedian ([double[]]@($(if ($quiet.Count) { $quiet.total } else { $cell.total })))
                    foreach ($run in $cell) {
                        $try = 0
                        $current = $run
                        while ($try -lt $MaxReruns -and (-not (Test-GpuRunValid $current) -or $current.busy -or
                                [math]::Abs($current.total / $med - 1) * 100 -gt $OutlierPercent)) {
                            $try++
                            $current.status = 'rejected'
                            $Rejected.Add($current)
                            $redo = Invoke-GpuRun $side $Exes[$side] $g $sc "$Prefix$g-${sc}x-$side-r$($run.round)-rerun$try"
                            $redo | Add-Member round $run.round
                            $redo | Add-Member status 'used'
                            $Rows.Add($redo)
                            Write-Host ("{0}rerun r{1} {2,-8} {3}x {4}: {5:n3}{6}{7} -> {8:n3}{9}{10} ms/frame (median {11:n3})" -f $Prefix, $run.round, $g, $sc, $side,
                                $current.total, $(if ($current.busy) { ' (busy)' } else { '' }), $(if ($current.exit) { " (exit $($current.exit))" } else { '' }),
                                $redo.total, $(if ($redo.busy) { ' (busy)' } else { '' }), $(if ($redo.exit) { " (exit $($redo.exit))" } else { '' }), $med)
                            $current = $redo
                        }
                    }
                }
            }
        }
    }

    # Per game x scale: the paired B/A ratios of total and cpu over the rounds with a valid A and B run (pairs). A case
    # fails on a slowdown of FailPercent or more in either metric, or with fewer pairs than rounds.
    function Get-GpuSummary($Rows, [string[]]$GameSet, [int[]]$ScaleSet, [int]$RoundCount) {
        foreach ($g in $GameSet) {
            foreach ($sc in $ScaleSet) {
                $s = [ordered]@{ game = $g; scale = $sc }
                $used = @($Rows | Where-Object { $_.game -eq $g -and $_.scale -eq $sc -and $_.status -eq 'used' -and (Test-GpuRunValid $_) })
                foreach ($side in 'A', 'B') {
                    $s["${side}_total"] = [math]::Round((Get-PerfMedian ([double[]]@($used | Where-Object build -eq $side | ForEach-Object total))), 3)
                }
                $pairs = @(foreach ($r in @($used | ForEach-Object round | Sort-Object -Unique)) {
                        $ra = $used | Where-Object { $_.round -eq $r -and $_.build -eq 'A' } | Select-Object -First 1
                        $rb = $used | Where-Object { $_.round -eq $r -and $_.build -eq 'B' } | Select-Object -First 1
                        if ($ra -and $rb) { [pscustomobject]@{ total = $rb.total / $ra.total; cpu = $rb.cpu / $ra.cpu } }
                    })
                foreach ($metric in 'total', 'cpu') {
                    $v = Get-PerfRatioVerdict ([double[]]@($pairs | ForEach-Object $metric))
                    foreach ($k in 'change', 'min', 'max', 'spread', 'sameSign', 'verdict') { $s["${metric}_$k"] = $v.$k }
                }
                $s.pairs = $pairs.Count
                $s.fails = (Test-PerfSlowdownFails $s.total_verdict $s.total_change $FailPercent) -or
                    (Test-PerfSlowdownFails $s.cpu_verdict $s.cpu_change $FailPercent) -or $pairs.Count -lt $RoundCount
                [pscustomobject]$s
            }
        }
    }

    $csv = Join-Path $Out 'gpu_measure.csv'
    $sw = [Diagnostics.Stopwatch]::StartNew()

    # One discarded run per build (caches, disc image, shader and pipeline caches, clocks).
    foreach ($side in 'A', 'B') {
        $null = Invoke-GpuRun $side $vkhost[$side] $gameList[0] $scaleList[0] "warmup-$side"
        Write-Host "warm-up run $side done (discarded)"
    }

    $rejected = [System.Collections.Generic.List[object]]::new()
    $selfCheckResult = $null
    if ($SelfCheck) {
        $scExes = @{ A = $vkhost.A; B = $vkhost.A }
        $scCsv = Join-Path $Out 'selfcheck.csv'
        $scRows = Invoke-GpuRounds $scExes $scGames $scaleList $SelfCheckRounds 'selfcheck-' $scCsv
        Invoke-GpuReruns $scRows $scExes $scGames $scaleList 'selfcheck-' $rejected
        Remove-Item -LiteralPath $scCsv
        $scRows | ForEach-Object { Write-GpuRow $_ $scCsv }
        $selfCheckResult = @(Get-GpuSummary $scRows $scGames $scaleList $SelfCheckRounds)
        $selfCheckResult | Export-Csv (Join-Path $Out 'selfcheck-summary.csv') -NoTypeInformation
        $selfCheckResult | Format-Table game, scale, A_total, total_change, total_min, total_max, total_spread, cpu_spread, pairs -AutoSize | Out-String | Write-Host
        # A cell without a result (verdict n/a, spread NaN) must fail too: the maximum below skips NaN.
        $scMissing = @($selfCheckResult | Where-Object { $_.total_verdict -eq 'n/a' -or [double]::IsNaN($_.total_spread) } | ForEach-Object { "$($_.game) $($_.scale)x" })
        if ($scMissing.Count) {
            Write-Host "SELF-CHECK FAILED: no A vs A result for $($scMissing -join ', ') (fewer than two paired rounds measured; see logs)" -ForegroundColor Red
            exit 3
        }
        $worst = ($selfCheckResult | Measure-Object total_spread -Maximum).Maximum
        if ($worst -gt $SelfCheckLimit) {
            Write-Host ("SELF-CHECK FAILED: A vs A paired spread of total {0:n2} % > {1} %: the machine is too noisy to measure" -f $worst, $SelfCheckLimit) -ForegroundColor Red
            exit 3
        }
        Write-Host ("self-check OK: A vs A paired spread of total at most {0:n2} %" -f $worst) -ForegroundColor Green
    }

    $rows = Invoke-GpuRounds $vkhost $gameList $scaleList $Rounds '' $csv
    Invoke-GpuReruns $rows $vkhost $gameList $scaleList '' $rejected
    Remove-Item -LiteralPath $csv
    $rows | ForEach-Object { Write-GpuRow $_ $csv }
    $rejected | ForEach-Object { Write-GpuRow $_ (Join-Path $Out 'rejected.csv') }
    $sw.Stop()

    $summary = @(Get-GpuSummary $rows $gameList $scaleList $Rounds)
    $summary | Export-Csv (Join-Path $Out 'gpu_measure-summary.csv') -NoTypeInformation
    $slow = @($summary | Where-Object { (Test-PerfSlowdownFails $_.total_verdict $_.total_change $FailPercent) -or (Test-PerfSlowdownFails $_.cpu_verdict $_.cpu_change $FailPercent) })
    $short = @($summary | Where-Object { $_.pairs -lt $Rounds })
    $f = { param($v) if ($v -is [double] -and [double]::IsNaN($v)) { '-' } else { '{0:n2}' -f $v } }
    $busy = @($rows | Where-Object { $_.status -eq 'used' -and $_.busy }).Count
    $md = @("# gpu_measure: A $($prov.A.commit) vs B $($prov.B.commit)", '',
        "$Rounds paired rounds (A,B / B,A alternating), Vulkan (``--vulkan --gpu-vdp1 --no-validation``), in game from the recon states, $Frames frames per case after the window's warmup, CPUs $($prov.affinityCpus) at High priority, $power. GPU: $($prov.gpu). Wall $([math]::Round($sw.Elapsed.TotalMinutes)) min; $($rejected.Count) runs rejected and re-run (failed, started above $MaxLoad % background load, or > $OutlierPercent % from the cell median; self-check included); $busy used runs still started above $MaxLoad %.", '',
        "total = ms/frame of the recorded frames with the host's readback of every frame (its wait for the GPU and its copy), cpu = without the readback; both are the host's means, medians over the rounds in the A and B columns. Change = median over rounds of B/A - 1, [min..max] over the rounds. Verdict faster/SLOWER needs the same sign in >= 80 % of the rounds. A case fails (FAIL) when total or cpu is SLOWER by $FailPercent % or more, or with fewer than $Rounds valid pairs (rounds with a valid A and B run).", '')
    foreach ($side in 'A', 'B') {
        $p = $prov[$side]
        $st = if ($null -eq $p.status) { '(no provenance.json)' } elseif ($p.status) { 'DIRTY: ' + (($p.status -split "`r?`n" | Where-Object { $_ }) -join '; ') } else { 'clean' }
        $md += "${side}: $($p.commit), ``git status --porcelain`` at build: $st$(if ($p.warning) { "; WARNING: $($p.warning)" }) ($($p.binDir)); brimir_vkhost.exe $($p.vkhostSha256), brimir_libretro.dll $(if ($p.coreSha256) { $p.coreSha256 } else { '(not beside the host)' })"
        $md += ''
    }
    if ($selfCheckResult) {
        $md += "Self-check A vs A ($SelfCheckRounds rounds, total): " + (($selfCheckResult | ForEach-Object { "$($_.game) $($_.scale)x $(& $f $_.total_change) % [$(& $f $_.total_min)..$(& $f $_.total_max)]" }) -join '; ')
        $md += ''
    }
    $md += @('| game | scale | A total | B total | total change % [min..max] | same sign | total verdict | cpu change % [min..max] | same sign | cpu verdict | pairs | result |',
        '|---|---|---|---|---|---|---|---|---|---|---|---|')
    $md += $summary | ForEach-Object {
        "| $($_.game) | $($_.scale)x | $(& $f $_.A_total) | $(& $f $_.B_total) | $(& $f $_.total_change) [$(& $f $_.total_min)..$(& $f $_.total_max)] | $($_.total_sameSign) | $($_.total_verdict) | $(& $f $_.cpu_change) [$(& $f $_.cpu_min)..$(& $f $_.cpu_max)] | $($_.cpu_sameSign) | $($_.cpu_verdict) | $($_.pairs) | $(if ($_.fails) { 'FAIL' } else { '' }) |"
    }
    if ($rejected.Count) {
        $md += @('', ('Rejected runs: ' + (($rejected | ForEach-Object { "$($_.tag) $(& $f $_.total)" }) -join ', ')))
    }
    $md | Set-Content (Join-Path $Out 'gpu_measure.md') -Encoding utf8
    $md | Write-Host
    Write-Host ("{0} runs in {1:n1} min; results in {2}" -f $rows.Count, $sw.Elapsed.TotalMinutes, $Out)
    $case = { param($list) ($list | ForEach-Object { "$($_.game) $($_.scale)x" }) -join ', ' }
    if ($slow.Count) { Write-Host "FAILED: SLOWER by $FailPercent % or more: $(& $case $slow)" -ForegroundColor Red }
    if ($short.Count) { Write-Host "NOT MEASURED: fewer than $Rounds valid pairs for $(& $case $short) (runs failed or printed no timing line; see logs)" -ForegroundColor Red }
    if ($slow.Count) { exit 1 }
    if ($short.Count) { exit 2 }
    exit 0
} catch {
    Write-Host "gpu_measure.ps1 error: $_" -ForegroundColor Red
    Write-Host $_.ScriptStackTrace
    exit 2
}
