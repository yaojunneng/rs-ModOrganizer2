$ErrorActionPreference = 'Continue'
$bin = 'E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin'
Copy-Item -LiteralPath 'C:\Users\yaojunneng\Desktop\RUST MO2\rust-mo2\target\release\mo2core.dll' -Destination (Join-Path $bin 'mo2core.dll') -Force
Write-Output ('mo2core.dll=' + (Test-Path (Join-Path $bin 'mo2core.dll')))
$prof = Join-Path $bin 'profiles\V3test'
New-Item -ItemType Directory -Force -Path $prof | Out-Null
foreach ($f in 'modlist.txt', 'loadorder.txt', 'plugins.txt') {
  Copy-Item -LiteralPath ('E:\Maiden Journey V3\profiles\Maiden Journey V3\' + $f) -Destination (Join-Path $prof $f) -Force
}
$mods = Join-Path $bin 'mods'
New-Item -ItemType Directory -Force -Path $mods | Out-Null
$count = 0
foreach ($d in (Get-ChildItem -LiteralPath 'E:\Maiden Journey V3\mods' -Directory)) {
  $link = Join-Path $mods $d.Name
  if (-not (Test-Path -LiteralPath $link)) {
    New-Item -ItemType Junction -Path $link -Target $d.FullName | Out-Null
    $count++
  }
}
Write-Output ('junctions=' + $count)
$ow = Join-Path $bin 'overwrite'
if (-not (Test-Path -LiteralPath $ow)) { New-Item -ItemType Junction -Path $ow -Target 'E:\Maiden Journey V3\overwrite' | Out-Null }
$ini = @"
[General]
gameName=Skyrim Special Edition
gamePath=@ByteArray(E:\\SteamLibrary\\steamapps\\common\\Skyrim Special Edition)
game_edition=Steam
selected_profile=@ByteArray(V3test)
version=2.5
first_start=false
backup_install=false

[Settings]
archive_parsing_experimental=true
"@
[System.IO.File]::WriteAllText((Join-Path $bin 'ModOrganizer.ini'), $ini, (New-Object System.Text.UTF8Encoding($false)))
Write-Output ('ini=' + (Test-Path (Join-Path $bin 'ModOrganizer.ini')))
Write-Output ('steam game exists=' + (Test-Path 'E:\SteamLibrary\steamapps\common\Skyrim Special Edition\SkyrimSE.exe'))
