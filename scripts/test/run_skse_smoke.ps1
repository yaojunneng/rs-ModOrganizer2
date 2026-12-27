param(
  [string]$LocalRoot  = $env:MO2_LOCAL_ROOT,
  [string]$SkseLoader = $env:MO2_SKSE_LOADER,
  [string]$Profile    = '',
  [int]$Rounds        = 5,
  [int]$WaitSeconds   = 60,
  [string]$ReportDir  = $env:TEMP
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $LocalRoot)) { throw "missing LocalRoot: $LocalRoot" }
if (-not (Test-Path -LiteralPath $SkseLoader)) { throw "missing SkseLoader: $SkseLoader" }
if (Get-Process -Name 'ModOrganizer','SkyrimSE','skse64_loader' -ErrorAction SilentlyContinue) {
  throw 'ModOrganizer / SkyrimSE / skse64_loader is running; close all before smoke test.'
}
if (-not $Profile) {
  $ini = Get-Content -LiteralPath (Join-Path $LocalRoot 'ModOrganizer.ini') -Raw
  $m = [regex]::Match($ini, 'selected_profile=@ByteArray\(([^)]+)\)')
  $Profile = if ($m.Success) { $m.Groups[1].Value } else { 'default' }
}
$mo2 = Join-Path $LocalRoot 'ModOrganizer.exe'
$dumpDirs = @(
  (Join-Path $LocalRoot 'crashDumps'),
  (Join-Path $env:USERPROFILE 'Documents\My Games\Skyrim Special Edition\SKSE\DumpDiver')
) | Where-Object { Test-Path -LiteralPath $_ }
$before = @{}
foreach ($d in $dumpDirs) { $before[$d] = @(Get-ChildItem -LiteralPath $d -File | Select-Object -ExpandProperty Name) }

New-Item -ItemType Directory -Force -Path $ReportDir | Out-Null
$report = Join-Path $ReportDir ('skse_smoke_' + (Get-Date -Format 'yyyyMMdd_HHmmss') + '.txt')
$lines = New-Object System.Collections.Generic.List[string]
function Log([string]$s) { $lines.Add($s); Write-Output $s }
Log "SKSE_SMOKE rounds=$Rounds wait=$WaitSeconds profile=$Profile"
Log ("USVFS=" + (Get-FileHash -LiteralPath (Join-Path $LocalRoot 'usvfs_x64.dll') -Algorithm SHA256).Hash)

$failures = 0
for ($r = 1; $r -le $Rounds; $r++) {
  $p = Start-Process -FilePath $mo2 -WorkingDirectory $LocalRoot `
        -ArgumentList ('-p "' + $Profile + '" run "' + $SkseLoader + '"') -PassThru
  $game = $null
  $crash = $false
  $detail = ''
  for ($t = 0; $t -lt $WaitSeconds; $t++) {
    Start-Sleep -Seconds 1
    if (-not $game) {
      $game = Get-Process -Name 'SkyrimSE' -ErrorAction SilentlyContinue | Select-Object -First 1
    }
    foreach ($d in $dumpDirs) {
      $now = @(Get-ChildItem -LiteralPath $d -File | Select-Object -ExpandProperty Name)
      $added = $now | Where-Object { $before[$d] -notcontains $_ }
      if ($added) {
        $crash = $true
        $detail = 'NEW_DUMP: ' + ($added -join ', ')
        break
      }
    }
    if ($crash) { break }
    if ($p.HasExited -and $t -gt 5) { $detail = 'MO2 exited early code=' + $p.ExitCode; break }
  }
  if (-not $crash -and -not $detail) {
    if (-not $game) { $detail = 'SkyrimSE never appeared within wait window' }
    else {
      $null = $game.CloseMainWindow()
      if (-not $game.WaitForExit(15000)) { Stop-Process -Id $game.Id -Force }
      if (-not $p.WaitForExit(15000)) { Stop-Process -Id $p.Id -Force }
    }
  }
  if ($crash -or $detail) { $failures++ }
  $status = if (-not $crash -and -not $detail) { 'OK' } else { 'FAIL' }
  Log ("ROUND_$r : $status elapsed=${t}s $detail")
  if ($crash -or $detail) {
    Get-Process -Name 'ModOrganizer','SkyrimSE','skse64_loader' -ErrorAction SilentlyContinue |
      ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
  }
  foreach ($d in $dumpDirs) { $before[$d] = @(Get-ChildItem -LiteralPath $d -File | Select-Object -ExpandProperty Name) }
}
$verdict = if ($failures -eq 0) { 'SKSE_SMOKE_PASS' } else { "SKSE_SMOKE_FAIL failures=$failures" }
Log $verdict
[IO.File]::WriteAllLines($report, $lines)
Log "REPORT=$report"
if ($failures -gt 0) { exit 1 }
