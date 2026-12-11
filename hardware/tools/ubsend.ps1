<#
.SYNOPSIS
  Put a file into the Ultraboost card's memory over its USB console ("wr" lines), then optionally
  run one console command and keep everything it prints.

  ubsend.ps1 -File stream.bin -Address 0x700000 -Then "replay 700000 <length>" -Out replay.txt
  (the length is filled in when -Then contains <length>)
#>
param(
    [Parameter(Mandatory = $true)] [string] $File,
    [int] $Address = 0x700000,
    [string] $Then = "",
    [string] $Out = "ubsend.txt",
    [int] $Seconds = 300
)
$ErrorActionPreference = 'Stop'
$dev = Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_2E8A*' -and $_.Name -match '\((COM\d+)\)' } | Select-Object -First 1
if (-not $dev) { throw "No Ultraboost card on USB" }
$null = $dev.Name -match '\((COM\d+)\)'
$sp = New-Object System.IO.Ports.SerialPort $Matches[1], 115200
$sp.DtrEnable = $true; $sp.RtsEnable = $true; $sp.ReadTimeout = 200
$sp.Open()
function Wait-Prompt([int] $ms) {
    $sb = New-Object System.Text.StringBuilder
    $end = (Get-Date).AddMilliseconds($ms)
    while ((Get-Date) -lt $end) {
        $s = $sp.ReadExisting()
        if ($s) { [void]$sb.Append($s); if ($sb.ToString().EndsWith("> ")) { return $sb.ToString() } } else { Start-Sleep -Milliseconds 2 }
    }
    return $sb.ToString()
}
$sp.Write("`r"); $null = Wait-Prompt 1000
$bytes = [System.IO.File]::ReadAllBytes($File)
$per = 70
for ($i = 0; $i -lt $bytes.Length; $i += $per) {
    $n = [Math]::Min($per, $bytes.Length - $i)
    $hex = -join ($bytes[$i..($i + $n - 1)] | ForEach-Object { $_.ToString("X2") })
    $sp.Write(("wr {0:X} {1}`r" -f ($Address + $i), $hex))
    $r = Wait-Prompt 3000
    if ($r -notmatch "ok $n") { throw "wr at $i failed: $r" }
}
"sent $($bytes.Length) bytes to card memory 0x{0:X}" -f $Address
if ($Then) {
    $cmd = $Then.Replace("<length>", "$($bytes.Length)")
    Set-Content -Path $Out -Value "" -Encoding ascii
    $sp.Write("$cmd`r")
    $end = (Get-Date).AddSeconds($Seconds)
    $all = ""
    while ((Get-Date) -lt $end) {
        $s = $sp.ReadExisting()
        if ($s) { Add-Content -Path $Out -Value $s -NoNewline -Encoding ascii; $all += $s; if ($all -match "R end|`n> $") { if ($all -match "R end") { break } } }
        else { Start-Sleep -Milliseconds 20 }
    }
    Start-Sleep -Milliseconds 300
    Add-Content -Path $Out -Value $sp.ReadExisting() -NoNewline -Encoding ascii
    "output in $Out"
}
$sp.Close()
