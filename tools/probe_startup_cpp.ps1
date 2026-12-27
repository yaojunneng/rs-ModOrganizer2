$ErrorActionPreference = 'Continue'
$bin = 'E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin'
$log = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_cppprobe_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
$env:MO2_RUST_REFRESHER = '0'
Remove-Item Env:MO2_REFRESH_TEST_MS -ErrorAction SilentlyContinue
$p = Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') -WorkingDirectory $bin -PassThru
Start-Sleep -Seconds 9
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 500
if (Test-Path -LiteralPath $log) {
  Select-String -LiteralPath $log -Pattern 'splash timing|window show timing|showEvent readSettings|showEvent registerAsNXMHandler|MainWindow showEvent|starting Mod Organizer|DirectoryRefresher::refresh|MainWindow setup|updateFromDisc parts' | ForEach-Object { $_.Line }
}