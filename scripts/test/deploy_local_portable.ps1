param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$LocalRoot = 'E:\MO2-Rust-Portable',
  [string]$BackupDir = ''
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set.'; exit 2 }
$src = Join-Path $BuildRoot 'mo2\install\bin'
if (-not (Test-Path -LiteralPath $src)) { throw ('missing build bin: ' + $src) }
if (-not (Test-Path -LiteralPath $LocalRoot)) { throw ('missing local root: ' + $LocalRoot) }
if (Get-Process -Name 'ModOrganizer' -ErrorAction SilentlyContinue) {
  throw 'ModOrganizer.exe is running; close it before updating runtime files.'
}
if (-not $BackupDir) {
  $BackupDir = 'E:\Modding\_archive\MO2-Rust-Portable-runtime-backup-' + (Get-Date -Format 'yyyyMMdd_HHmmss')
}

$topFiles = @(
  'dump_running_process.bat','helper.exe','libcrypto-3-x64.dll','libssl-3-x64.dll',
  'mo2core.dll','ModOrganizer.exe','nxmhandler.exe','QtWebEngineProcess.exe',
  'splash.png','uibase.dll','usvfs_proxy_x64.exe','usvfs_proxy_x86.exe',
  'usvfs_x64.dll','usvfs_x86.dll'
)
$runtimeDirs = @(
  'dlls','explorer++','licenses','loot','platforms','plugins','qml',
  'resources','styles','stylesheets','translations','tutorials'
)
$preserveDirs = @('mods','profiles','downloads','overwrite','webcache','logs','crashDumps')

$iniPath = Join-Path $LocalRoot 'ModOrganizer.ini'
$iniBefore = (Get-FileHash -LiteralPath $iniPath -Algorithm SHA256).Hash

function Collect-RuntimeFiles($root) {
  $list = New-Object 'System.Collections.Generic.List[string]'
  foreach ($f in $topFiles) {
    $p = Join-Path $root $f
    if (Test-Path -LiteralPath $p) { $list.Add($f) }
  }
  foreach ($d in $runtimeDirs) {
    $dp = Join-Path $root $d
    if (Test-Path -LiteralPath $dp) {
      foreach ($f in (Get-ChildItem -LiteralPath $dp -Recurse -File -Force)) {
        $list.Add($f.FullName.Substring($root.Length + 1))
      }
    }
  }
  return $list
}

$srcFiles = Collect-RuntimeFiles $src
$dstFiles = Collect-RuntimeFiles $LocalRoot
Write-Output ('SRC_RUNTIME_FILES=' + $srcFiles.Count + ' LOCAL_RUNTIME_FILES=' + $dstFiles.Count)

New-Item -ItemType Directory -Force -Path $BackupDir | Out-Null
$backed = 0
foreach ($rel in $dstFiles) {
  $from = Join-Path $LocalRoot $rel
  $to = Join-Path $BackupDir $rel
  $dir = Split-Path -Parent $to
  if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
  Copy-Item -LiteralPath $from -Destination $to -Force
  $backed++
}
Write-Output ('BACKUP_FILES=' + $backed + ' BACKUP_DIR=' + $BackupDir)

$copied = 0
foreach ($rel in $srcFiles) {
  $from = Join-Path $src $rel
  $to = Join-Path $LocalRoot $rel
  $dir = Split-Path -Parent $to
  if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
  Copy-Item -LiteralPath $from -Destination $to -Force
  $copied++
}
Write-Output ('COPIED_FILES=' + $copied)

$mismatch = @()
foreach ($rel in $srcFiles) {
  $h1 = (Get-FileHash -LiteralPath (Join-Path $src $rel) -Algorithm SHA256).Hash
  $h2 = (Get-FileHash -LiteralPath (Join-Path $LocalRoot $rel) -Algorithm SHA256).Hash
  if ($h1 -ne $h2) { $mismatch += $rel }
}
$iniAfter = (Get-FileHash -LiteralPath $iniPath -Algorithm SHA256).Hash
Write-Output ('VERIFY_MISMATCH=' + $mismatch.Count + ' INI_UNCHANGED=' + ($iniBefore -eq $iniAfter))
if ($mismatch.Count -gt 0) { $mismatch | Select-Object -First 20 | ForEach-Object { Write-Output ('DIFF ' + $_) }; exit 1 }
if ($iniBefore -ne $iniAfter) { throw 'ModOrganizer.ini changed unexpectedly' }

foreach ($name in 'ModOrganizer.exe','mo2core.dll','usvfs_x64.dll') {
  $p = Join-Path $LocalRoot $name
  Write-Output ('NOW ' + $name + ' sha=' + (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash)
}
$cache = Join-Path $LocalRoot 'mod_meta_cache.dat'
Write-Output ('NO_CACHE_DAT=' + (-not (Test-Path -LiteralPath $cache)))
Write-Output 'DEPLOY_LOCAL_DONE'
