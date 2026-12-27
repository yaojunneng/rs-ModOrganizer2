param([string]$BuildRoot = $env:MO2_BUILD_ROOT)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$exe = Join-Path $bin 'ModOrganizer.exe'
foreach ($round in 1..2) {
  foreach ($mode in '0','1') {
    $env:MO2_RUST_REFRESHER = $mode
    $p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt 35) {
      Start-Sleep -Milliseconds 500
      $p.Refresh()
      if ($p.HasExited) { break }
      if ($p.MainWindowTitle -like '*Mod Organizer*') { break }
    }
    Start-Sleep -Seconds 6
    $p.Refresh()
    if ($p.HasExited) {
      Write-Output ("r$round mode=$mode EXITED")
    } else {
      $ws = [math]::Round($p.WorkingSet64 / 1MB, 1)
      $priv = [math]::Round($p.PrivateMemorySize64 / 1MB, 1)
      $peak = [math]::Round($p.PeakWorkingSet64 / 1MB, 1)
      $title = $p.MainWindowTitle
      Write-Output ("r$round mode=$mode WorkingSetMB=$ws PrivateMB=$priv PeakWSMB=$peak readySec=" + [math]::Round($sw.Elapsed.TotalSeconds, 1) + " title=$title")
      Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Milliseconds 800
  }
}
