<#
.SYNOPSIS
  Carries one Flipper Zero button to the qcel-modes daemon's machine-state input. Windows PowerShell 5.1, nothing to install.

.DESCRIPTION
  Opens the Flipper's USB serial port, runs the Flipper CLI command `input dump`, and reads its button events. While the
  chosen button is held it sends `STATE <OnState>` to QEMU's serial TCP port; when the button is released it sends
  `STATE <OffState>`. The guest's daemon maps the state to a mode through its policy (machine.<state> = "mode").

  Only fixed, validated lines leave this script: `STATE <token>` where the token was checked at start. Nothing the Flipper
  prints is ever forwarded. Whatever does not match the Flipper's `input dump` event format exactly is ignored, lines longer
  than 64 characters are discarded, and at most MaxPerSecond lines are sent per second. The latest wanted state always
  wins, so a release is never lost to the rate limit.

  The Flipper side: `input dump` prints "Press CTRL+C to stop" and then one line per event, "key: <Key> type: <Type>",
  with Key one of Up Down Right Left OK Back and Type one of Press Release Short Long Repeat, each line ending in CR LF
  (flipperzero-firmware, applications/services/input/input_cli.c and targets/f7/furi_hal/furi_hal_resources.c, dev branch).

.EXAMPLE
  [System.IO.Ports.SerialPort]::GetPortNames()
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\flipper-bridge.ps1 -Port COM5

.EXAMPLE
  Without a Flipper: replay a recorded `input dump` transcript into a file.
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\flipper-bridge.ps1 -InputFile dump.txt -OutFile sent.txt
#>
[CmdletBinding()]
param(
    [string]$Port,                          # the Flipper's COM port, for example COM5
    [switch]$List,                          # list the COM ports and stop
    [string]$TcpHost = '127.0.0.1',         # where QEMU's serial TCP port listens (WSL2 forwards its localhost)
    [int]$TcpPort = 15555,
    [ValidateSet('Up', 'Down', 'Right', 'Left', 'OK', 'Back')]
    [string]$StateKey = 'OK',               # the button that means "the machine state is on" while it is held
    [string]$OnState = 'carrying',
    [string]$OffState = 'stopped',
    [ValidateRange(1, 1000)]
    [int]$MaxPerSecond = 5,
    [int]$ConnectSeconds = 120,             # how long to wait for QEMU's port to open
    [string]$InputFile,                     # test: read a recorded transcript instead of the COM port
    [string]$OutFile,                       # test: write the forwarded lines to a file instead of TCP
    [int]$TestChunk = 0,                    # test: feed the transcript this many bytes at a time
    [int]$TestEventDelayMs = 0              # test: pause this long after each event line, as a hand would
)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'

$MaxLine = 64                               # the longest legitimate event line is 24 characters
$EventPattern = '^key: (Up|Down|Right|Left|OK|Back) type: (Press|Release|Short|Long|Repeat)$'
$TokenPattern = '^[a-z0-9_-]{1,31}$'        # what the daemon accepts as a machine state

function Read-FlipperEvent([string]$Line) {
    # Strict: the whole line must be an event line. Returns @{Key; Type}, or $null for anything else.
    if ($Line.Length -gt $MaxLine) { return $null }
    $m = [regex]::Match($Line, $EventPattern)
    if (-not $m.Success) { return $null }
    return @{ Key = $m.Groups[1].Value; Type = $m.Groups[2].Value }
}

# ---- state ----
$script:buf = New-Object System.Text.StringBuilder
$script:discard = $false
$script:desired = $null                     # the state wanted now
$script:sent = $null                        # the state last sent
$script:stamps = New-Object System.Collections.Generic.Queue[long]
$script:clock = [System.Diagnostics.Stopwatch]::StartNew()
$script:sink = $null
$script:ignored = 0
$script:forwarded = 0

function Update-Desired($Evt) {
    if ($Evt.Key -ne $StateKey) { return }
    if ($Evt.Type -eq 'Press') { $script:desired = $OnState }
    elseif ($Evt.Type -eq 'Release') { $script:desired = $OffState }
}

function Send-Pending {
    # Sends the wanted state if it changed and the rate allows. Returns $true when nothing is left to send.
    if ($null -eq $script:desired -or $script:desired -eq $script:sent) { return $true }
    $now = $script:clock.ElapsedMilliseconds
    while ($script:stamps.Count -gt 0 -and ($now - $script:stamps.Peek()) -ge 1000) { [void]$script:stamps.Dequeue() }
    if ($script:stamps.Count -ge $MaxPerSecond) { return $false }
    $line = 'STATE ' + $script:desired
    & $script:sink $line
    $script:stamps.Enqueue($now)
    $script:sent = $script:desired
    $script:forwarded++
    Write-Host ("sent: " + $line)
    return $true
}

function Add-Bytes([byte[]]$Bytes, [int]$Count) {
    for ($i = 0; $i -lt $Count; $i++) {
        $b = $Bytes[$i]
        if ($b -eq 10) {                    # LF ends a line
            if (-not $script:discard) {
                $line = $script:buf.ToString().TrimEnd([char]13)
                $evt = Read-FlipperEvent $line
                if ($null -ne $evt) { Update-Desired $evt; [void](Send-Pending) } elseif ($line.Length -gt 0) { $script:ignored++ }
            }
            [void]$script:buf.Clear()
            $script:discard = $false
        }
        elseif (-not $script:discard) {
            if ($script:buf.Length -ge $MaxLine) { $script:discard = $true; [void]$script:buf.Clear(); $script:ignored++ }
            else { [void]$script:buf.Append([char]$b) }    # bytes become characters one to one: nothing is decoded or executed
        }
    }
}

# ---- arguments ----
if ($List) { [System.IO.Ports.SerialPort]::GetPortNames(); return }
if ($OnState -notmatch $TokenPattern -or $OffState -notmatch $TokenPattern) { throw "OnState and OffState must be 1 to 31 characters from a-z 0-9 _ -" }
if ($OnState -eq $OffState) { throw 'OnState and OffState must differ' }
if (-not $InputFile -and -not $Port) { throw 'give -Port COMn (list them with -List), or -InputFile for a recorded transcript' }
if ($Port -and $Port -notmatch '^COM[0-9]{1,3}$') { throw 'Port must look like COM5' }

# ---- where the lines go ----
$tcp = $null
function Open-Tcp {
    $deadline = [DateTime]::UtcNow.AddSeconds($ConnectSeconds)
    while ($true) {
        try {
            $c = New-Object System.Net.Sockets.TcpClient
            $c.Connect($TcpHost, $TcpPort)
            return $c
        } catch {
            if ([DateTime]::UtcNow -gt $deadline) { throw "cannot reach QEMU's serial port at ${TcpHost}:${TcpPort}: start the guest first" }
            Start-Sleep -Milliseconds 500
        }
    }
}
if ($OutFile) {
    Set-Content -LiteralPath $OutFile -Value '' -NoNewline
    $script:sink = { param($l) [System.IO.File]::AppendAllText($OutFile, $l + "`n") }
} else {
    Write-Host "connecting to QEMU at ${TcpHost}:${TcpPort} ..."
    $tcp = Open-Tcp
    $script:sink = {
        param($l)
        $bytes = [System.Text.Encoding]::ASCII.GetBytes($l + "`n")
        try { $tcp.GetStream().Write($bytes, 0, $bytes.Length) }
        catch { $script:tcp = Open-Tcp; $tcp = $script:tcp; $tcp.GetStream().Write($bytes, 0, $bytes.Length) }
    }
}

# Start from a known state: whatever an earlier run left on is cleared.
$script:desired = $OffState
[void](Send-Pending)

try {
    if ($InputFile) {
        $all = [System.IO.File]::ReadAllBytes($InputFile)
        if ($TestEventDelayMs -gt 0) {
            # line by line, pausing after each event so a held button is held for a while
            $text = [System.Text.Encoding]::ASCII.GetString($all)
            foreach ($l in ($text -split "`n")) {
                $lb = [System.Text.Encoding]::ASCII.GetBytes($l + "`n")
                Add-Bytes $lb $lb.Length
                if ($null -ne (Read-FlipperEvent $l.TrimEnd([char]13))) { Start-Sleep -Milliseconds $TestEventDelayMs }
            }
            $all = New-Object byte[] 0
        }
        $step = if ($TestChunk -gt 0) { $TestChunk } else { [Math]::Max($all.Length, 1) }
        for ($o = 0; $o -lt $all.Length; $o += $step) {
            $n = [Math]::Min($step, $all.Length - $o)
            $chunk = New-Object byte[] $n
            [Array]::Copy($all, $o, $chunk, 0, $n)
            Add-Bytes $chunk $n
        }
        while (-not (Send-Pending)) { Start-Sleep -Milliseconds 50 }    # let the rate limit drain, the last state wins
    }
    else {
        $sp = New-Object System.IO.Ports.SerialPort $Port, 115200, ([System.IO.Ports.Parity]::None), 8, ([System.IO.Ports.StopBits]::One)
        $sp.DtrEnable = $true               # the Flipper's CLI answers only with DTR raised
        $sp.ReadTimeout = 100
        $sp.Open()
        Write-Host "opened $Port; Ctrl+C here stops the bridge and leaves the machine state at '$OffState'"
        $sp.Write("input dump`r")
        $rx = New-Object byte[] 256
        try {
            while ($true) {
                $n = $sp.BytesToRead
                if ($n -gt 0) {
                    if ($n -gt $rx.Length) { $n = $rx.Length }
                    $got = $sp.Read($rx, 0, $n)
                    Add-Bytes $rx $got
                } else { Start-Sleep -Milliseconds 20 }
                [void](Send-Pending)
            }
        }
        finally {
            try { $sp.Write([byte[]](3), 0, 1) } catch { }      # CTRL+C ends `input dump` on the Flipper
            try { $sp.Close() } catch { }
        }
    }
}
finally {
    # Leave the machine state off, whatever ended the run.
    try {
        $script:desired = $OffState
        $tries = 0
        while (-not (Send-Pending) -and $tries -lt 40) { Start-Sleep -Milliseconds 50; $tries++ }
    } catch { }
    if ($tcp) { try { $tcp.Close() } catch { } }
    Write-Host ("done: {0} line(s) forwarded, {1} ignored" -f $script:forwarded, $script:ignored)
}
