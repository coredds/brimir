<#
.SYNOPSIS
  ST-V sweep: runs brimir_vkhost over every zip of a folder (the MAME ST-V sets) and writes per-zip logs, the last
  frame, results.json and stv_sweep.md (the table COMPATIBILITY.md quotes).

.DESCRIPTION
  One brimir_vkhost process per zip (so a crash or hang ends only that zip), software renderer, default options, the
  zip loaded from -RomDir in place (a split clone reads its parent's zip beside it). Nothing is written into -BiosDir or
  -RomDir: the ST-V BIOS files the core accepts (src/bridge/stv/stv_bios.cpp) that exist in -BiosDir are copied into a
  fresh scratch system directory per zip, with a fresh scratch save directory beside it. -Scratch is a parent folder:
  the work happens in its subfolder 'sweep-work', which holds a marker file, and the script deletes only such a
  subfolder (it refuses any other, so a mistyped -Scratch cannot make it delete something else).

  Input (frames counted from 0, no warmup): coin (Select) at 1800 and Start at 1920, again at 3000 and 3120, each held
  5 frames; every frame hashed (--hash); the last frame (-Frames - 1) dumped as PPM.

  Result per zip (K: the frame where the picture last changed, the first frame of the final run of identical frames):
    refused: <error>              brimir_vkhost exited 2 and the core logged "Failed to load game: <error>"
    freeze (at frame N of M)      still running after -TimeoutMinutes (killed; a frontend would hang). N: the frames
                                  whose hash reached run.log (the host's stdout buffer can hold about 110 more), so a
                                  stuck retro_run shows a low N and a slow run one that grows with the timeout
    log flood (<n> MB)            killed while running because run.log + run.err passed -LogFloodMB
    host check failed: <text>; <picture>  the host exited 3: the run completed, but brimir_vkhost recorded a libretro
                                  contract problem (its first 'vkhost: FAILED: <text>' line); not a crash
    crash (exit <code>)           any other non-zero exit, or no 'frame ' line
    no picture (black from frame K)   over the last 1200 frames one distinct hash, and every byte of the dumped last
                                  frame below 0x10
    static picture (from frame K) over the last 1200 frames one distinct hash
    moving picture                over the last 1200 frames more than one distinct hash
  freeze, log flood and crash are the candidates for the exceptions list (tools/stv_db_gen/stv_db_table.cpp).
  result.json also holds distinct_hashes_all (the whole run), distinct_hashes_last (the last 1200 frames) and
  last_change_frame (K). -SelfTest runs the classification on synthetic runs and exits (0: all as expected).
  The title comes from the core's "ST-V game <set> (<title>), BIOS ..." line, the notice from the frontend message
  "Untested ST-V game: ..." (brimir_vkhost's 'vkhost: message' line). A zip that did not load is listed under its file
  name. After each zip the logs are cut to their first -LogLimitKB (after the frame hashes are read).

  Use a host built without tests (-VkHost <build>\bin\brimir_vkhost.exe of a build with BRIMIR_BUILD_TESTS=OFF): the
  core's developer log is on in a test build, and a game that logs a lot then runs very slowly.

  Output (-OutDir): <zip>\run.log (stdout: the frame hashes), <zip>\run.err (stderr: the core log and the vkhost
  lines), <zip>\frame_<n>.ppm (the last frame), <zip>\result.json, results.json, stv_sweep.md, sweep.log, and
  sweep.done when the run has ended. results.json and stv_sweep.md are built from every <zip>\result.json in -OutDir,
  so a rerun with -Only into the same -OutDir updates those zips and keeps the others.

.EXAMPLE
  pwsh tools\stv_sweep.ps1
  pwsh tools\stv_sweep.ps1 -Only bakubaku,astrass,pclubys -OutDir $env:LOCALAPPDATA\Temp\opencode\stv-sweep-trial
  pwsh tools\stv_sweep.ps1 -Only 'astrass,pclub*' -OutDir docs\superpowers\records\2026-12-11-stv-sweep   # rerun some
  pwsh tools\stv_sweep.ps1 -SelfTest
#>
[CmdletBinding()]
param(
    [string]$RomDir = 'F:\OneDrive\Roms\saturn\stv roms',
    [string]$BiosDir = 'F:\OneDrive\Roms\BIOS',
    [string]$OutDir,
    [string]$VkHost,
    [int]$Frames = 4800,
    [double]$TimeoutMinutes = 10,
    [string[]]$Only,
    [int]$LogLimitKB = 1024,
    [int]$LogFloodMB = 64,
    [string]$Scratch = (Join-Path $env:LOCALAPPDATA 'Temp\opencode\stv-sweep'),
    [switch]$KeepScratch,
    [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$runDate = Get-Date
if (-not $OutDir) { $OutDir = Join-Path $repo ('docs\superpowers\records\{0:yyyy-MM-dd}-stv-sweep' -f $runDate) }
if (-not $VkHost) { $VkHost = Join-Path $repo 'build-release\bin\brimir_vkhost.exe' }
$OutDir = [System.IO.Path]::GetFullPath($OutDir, (Get-Location).Path)
$VkHost = [System.IO.Path]::GetFullPath($VkHost, (Get-Location).Path)
$ScratchWork = Join-Path $Scratch 'sweep-work'
$ScratchMarker = '.stv-sweep-scratch'
$Window = 1200   # the frames the picture result looks at (the last ones)

# The ST-V BIOS names the core accepts (src/bridge/stv/stv_bios.cpp, kJapan, kUSA, kEurope, kTaiwan)
$BiosNames = @(
    'epr-20091.ic8', '20091.bin', 'epr-19730.ic8', 'epr19730.ic8', 'epr-17951a.ic8', 'mp17951a.s', 'epr-23603.ic8',
    'epr-17740a.ic8', 'epr-17740.ic8',
    'epr-17952a.ic8', 'mp17952a.s', 'epr-17741a.ic8',
    'epr-17954a.ic8', 'mp17954a.s',
    'epr-17953a.ic8', 'mp17953a.ic8', 'epr-19854.ic8', 'epr-17742a.ic8'
)

# Coin and Start twice (frames counted from 0)
$Presses = @(@(1800, 'select'), @(1920, 'start'), @(3000, 'select'), @(3120, 'start'))
$PressHold = 5

Add-Type -TypeDefinition @'
public static class StvSweepPixels {
    // The largest byte of data[offset..]
    public static int MaxByte(byte[] data, int offset) {
        int max = 0;
        for (int i = offset; i < data.Length; i++) { if (data[i] > max) max = data[i]; }
        return max;
    }
}
'@

function Get-Slug([string]$name) {
    $s = ($name -replace '[^A-Za-z0-9._-]+', '_').Trim('_')
    if (-not $s) { $s = 'zip' }
    return $s
}

function Write-Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss} {1}' -f (Get-Date), $msg
    Write-Host $line
    if ($script:LogFile) { Add-Content -LiteralPath $script:LogFile -Value $line -Encoding utf8 }
}

# Deletes only a folder this script made (named sweep-work, holding the marker file); a -Scratch that points at anything
# else is refused rather than emptied
function Remove-ScratchWork {
    if (-not (Test-Path -LiteralPath $ScratchWork)) { return }
    $marker = Join-Path $ScratchWork $ScratchMarker
    if ((Split-Path -Leaf $ScratchWork) -ne 'sweep-work' -or -not (Test-Path -LiteralPath $marker -PathType Leaf)) {
        throw "refusing to delete '$ScratchWork': it is not an stv_sweep scratch folder (no $ScratchMarker file in it); give another -Scratch"
    }
    Remove-Item -LiteralPath $ScratchWork -Recurse -Force
}

function Read-JsonFile([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    try { return Get-Content -LiteralPath $path -Raw | ConvertFrom-Json } catch { return $null }
}

# Size through an open handle: the directory entry of a file another process is writing can lag behind
function Get-LogBytes([string]$path) {
    try {
        $fs = [System.IO.File]::Open($path, 'Open', 'Read', 'ReadWrite, Delete')
        try { return $fs.Length } finally { $fs.Dispose() }
    } catch { return 0 }
}

# Keeps the first $LogLimitKB of a log
function Limit-LogSize([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return }
    $max = $LogLimitKB * 1KB
    $len = (Get-Item -LiteralPath $path).Length
    if ($len -le $max) { return }
    $buf = New-Object byte[] $max
    $fs = [System.IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
    try { $null = $fs.Read($buf, 0, $max) } finally { $fs.Dispose() }
    $note = [System.Text.Encoding]::ASCII.GetBytes("`n[stv_sweep: log truncated, $len bytes written, first $max kept]`n")
    $fs = [System.IO.File]::Open($path, 'Create', 'Write')
    try { $fs.Write($buf, 0, $max); $fs.Write($note, 0, $note.Length) } finally { $fs.Dispose() }
}

# The largest pixel byte of a binary PPM (P6, maxval 255, as brimir_vkhost writes it), or $null when unreadable
function Get-PpmMaxByte([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    $bytes = [System.IO.File]::ReadAllBytes($path)
    # The header is "P6\n<w> <h>\n255\n": the pixels start after the third newline
    $newlines = 0; $i = 0
    while ($i -lt $bytes.Length -and $newlines -lt 3) {
        if ($bytes[$i] -eq 10) { $newlines++ }
        $i++
    }
    $head = [System.Text.Encoding]::ASCII.GetString($bytes, 0, [math]::Min($i, 64))
    if ($newlines -lt 3 -or -not $head.StartsWith('P6')) { return $null }
    return [StvSweepPixels]::MaxByte($bytes, $i)
}

function Format-ExitCode($code) {
    if ($null -eq $code) { return 'none' }
    if ($code -ge 0 -and $code -le 255) { return "$code" }
    # 0xFFFFFFFF is the int32 -1 in PowerShell: mask with the int64 value
    return '0x{0:X8}' -f ([int64]$code -band [int64]4294967295)
}

# Hashes: objects with Frame and Hash, in frame order. LastChangeFrame is the first frame of the final run of identical
# frames (the frame where the picture last changed; the first recorded frame when it never changed)
function Get-HashStats($hashes) {
    $n = $hashes.Count
    if ($n -eq 0) { return @{ DistinctAll = 0; DistinctLast = 0; LastChangeFrame = $null } }
    $all = New-Object 'System.Collections.Generic.HashSet[string]'
    $last = New-Object 'System.Collections.Generic.HashSet[string]'
    for ($i = 0; $i -lt $n; $i++) {
        [void]$all.Add($hashes[$i].Hash)
        if ($i -ge $n - $Window) { [void]$last.Add($hashes[$i].Hash) }
    }
    $k = $n - 1
    while ($k -gt 0 -and $hashes[$k - 1].Hash -eq $hashes[$k].Hash) { $k-- }
    return @{ DistinctAll = $all.Count; DistinctLast = $last.Count; LastChangeFrame = $hashes[$k].Frame }
}

# The result of one run from what the host left behind (no file access, so -SelfTest can feed it):
# Flooded, LogBytes, TimedOut, Exit, LoadError, HostFailure (the first 'vkhost: FAILED:' text), Hashes, Frames,
# DumpMaxByte (the largest byte of the dumped last frame, $null when there is none)
function Get-SweepResult([hashtable]$f) {
    $hashes = [object[]]$(if ($null -eq $f.Hashes) { @() } else { foreach ($h in $f.Hashes) { $h } })
    $stats = Get-HashStats $hashes
    $picture = $null
    if ($hashes.Count -gt 0) {
        if ($stats.DistinctLast -gt 1) {
            $picture = 'moving picture'
        } elseif ($null -ne $f.DumpMaxByte -and $f.DumpMaxByte -lt 0x10) {
            $picture = 'no picture (black from frame {0})' -f $stats.LastChangeFrame
        } else {
            $picture = 'static picture (from frame {0})' -f $stats.LastChangeFrame
        }
    }
    $candidate = $false
    if ($f.Flooded) {
        $result = 'log flood ({0:N0} MB)' -f ($f.LogBytes / 1MB); $candidate = $true
    } elseif ($f.TimedOut) {
        $result = 'freeze (at frame {0} of {1})' -f $hashes.Count, $f.Frames; $candidate = $true
    } elseif ($f.Exit -eq 2 -and $f.LoadError) {
        $result = "refused: $($f.LoadError)"
    } elseif ($f.Exit -eq 3) {
        # The run completed; the host found a libretro contract problem (brimir_vkhost exit 3, its 'FAILED:' lines)
        $what = if ($f.HostFailure) { $f.HostFailure } else { 'no vkhost FAILED line' }
        $result = 'host check failed: {0}; {1}' -f $what, $(if ($picture) { $picture } else { 'no frames' })
    } elseif ($f.Exit -ne 0 -or $hashes.Count -eq 0) {
        $result = 'crash (exit {0})' -f (Format-ExitCode $f.Exit); $candidate = $true
    } else {
        $result = $picture
    }
    return @{
        Result = $result; ExceptionCandidate = $candidate; DistinctAll = $stats.DistinctAll
        DistinctLast = $stats.DistinctLast; LastChangeFrame = $stats.LastChangeFrame; DumpMaxByte = $f.DumpMaxByte
    }
}

# Synthetic runs through Get-SweepResult; exit 0 when every case gives the expected text
function Invoke-SelfTest {
    $seq = {
        param([int]$count, [scriptblock]$hashOf)
        $list = New-Object System.Collections.Generic.List[object]
        for ($i = 0; $i -lt $count; $i++) { $list.Add([pscustomobject]@{ Frame = $i; Hash = (& $hashOf $i) }) }
        return , $list
    }
    $moving = & $seq 4800 { param($i) '{0:x16}' -f $i }
    $blackFrom1172 = & $seq 4800 { param($i) if ($i -lt 1172) { '{0:x16}' -f $i } else { 'b' * 16 } }
    $staticFrom2000 = & $seq 4800 { param($i) if ($i -lt 2000) { '{0:x16}' -f $i } else { 'c' * 16 } }
    $neverChanged = & $seq 4800 { param($i) '0' * 16 }
    $stopped = & $seq 2345 { param($i) '{0:x16}' -f $i }
    $base = @{ Flooded = $false; LogBytes = 0; TimedOut = $false; Exit = 0; LoadError = $null; HostFailure = $null; Frames = 4800; DumpMaxByte = 200 }
    $cases = @(
        @{ Name = 'moving'; F = @{ Hashes = $moving }; Want = 'moving picture'; Cand = $false }
        @{ Name = 'black'; F = @{ Hashes = $blackFrom1172; DumpMaxByte = 0 }; Want = 'no picture (black from frame 1172)'; Cand = $false }
        @{ Name = 'black at 0x0F'; F = @{ Hashes = $blackFrom1172; DumpMaxByte = 0x0F }; Want = 'no picture (black from frame 1172)'; Cand = $false }
        @{ Name = 'dark, not black'; F = @{ Hashes = $blackFrom1172; DumpMaxByte = 0x10 }; Want = 'static picture (from frame 1172)'; Cand = $false }
        @{ Name = 'static'; F = @{ Hashes = $staticFrom2000 }; Want = 'static picture (from frame 2000)'; Cand = $false }
        @{ Name = 'static, no dump'; F = @{ Hashes = $staticFrom2000; DumpMaxByte = $null }; Want = 'static picture (from frame 2000)'; Cand = $false }
        @{ Name = 'never changed'; F = @{ Hashes = $neverChanged; DumpMaxByte = 0 }; Want = 'no picture (black from frame 0)'; Cand = $false }
        @{ Name = 'refused'; F = @{ Exit = 2; LoadError = 'x.zip is not a known ST-V game (MAME set)'; Hashes = @() }; Want = 'refused: x.zip is not a known ST-V game (MAME set)'; Cand = $false }
        @{ Name = 'exit 2, no load error'; F = @{ Exit = 2; Hashes = $moving }; Want = 'crash (exit 2)'; Cand = $true }
        @{ Name = 'host check'; F = @{ Exit = 3; HostFailure = 'input_poll called 0 times in a retro_run'; Hashes = $moving }; Want = 'host check failed: input_poll called 0 times in a retro_run; moving picture'; Cand = $false }
        @{ Name = 'host check, black'; F = @{ Exit = 3; HostFailure = 'srm write failed'; Hashes = $blackFrom1172; DumpMaxByte = 0 }; Want = 'host check failed: srm write failed; no picture (black from frame 1172)'; Cand = $false }
        @{ Name = 'host check, no text'; F = @{ Exit = 3; Hashes = @() }; Want = 'host check failed: no vkhost FAILED line; no frames'; Cand = $false }
        @{ Name = 'access violation'; F = @{ Exit = -1073741819; Hashes = $stopped }; Want = 'crash (exit 0xC0000005)'; Cand = $true }
        @{ Name = 'exit 0, no frames'; F = @{ Hashes = @() }; Want = 'crash (exit 0)'; Cand = $true }
        @{ Name = 'freeze'; F = @{ TimedOut = $true; Exit = $null; Hashes = $stopped }; Want = 'freeze (at frame 2345 of 4800)'; Cand = $true }
        @{ Name = 'flood'; F = @{ Flooded = $true; LogBytes = 70MB; Exit = $null; Hashes = $stopped }; Want = 'log flood (70 MB)'; Cand = $true }
    )
    $failed = 0
    foreach ($case in $cases) {
        $f = $base.Clone()
        foreach ($k in $case.F.Keys) { $f[$k] = $case.F[$k] }
        $got = Get-SweepResult $f
        $ok = $got.Result -eq $case.Want -and $got.ExceptionCandidate -eq $case.Cand
        if (-not $ok) { $failed++ }
        Write-Host ('{0}  {1,-22} {2}{3}' -f $(if ($ok) { 'PASS' } else { 'FAIL' }), $case.Name, $got.Result,
            $(if ($ok) { '' } else { "   (want '$($case.Want)', candidate $($case.Cand))" }))
    }
    $s = Get-HashStats $blackFrom1172
    $statsOk = $s.DistinctAll -eq 1173 -and $s.DistinctLast -eq 1 -and $s.LastChangeFrame -eq 1172
    if (-not $statsOk) { $failed++ }
    Write-Host ('{0}  {1,-22} distinct all {2}, last {3}, last change {4}' -f $(if ($statsOk) { 'PASS' } else { 'FAIL' }),
        'stats', $s.DistinctAll, $s.DistinctLast, $s.LastChangeFrame)
    $pinDate = Get-MamePinDate
    $pinOk = $pinDate -match '^\d{4}-\d{2}-\d{2}$'
    if (-not $pinOk) { $failed++ }
    Write-Host ('{0}  {1,-22} {2}' -f $(if ($pinOk) { 'PASS' } else { 'FAIL' }), 'MAME pin date', $pinDate)
    Write-Host ('self-test: {0} of {1} failed' -f $failed, ($cases.Count + 2))
    return ($failed -eq 0)
}

function Invoke-Zip([System.IO.FileInfo]$zip, [string]$zipOut) {
    $logPath = Join-Path $zipOut 'run.log'
    $errPath = Join-Path $zipOut 'run.err'

    $work = Join-Path $ScratchWork 'work'
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
    $systemDir = Join-Path $work 'system'
    $saveDir = Join-Path $work 'save'
    Copy-Item -LiteralPath (Join-Path $ScratchWork 'system') -Destination $systemDir -Recurse
    New-Item -ItemType Directory -Force -Path $saveDir | Out-Null

    $hostArgs = @('--system-dir', "`"$systemDir`"", '--save-dir', "`"$saveDir`"", '--game', "`"$($zip.FullName)`"",
        '--warmup', 0, '--frames', $Frames, '--hash', '--dump-dir', "`"$zipOut`"", '--dump-frame', ($Frames - 1))
    foreach ($p in $Presses) { $hostArgs += @('--press', $p[0], $p[1], $PressHold) }

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process -FilePath $VkHost -ArgumentList $hostArgs -NoNewWindow -PassThru `
        -RedirectStandardOutput $logPath -RedirectStandardError $errPath
    $null = $p.Handle   # keeps the exit code available after exit
    $timedOut = $false; $flooded = $false; $logReached = 0
    $deadline = $TimeoutMinutes * 60 * 1000
    $floodMax = [int64]$LogFloodMB * 1MB
    while (-not $p.WaitForExit(1000)) {
        $logReached = (Get-LogBytes $logPath) + (Get-LogBytes $errPath)
        if ($logReached -gt $floodMax) { $flooded = $true; break }
        if ($sw.ElapsedMilliseconds -ge $deadline) { $timedOut = $true; break }
    }
    if ($timedOut -or $flooded) {
        & taskkill.exe /PID $p.Id /T /F *> $null
        $null = $p.WaitForExit(30000)
        if ($flooded) { $logReached = (Get-LogBytes $logPath) + (Get-LogBytes $errPath) }
    }
    $sw.Stop()
    $exit = if ($timedOut -or $flooded) { $null } else { $p.ExitCode }
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue

    # Read before the logs are cut
    $hashes = New-Object System.Collections.Generic.List[object]
    if (Test-Path -LiteralPath $logPath) {
        foreach ($line in [System.IO.File]::ReadLines($logPath)) {
            if ($line -match '^frame (\d+) (\d+)x(\d+) ([0-9a-f]{16})$') {
                $hashes.Add([pscustomobject]@{ Frame = [int]$Matches[1]; Hash = $Matches[4] })
            }
        }
    }
    $loadError = $null; $set = $null; $title = $null; $notice = $null; $messages = $null; $hostFailure = $null
    if (Test-Path -LiteralPath $errPath) {
        foreach ($line in [System.IO.File]::ReadLines($errPath)) {
            if ($null -eq $loadError -and $line -match 'Failed to load game: (.*)$') { $loadError = $Matches[1].Trim() }
            elseif ($null -eq $hostFailure -and $line -match '^vkhost: FAILED: (.*)$') { $hostFailure = $Matches[1].Trim() }
            elseif ($null -eq $set -and $line -match '^\[core \w+\] (?:\[Brimir\] )?ST-V game (\S+) \((.*)\), BIOS ') {
                $set = $Matches[1]; $title = $Matches[2]
            } elseif ($null -eq $notice -and $line -match '^vkhost: message \(\d+ frames\): (Untested ST-V game: .*)$') {
                $notice = $Matches[1].Trim()
            } elseif ($null -eq $messages -and $line -match '^vkhost: messages: (\d+)') {
                # Printed once per core instance; the sweep runs one, so the first line is the one
                $messages = [int]$Matches[1]
            }
        }
    }
    Limit-LogSize $logPath
    Limit-LogSize $errPath

    $dumpName = 'frame_{0:D5}.ppm' -f ($Frames - 1)
    $dumpPath = Join-Path $zipOut $dumpName
    $c = Get-SweepResult @{
        Flooded = $flooded; LogBytes = $logReached; TimedOut = $timedOut; Exit = $exit; LoadError = $loadError
        HostFailure = $hostFailure; Hashes = $hashes; Frames = $Frames
        DumpMaxByte = $(if ($hashes.Count -gt 0) { Get-PpmMaxByte $dumpPath } else { $null })
    }

    return [ordered]@{
        zip                 = $zip.Name
        set                 = $set
        title               = $title
        result              = $c.Result
        notice              = $notice
        load_error          = $loadError
        host_failure        = $hostFailure
        exit_code           = $exit
        frames_hashed       = $hashes.Count
        distinct_hashes_all = $c.DistinctAll
        distinct_hashes_last = $c.DistinctLast
        last_change_frame   = $c.LastChangeFrame
        window              = $Window
        dump                = $(if (Test-Path -LiteralPath $dumpPath) { $dumpName } else { $null })
        dump_max_byte       = $c.DumpMaxByte
        messages            = $messages
        exception_candidate = $c.ExceptionCandidate
        wall_seconds        = [math]::Round($sw.Elapsed.TotalSeconds, 1)
        log_bytes_reached   = $(if ($flooded) { $logReached } else { $null })
        params              = [ordered]@{ frames = $Frames; presses = '1800 select, 1920 start, 3000 select, 3120 start (5 frames each)'; vkhost = $VkHost }
    }
}

function Get-RowKey($r) {
    if ($r.set) { return $r.set } else { return $r.zip }
}

function Format-Cell([string]$text) {
    if (-not $text) { return '' }
    return ($text -replace '\|', '\|')
}

# The date of the pinned MAME commit, from vendor/mame/README.md ("- Commit: `<sha>` (yyyy-MM-dd, ..."); $null if absent
function Get-MamePinDate {
    $readme = Join-Path $repo 'vendor\mame\README.md'
    if (-not (Test-Path -LiteralPath $readme)) { return $null }
    $m = [regex]::Match((Get-Content -LiteralPath $readme -Raw), '(?m)^- Commit: `[0-9a-f]+` \((\d{4}-\d{2}-\d{2})')
    if ($m.Success) { return $m.Groups[1].Value } else { return $null }
}

function Build-Reports {
    $results = @()
    foreach ($d in Get-ChildItem -LiteralPath $OutDir -Directory) {
        $r = Read-JsonFile (Join-Path $d.FullName 'result.json')
        if ($r) { $results += $r }
    }
    $results = @($results | Sort-Object { (Get-RowKey $_).ToLowerInvariant() })
    ConvertTo-Json -InputObject $results -Depth 6 | Set-Content -LiteralPath (Join-Path $OutDir 'results.json') -Encoding utf8

    $sha = (& git -C $repo rev-parse --short HEAD).Trim()
    $commitFile = Join-Path $repo 'vendor\mame\COMMIT'
    $mame = if (Test-Path -LiteralPath $commitFile) { (Get-Content -LiteralPath $commitFile -TotalCount 1).Trim().Substring(0, 7) } else { '?' }
    $mameDate = Get-MamePinDate
    $pin = if ($mameDate) { "master, $mameDate" } else { 'master' }
    $md = New-Object System.Collections.Generic.List[string]
    $header = ('Sweep of {0:yyyy-MM-dd}: Brimir {1}, MAME stv.cpp at {2} ({5}); {3} zips, {4} frames, ' +
        'coin and Start at 1800/1920 and 3000/3120, software renderer.') -f $runDate, $sha, $mame, $results.Count, $Frames, $pin
    $md.Add($header)
    $md.Add('')
    $md.Add('| MAME set | Title | Result | Notice |')
    $md.Add('|---|---|---|---|')
    foreach ($r in $results) {
        $md.Add(('| `{0}` | {1} | {2} | {3} |' -f (Get-RowKey $r), (Format-Cell $r.title), (Format-Cell $r.result),
                (Format-Cell $r.notice)))
    }
    Set-Content -LiteralPath (Join-Path $OutDir 'stv_sweep.md') -Value ($md -join "`n") -Encoding utf8
    return $results
}

# ---------------------------------------------------------------------------------------------------------------------

if ($SelfTest) { exit $(if (Invoke-SelfTest) { 0 } else { 1 }) }

if (-not (Test-Path -LiteralPath $VkHost)) { throw "brimir_vkhost not found: $VkHost (build target brimir_vkhost)" }
if (-not (Test-Path -LiteralPath $RomDir)) { throw "ROM folder not found: $RomDir" }
Remove-ScratchWork   # refuses a -Scratch that is not ours before anything else is touched
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$script:LogFile = Join-Path $OutDir 'sweep.log'
# A test build has the developer log on; a game that logs a lot then crawls
$cache = Join-Path (Split-Path -Parent (Split-Path -Parent $VkHost)) 'CMakeCache.txt'
if ((Test-Path -LiteralPath $cache) -and (Select-String -LiteralPath $cache -Pattern '^Brimir_ENABLE_DEVLOG:BOOL=ON' -Quiet)) {
    Write-Warning "$VkHost comes from a build with the developer log on (Brimir_ENABLE_DEVLOG=ON in its CMakeCache.txt): a game that logs a lot will run very slowly. Use a build without tests (see COMPATIBILITY.md, How to reproduce)."
}
$doneMarker = Join-Path $OutDir 'sweep.done'
Remove-Item -LiteralPath $doneMarker -ErrorAction SilentlyContinue

$zips = @(Get-ChildItem -LiteralPath $RomDir -Filter '*.zip' -File | Sort-Object Name)
if ($Only) {
    # 'pwsh tools\stv_sweep.ps1 -Only a,b' passes one string "a,b" (no array parsing with -File)
    $Only = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    $zips = @($zips | Where-Object {
            $base = $_.BaseName
            @($Only | Where-Object { $base -like $_ }).Count -gt 0
        })
}
if ($zips.Count -eq 0) { throw "no zips selected in $RomDir" }

# Scratch system directory: copies only (BiosDir stays untouched)
$template = Join-Path $ScratchWork 'system'
New-Item -ItemType Directory -Force -Path $template | Out-Null
Set-Content -LiteralPath (Join-Path $ScratchWork $ScratchMarker) -Value 'created by tools/stv_sweep.ps1; the script deletes this folder when the run ends' -Encoding ascii
$copied = @()
foreach ($f in Get-ChildItem -LiteralPath $BiosDir -File) {
    if ($BiosNames -contains $f.Name.ToLowerInvariant()) { Copy-Item -LiteralPath $f.FullName -Destination $template; $copied += $f.Name }
}
if ($copied.Count -eq 0) { Write-Log "no ST-V BIOS file in ${BiosDir}: every game will be refused" }
Write-Log ("scratch system dir {0}: {1}" -f $template, ($copied -join ', '))
Write-Log ("sweep: {0} zips, {1} frames, timeout {2} min, host {3}" -f $zips.Count, $Frames, $TimeoutMinutes, $VkHost)

$total = [System.Diagnostics.Stopwatch]::StartNew()
$i = 0
foreach ($zip in $zips) {
    $i++
    $zipOut = Join-Path $OutDir (Get-Slug $zip.BaseName)
    if (Test-Path -LiteralPath $zipOut) { Remove-Item -LiteralPath $zipOut -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $zipOut | Out-Null

    Write-Log ("[{0}/{1}] {2}" -f $i, $zips.Count, $zip.Name)
    try {
        $r = Invoke-Zip $zip $zipOut
    } catch {
        $r = [ordered]@{ zip = $zip.Name; set = $null; title = $null; result = 'crash (exit none)'; notice = $null
            exception_candidate = $true; driver_error = $_.Exception.Message }
    }
    $r | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $zipOut 'result.json') -Encoding utf8
    $name = if ($r.set) { "$($r.set) ($($r.title))" } else { $zip.Name }
    Write-Log ("    -> {0}: {1}{2}  ({3} s)" -f $name, $r.result, $(if ($r.notice) { " [notice]" } else { '' }), $r.wall_seconds)
}
$total.Stop()

$results = Build-Reports
if (-not $KeepScratch) {
    try { Remove-ScratchWork } catch { Write-Log ("scratch not removed: " + $_.Exception.Message) }
}
$candidates = @($results | Where-Object { $_.exception_candidate } | ForEach-Object { Get-RowKey $_ })
if ($candidates.Count) { Write-Log ("exceptions-list candidates (freeze, log flood, crash): " + ($candidates -join ', ')) }
$line = "done: {0} zips in {1:N1} min; {2} rows in stv_sweep.md" -f $zips.Count, $total.Elapsed.TotalMinutes, $results.Count
Write-Log $line
Set-Content -LiteralPath $doneMarker -Value $line -Encoding utf8
