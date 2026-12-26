param([string]$Mode = '1', [string]$Out = '')
$bin = 'E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin'
$exe = Join-Path $bin 'ModOrganizer.exe'
$log = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
$env:MO2_RUST_REFRESHER = $Mode
$env:MO2_REFRESH_TEST_MS = '3500'
$p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
Start-Sleep -Seconds 17
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 500
if ($Out -and (Test-Path -LiteralPath $log)) { Copy-Item -LiteralPath $log -Destination $Out -Force }
$r = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $r) {
  Select-String -LiteralPath $r -Pattern 'DirectoryRefresher::refresh\(\)|rust refresher: 18|refresher saw|hook' | ForEach-Object { $_.Line }
}
