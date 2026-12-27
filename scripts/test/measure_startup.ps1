param([string]$BuildRoot = $env:MO2_BUILD_ROOT)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$exe = Join-Path $bin 'ModOrganizer.exe'
$log = Join-Path $bin 'logs\mo_interface.log'
foreach ($round in 1..2) {
  foreach ($mode in '1','0') {
    if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_boot_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
    $env:MO2_RUST_REFRESHER = $mode
    Remove-Item Env:MO2_REFRESH_TEST_MS -ErrorAction SilentlyContinue
    $p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $titleAt = $null
    while ($sw.Elapsed.TotalSeconds -lt 20) {
      Start-Sleep -Milliseconds 100
      $p.Refresh()
      if ($p.HasExited) { break }
      if (-not $titleAt -and $p.MainWindowTitle -like '*Mod Organizer*') { $titleAt = $sw.Elapsed.TotalSeconds }
      if ($titleAt -and (Test-Path -LiteralPath $log)) {
        $c = Get-Content -LiteralPath $log -Raw -ErrorAction SilentlyContinue
        if ($c -match 'MainWindow setup') { break }
      }
    }
    $mainSetupAt = $null
    if (Test-Path -LiteralPath $log) {
      $lines = Get-Content -LiteralPath $log -ErrorAction SilentlyContinue
      $startLine = $lines | Where-Object { $_ -match 'starting Mod Organizer version' } | Select-Object -First 1
      $setupLine = $lines | Where-Object { $_ -match 'MainWindow setup' } | Select-Object -First 1
      if ($startLine -and $setupLine) {
        $t0 = [datetime]::ParseExact($startLine.Substring(1, 19), 'yyyy-MM-dd HH:mm:ss', $null)
        $t1 = [datetime]::ParseExact($setupLine.Substring(1, 19), 'yyyy-MM-dd HH:mm:ss', $null)
        $mainSetupAt = [math]::Round(($t1 - $t0).TotalSeconds, 2)
      }
    }
    $modeName = if ($mode -eq '1') { 'RUST' } else { 'CPP ' }
    Write-Output ("r$round $modeName titleAt=" + $(if ($titleAt) { [math]::Round($titleAt, 2) } else { 'NA' }) + 's mainWindowSetup=' + $mainSetupAt + 's')
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 800
  }
}
