# ubstream.ps1: run one console command on the card and stream all it prints to a file (long benches:
# ubcon.ps1 loses the end when the output is long). Example: ubstream.ps1 -Cmd bench -Seconds 600 -Out bench.txt
param([string] $Cmd = "bench", [int] $Seconds = 400, [string] $Out = "ubstream.txt")
$dev = Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_2E8A*' -and $_.Name -match '\((COM\d+)\)' } | Select-Object -First 1
$null = $dev.Name -match '\((COM\d+)\)'; $name = $Matches[1]
$sp = New-Object System.IO.Ports.SerialPort $name, 115200
$sp.DtrEnable = $true; $sp.RtsEnable = $true; $sp.ReadTimeout = 200
$sp.Open()
Set-Content -Path $Out -Value "" -Encoding ascii
$sp.Write("`r")
Start-Sleep -Milliseconds 300
$null = $sp.ReadExisting()
$sp.Write("$Cmd`r")
$end = (Get-Date).AddSeconds($Seconds)
try {
    while ((Get-Date) -lt $end) {
        $s = $sp.ReadExisting()
        if ($s) { Add-Content -Path $Out -Value $s -NoNewline -Encoding ascii; if ($s.Contains("B end") -or $s.Contains("`n> ")) { if ((Get-Content $Out -Raw) -match "B end|P end") { break } } }
        else { Start-Sleep -Milliseconds 50 }
    }
} catch { Add-Content -Path $Out -Value "`n[port closed: $_]" -Encoding ascii }
try { $sp.Close() } catch {}
