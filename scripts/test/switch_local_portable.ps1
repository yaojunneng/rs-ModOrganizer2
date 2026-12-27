param(
  [Parameter(Mandatory=$true)]
  [ValidateSet('new','old-usvfs','beta2')]
  [string]$Variant,
  [string]$LocalRoot = 'E:\MO2-Rust-Portable',
  [string]$BuildRoot = $env:MO2_BUILD_ROOT
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { throw 'MO2_BUILD_ROOT is not set.' }
if (Get-Process -Name 'ModOrganizer' -ErrorAction SilentlyContinue) {
  throw 'ModOrganizer.exe is running; close it before switching runtime files.'
}
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$beta2Backup = 'E:\Modding\_archive\MO2-Rust-Portable-runtime-backup-20261228_021956'
$files = @('ModOrganizer.exe','mo2core.dll','usvfs_x64.dll')
$expected = @{
  'new'       = @{ 'ModOrganizer.exe'='74F64DAB1821E3D09F2B27590337B4BE905DE512105D63E764CF38BF6316F1C8'; 'mo2core.dll'='6E78BE84760070300170451FFAFCD20F95AF94C5A3306DA90B5C719C528ADD9A'; 'usvfs_x64.dll'='59C48015F63D8AF13AB66036A6BB93A5C7814D65816E88C54B42AD1BB3FB9CE8' }
  'old-usvfs' = @{ 'ModOrganizer.exe'='74F64DAB1821E3D09F2B27590337B4BE905DE512105D63E764CF38BF6316F1C8'; 'mo2core.dll'='6E78BE84760070300170451FFAFCD20F95AF94C5A3306DA90B5C719C528ADD9A'; 'usvfs_x64.dll'='3BDA735CDF8EADDA575CAE676D1B459B6A6617A63E8FFE0DFA13B85F5CDBEB60' }
  'beta2'     = @{ 'ModOrganizer.exe'='7BE71B2087A32037E8C664521E65B2D8DF4B9E16FD9AADBBA34F33BB4F9DA8B6'; 'mo2core.dll'='4432F6AF89243B7089BC856AD05286B5322B1020AAAA63B56DA512444D0A8214'; 'usvfs_x64.dll'='3BDA735CDF8EADDA575CAE676D1B459B6A6617A63E8FFE0DFA13B85F5CDBEB60' }
}
$srcFor = @{
  'ModOrganizer.exe' = @{ 'new'=$bin; 'old-usvfs'=$bin; 'beta2'=$beta2Backup }
  'mo2core.dll'      = @{ 'new'=$bin; 'old-usvfs'=$bin; 'beta2'=$beta2Backup }
  'usvfs_x64.dll'    = @{ 'new'=$bin; 'old-usvfs'=$beta2Backup; 'beta2'=$beta2Backup }
}

$backup = Join-Path $BuildRoot ('diff\local_switch_backup_' + (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $backup | Out-Null
foreach ($f in $files) {
  Copy-Item -LiteralPath (Join-Path $LocalRoot $f) -Destination (Join-Path $backup $f) -Force
}
Write-Output ('BACKUP=' + $backup)

foreach ($f in $files) {
  $src = Join-Path ($srcFor[$f][$Variant]) $f
  $dst = Join-Path $LocalRoot $f
  Copy-Item -LiteralPath $src -Destination $dst -Force
  $h = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash
  if ($h -ne $expected[$Variant][$f]) {
    throw ('HASH MISMATCH after switch: ' + $f + ' got ' + $h + ' expected ' + $expected[$Variant][$f])
  }
  Write-Output ('OK ' + $f + ' ' + $h)
}
$ini = Join-Path $LocalRoot 'ModOrganizer.ini'
Write-Output ('INI_SHA256=' + (Get-FileHash -LiteralPath $ini -Algorithm SHA256).Hash)
Write-Output ('SWITCH_DONE variant=' + $Variant)
