<#
.SYNOPSIS
  Talk to the Ultraboost card's USB debug console (firmware/src/console.c).

.DESCRIPTION
  Finds the card's USB serial port (Raspberry Pi VID 2E8A), runs console commands and prints
  their answers. No arguments: an interactive session (type commands, 'exit' to leave).

  ubcon.ps1 info pins            run commands, one after another
  ubcon.ps1 -Monitor 10          print whatever the card says for 10 seconds (start-up faults)
  ubcon.ps1 -Flash build.uf2     restart the card into BOOTSEL and copy the firmware on
  ubcon.ps1 -List                list the serial ports and the RP2350 drive, if any

  Works in PowerShell 7 and in Windows PowerShell 5.1; nothing to install.
#>
[CmdletBinding(PositionalBinding = $false)]     # every bare word is a command, never -Port
param(
    [Parameter(ValueFromRemainingArguments = $true)] [string[]] $Commands,
    [string] $Port,                 # COMn; found by itself when not given
    [int] $Timeout = 15,            # seconds to wait for a command's answer
    [int] $Monitor = 0,             # seconds to just listen
    [string] $Flash,                # a .uf2 to put on
    [switch] $List
)
$ErrorActionPreference = 'Stop'

function Find-CardPort {
    $devs = Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_2E8A*' -and $_.Name -match '\((COM\d+)\)' }
    foreach ($d in $devs) { if ($d.Name -match '\((COM\d+)\)') { return $Matches[1] } }
    return $null
}

function Find-BootDrive {
    Get-CimInstance Win32_LogicalDisk | Where-Object { $_.VolumeName -eq 'RP2350' } | Select-Object -First 1 -ExpandProperty DeviceID
}

function Open-Card([string] $name) {
    if (-not $name) { $name = Find-CardPort }
    if (-not $name) { throw "No Ultraboost card on USB (no serial port with VID 2E8A). Is the firmware running? A crashed card: hold BOOTSEL, press RUN, then use -Flash." }
    $sp = New-Object System.IO.Ports.SerialPort $name, 115200   # (not 1200: that baud rate means 'go to BOOTSEL')
    $sp.DtrEnable = $true           # the firmware sees the console as connected only with DTR
    $sp.RtsEnable = $true
    $sp.ReadTimeout = 200
    $sp.NewLine = "`n"
    $sp.Open()
    return $sp
}

# Read until the prompt ("\n> ") comes, or the time runs out. Returns the text before it.
function Read-Answer($sp, [int] $seconds) {
    $buf = New-Object System.Text.StringBuilder
    $end = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $end) {
        $s = $sp.ReadExisting()
        if ($s) {
            [void]$buf.Append($s)
            $t = $buf.ToString()
            if ($t.EndsWith("`n> ") -or $t.EndsWith("`r`n> ")) { return $t.Substring(0, $t.Length - 2) }
        } else { Start-Sleep -Milliseconds 20 }
    }
    $t = $buf.ToString()
    return $t + "`n(no prompt after $seconds s: the card may be stuck. Try -Monitor, or BOOTSEL + -Flash)"
}

function Invoke-Command1($sp, [string] $cmd) {
    $sp.Write("$cmd`r")
    $ans = Read-Answer $sp $Timeout
    $lines = $ans -split "`r?`n"
    if ($lines.Count -and $lines[0].Trim() -eq $cmd.Trim()) { $lines = $lines[1..($lines.Count - 1)] }   # the echo
    ($lines -join "`n").TrimEnd()
}

if ($List) {
    Get-CimInstance Win32_PnPEntity | Where-Object { $_.Name -match '\(COM\d+\)' } | ForEach-Object { "{0}  {1}" -f $_.Name, $_.PNPDeviceID }
    $d = Find-BootDrive; if ($d) { "RP2350 BOOTSEL drive: $d" } else { "No RP2350 BOOTSEL drive" }
    return
}

if ($Flash) {
    if (-not (Test-Path $Flash)) { throw "No such file: $Flash" }
    $drive = Find-BootDrive
    if (-not $drive) {
        $sp = Open-Card $Port
        try { $sp.Write("boot`r") } finally { Start-Sleep -Milliseconds 300; $sp.Close() }
        $end = (Get-Date).AddSeconds(15)
        while (-not $drive -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 300; $drive = Find-BootDrive }
        if (-not $drive) { throw "The RP2350 drive did not come up. Hold BOOTSEL, press RUN, and run -Flash again." }
    }
    Copy-Item $Flash "$drive\"
    "Copied $Flash to $drive. The card restarts into the new firmware."
    $end = (Get-Date).AddSeconds(15)
    while (-not (Find-CardPort) -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 300 }
    if (Find-CardPort) { "The console is back on $(Find-CardPort)." } else { "No console after 15 s: run -Monitor to see what it says." }
    return
}

$sp = Open-Card $Port
try {
    if ($Monitor -gt 0) {
        $end = (Get-Date).AddSeconds($Monitor)
        while ((Get-Date) -lt $end) { $s = $sp.ReadExisting(); if ($s) { [Console]::Write($s) } else { Start-Sleep -Milliseconds 50 } }
        return
    }
    $hello = Read-Answer $sp 2           # the greeting and the first prompt
    if (-not $hello.Contains('Ultraboost console')) { $sp.Write("`r"); [void](Read-Answer $sp 2) }
    if ($Commands) {
        foreach ($c in $Commands) { "> $c"; Invoke-Command1 $sp $c; "" }
    } else {
        "Ultraboost console on $($sp.PortName). 'help' lists the commands, 'exit' leaves."
        while ($true) {
            $c = Read-Host '>'
            if ($c -in 'exit', 'quit') { break }
            Invoke-Command1 $sp $c
        }
    }
} finally { $sp.Close() }
