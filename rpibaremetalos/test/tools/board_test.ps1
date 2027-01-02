# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

<#
.SYNOPSIS
    Runs the command line's tests on a real board over its serial console, and checks what they print.

.DESCRIPTION
    Works in Windows PowerShell 5.1 and PowerShell 7.  Close PuTTY or any other terminal on the port first.  Start the script
    with the board at its prompt, or before powering it on to have the boot log too.

    It writes two files in the current folder: a report, which is also put on the clipboard, and a log of all output.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File board_test.ps1 -Port COM3
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File board_test.ps1 -Port COM3 -Ssid MyNetwork -WifiPeer 192.168.0.50 -Reboot
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File board_test.ps1 -Port COM3 -Run "list tasks; test drivers"
#>
param(
    [string]$Port,
    [int]$Baud = 115200,
    [string]$Run,           # these commands, separated by semicolons, and not the tests
    [string]$Ssid,          # joins this network for the WiFi test; the password is asked for, and is in neither file
    [string]$WifiPeer,      # an address for `test wifi`
    [switch]$Reboot,        # ends with `reboot`
    [switch]$Halt,          # ends with `halt`, then types a command, which must not run
    [string]$OutFile        # the report
)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'

$QUIET_MS = 400             # a command has ended once its prompt is there and nothing has come for this long
$BOOT_SECONDS = 180
$LONG_OUTPUT_LINES = 60     # the report has only the ends of a longer output that passed

$ports = @([System.IO.Ports.SerialPort]::GetPortNames() | Sort-Object -Unique)

if (-not $Port) {
    Write-Host "Name the board's port, such as -Port COM3.  This computer has: $($ports -join ', ')"
    exit 2
}

if (-not $OutFile) { $OutFile = 'board_test_{0:yyyyMMdd_HHmmss}.txt' -f (Get-Date) }

$OutFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
$logFile = Join-Path ([System.IO.Path]::GetDirectoryName($OutFile)) ([System.IO.Path]::GetFileNameWithoutExtension($OutFile) + '_full.txt')
$password = ''

if ($Ssid) {
    $secure = Read-Host "Password of '$Ssid' (just Enter if it has none)" -AsSecureString
    $password = (New-Object System.Management.Automation.PSCredential('x', $secure)).GetNetworkCredential().Password
}

$script:received = New-Object System.Text.StringBuilder
$script:results = New-Object System.Collections.ArrayList
$script:stopped = $false

$serial = New-Object System.IO.Ports.SerialPort($Port, $Baud, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
$serial.Handshake = [System.IO.Ports.Handshake]::None
$serial.Encoding = [System.Text.Encoding]::GetEncoding(28591)
$serial.ReadBufferSize = 262144
$serial.WriteTimeout = 5000

function Read-Board {
    $text = $serial.ReadExisting()

    if ($text.Length -eq 0) { return $false }

    [void]$script:received.Append($text)
    return $true
}

# In small pieces, as the board's UART holds 16 characters

function Send-Board([string]$Text) {
    for ($at = 0; $at -lt $Text.Length; $at += 8) {
        $serial.Write($Text.Substring($at, [Math]::Min(8, $Text.Length - $at)))
        Start-Sleep -Milliseconds 10
    }
}

function Wait-Quiet([int]$Milliseconds) {
    $quiet = [System.Diagnostics.Stopwatch]::StartNew()

    while ($quiet.ElapsedMilliseconds -lt $Milliseconds) {
        if (Read-Board) { $quiet.Restart() }
        Start-Sleep -Milliseconds 10
    }
}

# True once the board has given this many prompts.  'Ahead' is typed as soon as 'After' appears.

function Wait-Prompt([double]$Seconds, [int]$Prompts = 1, [string]$After = '', [string]$Ahead = '') {
    $total = [System.Diagnostics.Stopwatch]::StartNew()
    $quiet = [System.Diagnostics.Stopwatch]::StartNew()
    $looked = $false

    while ($total.Elapsed.TotalSeconds -lt $Seconds) {
        if (Read-Board) {
            $quiet.Restart()
            $looked = $false

            if ($Ahead -and $script:received.ToString().Contains($After)) {
                Send-Board $Ahead
                $Ahead = ''
            }
        }
        elseif (-not $looked -and ($quiet.ElapsedMilliseconds -ge $QUIET_MS)) {
            $looked = $true

            if ([regex]::Matches($script:received.ToString(), '(^|\n)> ').Count -ge $Prompts) { return $true }
        }

        Start-Sleep -Milliseconds 10
    }

    return $false
}

function Get-CleanText([string]$Text) {
    $clean = $Text -replace "`r", '' -replace "$([char]27)\[[0-9;?]*[A-Za-z]", '' -replace '[\x00-\x08\x0b-\x1f\x7f]', ''
    return ($clean -replace '(?m)^> $', '').Trim("`n")
}

function Hide-Password([string]$Text) {
    if ($password) { return $Text.Replace($password, '********') }
    return $Text
}

function Add-Result([string]$Name, [string]$State, [string]$Why, [double]$Seconds, [string]$Text) {
    [void]$script:results.Add((New-Object PSObject -Property @{ Name = $Name; State = $State; Why = $Why; Seconds = $Seconds; Text = $Text }))

    [System.IO.File]::AppendAllText($logFile, ("`r`n===== {0}  [{1}] {2}`r`n{3}`r`n" -f $Name, $State, $Why, ($Text -replace "`n", "`r`n")))

    $color = 'Green'
    if ($State -eq 'FAIL') { $color = 'Red' } elseif ($State -ne 'PASS') { $color = 'Yellow' }
    Write-Host ('{0,-4} {1,7:0.0} s  {2}  {3}' -f $State, $Seconds, $Name, $Why) -ForegroundColor $color
}

# Runs a command and checks its output.  'Expect' and 'Refuse' are regular expressions.  Returns the output.

function Test-Command {
    param([string]$Command, [string[]]$Expect = @(), [string[]]$Refuse = @(), [double]$Seconds = 20, [int]$Prompts = 1,
          [string]$After = '', [string]$Ahead = '', [string]$Name = $Command, [switch]$Secret)

    if ($script:stopped) {
        Add-Result $Name 'SKIP' 'the board had stopped answering' 0 ''
        return ''
    }

    Write-Host "...  $Name" -NoNewline
    Wait-Quiet 100
    [void]$script:received.Clear()

    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    Send-Board "$Command`r"
    $ended = Wait-Prompt $Seconds $Prompts $After $Ahead
    $taken = [Math]::Max(0.0, $watch.Elapsed.TotalSeconds - $(if ($ended) { $QUIET_MS / 1000 } else { 0 }))
    $text = Get-CleanText $script:received.ToString()

    # A log line can split the echoed password, so only the command's own lines are kept

    if ($Secret) { $text = (@($text -split "`n" | Where-Object { $_ -match '^(wifi: |Usage: |Unrecognized token)' }) -join "`n") }

    $text = Hide-Password $text
    $why = @()

    if (-not $ended) { $why += "no prompt within $Seconds s" }
    foreach ($pattern in $Expect) { if ($text -notmatch $pattern) { $why += "missing: $pattern" } }
    foreach ($pattern in ($Refuse + '(?m)^\s*FAIL\b.*')) { if ($text -match $pattern) { $why += "found: $($Matches[0].Trim())" } }

    $state = 'PASS'
    if ($why.Count -ne 0) { $state = 'FAIL' }

    Write-Host "`r" -NoNewline
    Add-Result $Name $state ($why -join '; ') $taken $text

    if (-not $ended) {
        Send-Board "`r"
        if (-not (Wait-Prompt 15)) { $script:stopped = $true }
    }

    return $text
}

function Test-Suite {
    $silent = @('Unable to', 'Incomplete', 'Unrecognized', 'not found')

    [void](Test-Command 'show diagnostics' -Expect 'Board Info:', 'Cores Available: 4')
    [void](Test-Command 'list drivers' -Expect '(?m)^console +running', '(?m)^sd-card +running' -Refuse '(?m)^cli ')
    [void](Test-Command 'list services' -Expect '(?m)^cli +running', '(?m)^filesystem +running' -Refuse '(?m)^sd-card ')
    [void](Test-Command 'list' -Expect 'Incomplete Command')
    [void](Test-Command 'nothing' -Expect 'Unrecognized token: nothing')
    [void](Test-Command 'list tasks' -Expect 'Tasks:', 'Kernel Main Task', 'Kernel CLI')
    [void](Test-Command "lisx$([char]8)t tasks" -Name 'list tasks, corrected with a backspace' -Expect 'Tasks:')
    [void](Test-Command 'list statistics' -Expect 'tasks\.user_faults' -Seconds 60)
    [void](Test-Command 'show devicetree' -Expect 'model = "Raspberry Pi' -Seconds 120)

    $volumes = Test-Command 'list filesystems' -Expect "Filesystem: '"

    if ($volumes -match "Filesystem: '([^']+)'") {
        $volume = $Matches[1]
        $root = "change filesystem `"$volume`""

        [void](Test-Command $root -Expect 'Filesystem changed to')
        $files = Test-Command 'list directory' -Expect 'Directory Listing for /'
        [void](Test-Command 'create directory clitest' -Refuse $silent)
        [void](Test-Command 'create file clitest/a.txt' -Refuse $silent)
        [void](Test-Command 'change directory clitest' -Refuse $silent)
        [void](Test-Command 'rename file a.txt b.txt' -Refuse $silent)
        [void](Test-Command 'list directory' -Name 'list directory, of the new one' -Expect '/clitest', 'b\.txt' -Refuse 'a\.txt')
        [void](Test-Command 'delete file b.txt' -Refuse $silent)
        [void](Test-Command $root -Expect 'Filesystem changed to')
        [void](Test-Command 'delete directory clitest' -Refuse $silent)
        [void](Test-Command 'list directory' -Name 'list directory, once it is deleted' -Expect 'Directory Listing for /' -Refuse 'clitest')

        [void](Test-Command 'hypervisor version' -Expect 'Hypervisor v\d')

        if (($files -match 'hypervisor_v0_2\.bin') -and ($files -match 'hypervisor\.bin')) {
            [void](Test-Command 'hypervisor update /hypervisor_v0_2.bin' -Expect 'Hypervisor updated: now v0\.2' -Seconds 60)
            [void](Test-Command 'hypervisor update /hypervisor.bin' -Expect 'Hypervisor updated: now v0\.1' -Seconds 60)
        }
        else {
            Add-Result 'hypervisor update' 'SKIP' 'hypervisor.bin and hypervisor_v0_2.bin are not both on the card' 0 ''
        }
    }

    [void](Test-Command 'service swap cli' -Expect 'A new command line takes over', 'Command Line Interface' -Seconds 60)
    [void](Test-Command 'service swap filesystem' -Expect "Service 'filesystem' swapped: version" -Seconds 60)
    [void](Test-Command 'list directory services' -Expect 'Directory Listing for /services', 'cli\.svc')

    # What is typed while a kernel command runs waits for it to end

    [void](Test-Command 'test cli' -Expect 'PASS: command line test', "(?s)PASS: command line test.*Filesystem: '" -Seconds 120 -Prompts 2 `
            -After 'test cli: the command line is' -Ahead "list filesystems`r" -Name 'test cli, with list filesystems typed ahead')

    [void](Test-Command 'test hypervisor' -Expect 'PASS: hypervisor test' -Seconds 300)
    [void](Test-Command 'test stage2' -Expect 'PASS: stage2 test' -Seconds 300)
    [void](Test-Command 'test wxn' -Expect 'PASS: wxn test' -Seconds 60)
    [void](Test-Command 'test usertask' -Expect 'PASS: user task test' -Seconds 300)
    [void](Test-Command 'test filesystem' -Expect 'PASS: filesystem test' -Seconds 600)
    [void](Test-Command 'test bootfile' -Expect 'PASS: boot file test' -Seconds 120)
    [void](Test-Command 'test load' -Expect 'PASS: load test' -Seconds 120)
    [void](Test-Command 'test scopes' -Expect 'PASS: scopes test' -Seconds 120)
    [void](Test-Command 'test netclient' -Expect 'PASS: network client test' -Seconds 300)
    [void](Test-Command 'test net' -Expect 'PASS: net test' -Seconds 600)
    [void](Test-Command 'test netservice' -Expect 'PASS: network service test' -Seconds 300)
    [void](Test-Command 'test drivers' -Expect 'PASS: drivers test' -Seconds 600)

    if ($Ssid) {
        [void](Test-Command 'wifi start' -Expect 'wifi: ' -Refuse 'did not answer', 'Usage' -Seconds 90)

        $join = "wifi join `"$Ssid`""
        if ($password) { $join += " `"$password`"" }

        [void](Test-Command $join -Name "wifi join `"$Ssid`"" -Expect 'wifi: joined ' -Seconds 90 -Secret)
    }

    if ($WifiPeer) { [void](Test-Command "test wifi $WifiPeer" -Expect 'PASS: wifi test' -Seconds 600) }

    [void](Test-Command 'list services' -Name 'list services, at the end' -Expect '(?m)^cli +running', '(?m)^filesystem +running', '(?m)^network +running')
}

function Test-Halt {
    Write-Host '...  halt' -NoNewline
    [void]$script:received.Clear()
    Send-Board "halt`r"
    Wait-Quiet 3000

    $halted = Get-CleanText $script:received.ToString()
    [void]$script:received.Clear()
    Send-Board "list tasks`r"
    Wait-Quiet 3000

    $typed = Get-CleanText $script:received.ToString()
    Write-Host "`r" -NoNewline

    if ($typed -match 'Tasks:|Idle Task') { $state = 'FAIL'; $why = 'a command ran after the halt' } else { $state = 'PASS'; $why = 'no command ran after the halt' }

    Add-Result 'halt, then list tasks' $state $why 0 "$halted`n--- after typing list tasks:`n$typed"
}

# The report: what passed and failed first, then every output

function Get-Report {
    $failed = @($script:results | Where-Object { $_.State -eq 'FAIL' }).Count
    $passed = @($script:results | Where-Object { $_.State -eq 'PASS' }).Count
    $skipped = @($script:results | Where-Object { $_.State -eq 'SKIP' }).Count
    $board = 'unknown board'

    foreach ($result in $script:results) { if ($result.Text -match 'RPI Version: *(.+)') { $board = $Matches[1].Trim(); break } }

    $lines = New-Object System.Collections.ArrayList
    [void]$lines.Add("BOARD TEST: $board, $(Get-Date -Format 'yyyy-MM-dd HH:mm'): $passed passed, $failed failed, $skipped skipped")

    foreach ($result in $script:results) { [void]$lines.Add(('{0,-4} {1,7:0.0} s  {2}  {3}' -f $result.State, $result.Seconds, $result.Name, $result.Why)) }

    foreach ($result in $script:results) {
        [void]$lines.Add('')
        [void]$lines.Add("===== $($result.Name)  [$($result.State)]")
        $text = @($result.Text -split "`n")

        if (($result.State -ne 'FAIL') -and ($text.Count -gt $LONG_OUTPUT_LINES)) {
            $half = [int]($LONG_OUTPUT_LINES / 2)
            $middle = @($text[$half..($text.Count - $half - 1)])

            $lines.AddRange(@($text[0..($half - 1)]))
            [void]$lines.Add("[... $($middle.Count) lines, all in the full log; the errors and warnings among them:]")
            $lines.AddRange(@($middle | Where-Object { $_ -cmatch '\b(FAIL|ERROR|WARN|WARNING|FATAL)\b' }))
            [void]$lines.Add('[...]')
            $lines.AddRange(@($text[($text.Count - $half)..($text.Count - 1)]))
        }
        else {
            $lines.AddRange($text)
        }
    }

    return ($lines -join "`r`n") + "`r`n"
}

try { $serial.Open() }
catch {
    Write-Host "Can't open ${Port}: $($_.Exception.GetBaseException().Message)`nIs a terminal still using it?  This computer has: $($ports -join ', ')" -ForegroundColor Red
    exit 2
}

try {
    [System.IO.File]::WriteAllText($logFile, "Board test on $Port, $(Get-Date)`r`n")
    Send-Board "`r"

    if (-not (Wait-Prompt 5)) {
        Write-Host "No prompt on $Port yet: power the board on now (waiting up to $BOOT_SECONDS s)" -ForegroundColor Yellow

        $watch = [System.Diagnostics.Stopwatch]::StartNew()
        $booted = Wait-Prompt $BOOT_SECONDS
        $text = Hide-Password (Get-CleanText $script:received.ToString())

        if ($booted) { Add-Result 'boot' 'PASS' '' $watch.Elapsed.TotalSeconds $text }
        else {
            Add-Result 'boot' 'FAIL' "no prompt within $BOOT_SECONDS s" $watch.Elapsed.TotalSeconds $text
            $script:stopped = $true
        }
    }

    if (-not $script:stopped) {
        if ($Run) { foreach ($command in ($Run -split ';')) { if ($command.Trim()) { [void](Test-Command $command.Trim() -Seconds 600) } } }
        else { Test-Suite }

        if ($Reboot) { [void](Test-Command 'reboot' -Expect 'Command Line Interface' -Seconds $BOOT_SECONDS) }
        if ($Halt -and -not $script:stopped) { Test-Halt }
    }
}
finally {
    $serial.Close()

    $report = Get-Report
    [System.IO.File]::WriteAllText($OutFile, $report)

    $copied = ''
    try { Set-Clipboard -Value $report; $copied = ', and on the clipboard: paste it with Ctrl+V' } catch { }

    Write-Host ''
    Write-Host ($report -split "`r`n")[0]
    Write-Host "Report: $OutFile$copied"
    Write-Host "Full log: $logFile"
}

if (@($script:results | Where-Object { $_.State -eq 'FAIL' }).Count -ne 0) { exit 1 }
