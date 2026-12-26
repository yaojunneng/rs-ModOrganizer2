param([string]$Mode = '1', [string]$Out = '', [int]$TimeoutSec = 120, [string]$Bench = '')
$bin = 'E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin'
$exe = Join-Path $bin 'ModOrganizer.exe'
$log = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $log) {
  Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force
}
$env:MO2_RUST_REFRESHER = $Mode
if ($Bench) { $env:MO2_RUST_REFRESHER_BENCH = '1' } else { Remove-Item Env:MO2_RUST_REFRESHER_BENCH -ErrorAction SilentlyContinue }
$p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$done = $false
while ($sw.Elapsed.TotalSeconds -lt $TimeoutSec) {
  Start-Sleep -Milliseconds 500
  if (Test-Path -LiteralPath $log) {
    $c = Get-Content -LiteralPath $log -Raw -ErrorAction SilentlyContinue
    if ($c -and ($c -match 'refresh done')) { $done = $true; break }
  }
  if ($p.HasExited) { break }
}
$elapsed = $sw.Elapsed.TotalSeconds
$exited = $p.HasExited
if (-not $exited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 700
if ($Out -and (Test-Path -LiteralPath $log)) { Copy-Item -LiteralPath $log -Destination $Out -Force }
Write-Output ('mode=' + $Mode + ' done=' + $done + ' elapsed=' + [Math]::Round($elapsed, 2) + ' exited=' + $exited)
if (Test-Path -LiteralPath $log) {
  Select-String -LiteralPath $log -Pattern 'timing:|rust refresher|refresher saw|directory refreshed|refresh done|failed|error|Exception' | Select-Object -Last 16 | ForEach-Object { $_.Line }
}
