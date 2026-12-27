param([string]$BuildRoot = $env:MO2_BUILD_ROOT)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$splash = Join-Path $BuildRoot 'mo2\build\modorganizer_super\modorganizer\src\splash.png'
if (Test-Path -LiteralPath $splash) { Copy-Item -LiteralPath $splash -Destination (Join-Path $bin 'splash.png') -Force }
$log = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_probe_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
$env:MO2_RUST_REFRESHER = '1'
Remove-Item Env:MO2_REFRESH_TEST_MS -ErrorAction SilentlyContinue
$p = Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') -WorkingDirectory $bin -PassThru
Start-Sleep -Seconds 9
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 500
if (Test-Path -LiteralPath $log) {
  Select-String -LiteralPath $log -Pattern 'starting Mod Organizer|timing: MOApplication::|updateFromDisc|rust refresher:|DirectoryRefresher::refresh|DownloadManager::refreshList|MainWindow setup' | ForEach-Object { $_.Line }
}
