param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$Profile = 'V3test',
  [string]$SourceFile = $env:MO2_VFSTEST_SOURCE_FILE
)
$ErrorActionPreference='Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
$marker = Join-Path $BuildRoot 'vfs_lookup_result.txt'
if (Test-Path -LiteralPath $marker) { Move-Item -LiteralPath $marker -Destination ($marker + '.old') -Force }
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$vfstest = Join-Path $BuildRoot 'vfstest.exe'
if (-not (Test-Path -LiteralPath $vfstest)) { Write-Output ('ERROR: missing ' + $vfstest + ' (local developer harness; build with scripts/build/build_vfstest.bat)'); exit 2 }
$log = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_vfstest_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
$env:MO2_RUST_REFRESHER='1'
$sw=[Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') -ArgumentList ('-p ' + $Profile + ' run "' + $vfstest + '"') -WorkingDirectory $bin -PassThru
if (-not $p.WaitForExit(45000)) { 'TIMEOUT'; Stop-Process -Id $p.Id -Force } else { 'MO2_EXIT=' + $p.ExitCode + ' elapsed=' + [math]::Round($sw.Elapsed.TotalSeconds,2) + 's' }
Start-Sleep -Milliseconds 400
'--- result ---'
if (Test-Path -LiteralPath $marker) { Get-Content -LiteralPath $marker -Raw } else { 'NO RESULT FILE' }
'--- source bytes ---'
if ($SourceFile -and (Test-Path -LiteralPath $SourceFile)) {
  $b=[IO.File]::ReadAllBytes($SourceFile); ($b[0..15] | ForEach-Object { $_.ToString('X2') }) -join ''
} else {
  '(skipped; set MO2_VFSTEST_SOURCE_FILE or pass -SourceFile to compare bytes)'
}
'--- vfs mapping line ---'
Select-String -LiteralPath $log -Pattern 'VFS mappings updated' | ForEach-Object { $_.Line }
