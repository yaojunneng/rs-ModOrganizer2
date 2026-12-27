$ErrorActionPreference='Continue'
$marker='E:\Modding\projects\mo2-rust-rebuild\vfs_lookup_result.txt'
if (Test-Path -LiteralPath $marker) { Move-Item -LiteralPath $marker -Destination ($marker + '.old') -Force }
$bin='E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin'
$log=Join-Path $bin 'logs\mo_interface.log'
if(Test-Path -LiteralPath $log){ Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_vfstest_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
$env:MO2_RUST_REFRESHER='1'
$sw=[Diagnostics.Stopwatch]::StartNew()
$p=Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') -ArgumentList '-p V3test run E:\Modding\projects\mo2-rust-rebuild\vfstest.exe' -WorkingDirectory $bin -PassThru
if(-not $p.WaitForExit(45000)){ 'TIMEOUT'; Stop-Process -Id $p.Id -Force } else { 'MO2_EXIT=' + $p.ExitCode + ' elapsed=' + [math]::Round($sw.Elapsed.TotalSeconds,2) + 's' }
Start-Sleep -Milliseconds 400
'--- result ---'
if(Test-Path -LiteralPath $marker){ Get-Content -LiteralPath $marker -Raw } else { 'NO RESULT FILE' }
'--- source bytes ---'
$src='E:\Maiden Journey V3\mods\优化-动物脚本优化-CritterMaster\scripts\CritterSpawn.pex'
$b=[IO.File]::ReadAllBytes($src); ($b[0..15] | ForEach-Object { $_.ToString('X2') }) -join ''
'--- vfs mapping line ---'
Select-String -LiteralPath $log -Pattern 'VFS mappings updated' | ForEach-Object { $_.Line }
