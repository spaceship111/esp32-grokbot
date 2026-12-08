# COM6 is the fallback serial port. Override with POCKET_COM.
$port = if ($env:POCKET_COM) { $env:POCKET_COM } else { 'COM6' }
$p = New-Object System.IO.Ports.SerialPort $port,115200
$p.ReadTimeout = 1000
$p.DtrEnable = $false
$p.RtsEnable = $false
try { $p.Open() } catch { Write-Output ('OPENFAIL ' + $_.Exception.Message); exit }
$end = (Get-Date).AddSeconds(60)
$sb = ''
while ((Get-Date) -lt $end) { try { $sb += $p.ReadExisting() } catch {}; Start-Sleep -Milliseconds 200 }
$p.Close()
$log = Join-Path $PSScriptRoot 'serial_m19b.log'
Set-Content -Path $log -Value $sb
Write-Output ('BYTES ' + $sb.Length)
$sb -split "`n" | Select-String -Pattern 'wl=|NET|join|ssid|SSID|rssi|IP|heapI|-9984|X509|esp-sha|Failed|connect|reason|scan' | Select-Object -First 60 | ForEach-Object { $_.Line }
