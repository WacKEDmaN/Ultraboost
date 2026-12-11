<#
.SYNOPSIS
  Checks the wires from the Pico to the CPC's 50-way connector, before the connector goes near a CPC.

.DESCRIPTION
  The Pico on USB, the CPC's end of the wires LOOSE (not plugged into anything). It looks for shorts
  first. Then it names one connector pin at a time: touch that contact with a wire from the Pico's GND.
  Right: a high beep, and the next. Wrong: a low beep, and which wire it really was.

  wiretest.ps1            every signal
  wiretest.ps1 -Stage 1   the first stage only (without /ROMEN and ROMDIS)
  wiretest.ps1 -Say       it speaks the pins too, so you needn't look at the screen
  wiretest.ps1 -Shorts    only look for shorts

  Keys: S skips a pin, B goes back one, Q stops. Pins 2 and 49 (GND) and 27 (+5 V) need a meter.
#>
param([int] $Stage = 2, [switch] $Say, [switch] $Shorts, [string] $Port, [string[]] $Fake)
$ErrorActionPreference = 'Stop'
# the card's order (firmware/src/console.c, signals[]) -> the CPC's pin
$names = 'A0 A1 A2 A3 A4 A5 A6 A7 A8 A9 A10 A11 A12 A13 A14 A15 D0 D1 D2 D3 D4 D5 D6 D7 /ROMEN ROMDIS /IORQ /RD /WR /RESET /INT' -split ' '
$pins = 18,17,16,15,14,13,12,11,10,9,8,7,6,5,4,3,26,25,24,23,22,21,20,19,42,43,31,32,33,41,35
$gp = 29,30,31,0,1,2,3,4,5,6,7,8,9,10,32,33,21,22,23,24,25,26,27,28,11,20,34,35,36,37,38
$voice = $null; if ($Say) { try { $voice = New-Object -ComObject SAPI.SpVoice } catch { } }
function Speak($t) { if ($voice) { [void]$voice.Speak($t, 3) } }      # (at once, over the last one)
function Beep($ok) { try { if ($ok) { [Console]::Beep(1400, 90) } else { [Console]::Beep(300, 300) } } catch { } }
function Label($i) { "CPC pin $($pins[$i])  $($names[$i])  (Pico GP$($gp[$i]))" }
function IndexOf($name) { [array]::IndexOf($names, $name) }

$sp = $null; $script:fakeAt = 0
function Ask([string] $cmd) {                     # the answer's "W ..." lines, without the W
    if ($Fake) { if ($cmd -ne 'wires') { return @('checked') }; $x = $Fake[[Math]::Min($script:fakeAt++, $Fake.Count - 1)]; return @(-join ($names | ForEach-Object { if ($x -split '\+' -contains $_) { '0' } else { '1' } })) }
    $sp.Write("$cmd`r")
    $t = ''; $end = (Get-Date).AddSeconds(3)
    while ((Get-Date) -lt $end) { $t += $sp.ReadExisting(); if ($t.EndsWith("`n> ")) { break }; Start-Sleep -Milliseconds 5 }
    $l = @($t -split "`r?`n" | Where-Object { $_ -match '^W ' } | ForEach-Object { $_.Substring(2).Trim() })
    if (-not $l.Count) { throw "The card didn't answer '$cmd'. Is the new firmware on it?" }
    return $l
}
function Find-Shorts {
    $bad = 0
    foreach ($l in (Ask 'wires 1')) {
        $w = $l -split ' '
        switch ($w[0]) {
            'refused:' { Write-Host "  Not tested. $($l.Substring(9))" -ForegroundColor Red; Write-Host '  Unplug the connector from the CPC first.'; $bad = -1 }
            'gnd'   { $bad++; Write-Host "  JOINED TO GND:  $(Label (IndexOf $w[1]))" -ForegroundColor Red }
            'high'  { $bad++; Write-Host "  JOINED TO +V:   $(Label (IndexOf $w[1]))" -ForegroundColor Red }
            'short' { $bad++; Write-Host "  SHORT:  $(Label (IndexOf $w[1]))   with   $(Label (IndexOf $w[2]))" -ForegroundColor Red }
        }
        if ($bad -lt 0) { return -1 }
    }
    if (-not $bad) { Write-Host '  No shorts between the signals, or to GND.' -ForegroundColor Green }
    return $bad
}

if (-not $Fake) {
    if (-not $Port) { foreach ($d in (Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_2E8A*' -and $_.Name -match '\(COM\d+\)' })) { if ($d.Name -match '\((COM\d+)\)') { $Port = $Matches[1] } } }
    if (-not $Port) { throw 'No Ultraboost card on USB.' }
    $sp = New-Object System.IO.Ports.SerialPort $Port, 115200
    $sp.DtrEnable = $true; $sp.RtsEnable = $true; $sp.Open()
    Start-Sleep -Milliseconds 500; [void]$sp.ReadExisting(); $sp.Write("`r"); Start-Sleep -Milliseconds 300; [void]$sp.ReadExisting()
}
try {
    Write-Host 'Looking for shorts (the CPC end of the wires must be loose) ...'
    $bad = Find-Shorts
    if ($bad -lt 0 -or $Shorts) { return }
    if ($bad) { Write-Host 'Fix these first, then run it again.'; return }
    # the order of the connector's pins
    $todo = @(0..30 | Where-Object { $Stage -ne 1 -or $names[$_] -notin '/ROMEN', 'ROMDIS' } | Sort-Object { $pins[$_] })
    Write-Host "`nTouch each contact with a wire from the Pico's GND.  S skip   B back   Q stop`n"
    $k = 0; $done = @{}; $shown = -1; $last = ''; $same = 0; $armed = $true
    while ($k -lt $todo.Count) {
        $want = $todo[$k]
        if ($shown -ne $k) { Write-Host ("{0,2} of {1}:  touch {2} " -f ($k + 1), $todo.Count, (Label $want)) -NoNewline; Speak "pin $($pins[$want])"; $shown = $k }
        if (-not $Fake -and [Console]::KeyAvailable) {
            switch ([Console]::ReadKey($true).Key) {
                'S' { Write-Host ' skipped' -ForegroundColor Yellow; $k++; $shown = -1 }
                'B' { Write-Host ''; if ($k) { $k-- }; $shown = -1 }
                'Q' { Write-Host ' stopped'; $k = 999 }
            }
            continue
        }
        if ($Fake -and $script:fakeAt -ge $Fake.Count) { break }
        $v = @(Ask 'wires')[0]
        if ($v -eq $last) { $same++ } else { $same = 0; $last = $v }
        $low = @(0..30 | Where-Object { $v[$_] -eq '0' })
        if (-not $low.Count) { if ($same -ge 1) { $armed = $true }; continue }
        if (-not $armed -or $same -lt 2) { continue }        # (steady for three looks, and let go since the last)
        $armed = $false
        if ($low.Count -gt 1) { Beep $false; Write-Host "`n      several at once: $(($low | ForEach-Object { $names[$_] }) -join ', ') (touching two contacts, or a short?)" -ForegroundColor Yellow; $shown = -1 }
        elseif ($low[0] -eq $want) { Beep $true; Write-Host ' OK' -ForegroundColor Green; $done[$want] = 1; $k++ }
        else { Beep $false; Speak 'wrong'; Write-Host "`n      that is $(Label $low[0])" -ForegroundColor Red; $shown = -1 }
    }
    $missing = @($todo | Where-Object { -not $done[$_] })
    Write-Host ''
    if ($missing.Count) { Write-Host "Not confirmed: $(($missing | ForEach-Object { Label $_ }) -join '; ')" -ForegroundColor Yellow }
    else { Write-Host "All $($todo.Count) signals reach the right pin." -ForegroundColor Green; Speak 'all correct' }
    Write-Host 'With a meter: pins 2 and 49 to GND; pin 27 to VBUS through the diode (stripe at VBUS), and not to GND.'
} finally { if ($sp) { try { [void](Ask 'wires 0') } catch { }; $sp.Close() } }
