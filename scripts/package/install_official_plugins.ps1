param(
  [Parameter(Mandatory=$true)][string]$SourceDir,
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$LocalRoot = '',
  [switch]$AllGames,
  [switch]$Apply
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { throw 'MO2_BUILD_ROOT is not set (or pass -BuildRoot).' }
$src = Join-Path $SourceDir 'plugins'
if (-not (Test-Path -LiteralPath $src)) { throw "no plugins dir under $SourceDir" }
# Default: keep Skyrim SE + all built-in utility/installer plugins. Other game
# plugins cost ~+170ms in loadPlugins() (61→233ms) and add 100+ unused games.
$skipGames = -not $AllGames
# Upstream FNIS Python scripts import each other before plugin_python adds
# plugins/ to sys.path, causing ModuleNotFoundError on startup. check_fnis.dll
# (FNIS Checker) stays; only these three legacy scripts are skipped.
$skipFiles = @('FNISPatches.py', 'FNISTool.py', 'FNISToolReset.py')

$added = @()
function Copy-Missing([string]$from, [string]$to) {
  if (Test-Path -LiteralPath $to) { return }
  $parent = Split-Path $to -Parent
  if (-not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
  if ($Apply) { Copy-Item -LiteralPath $from -Destination $to -Force }
  $script:added += $to
}
function Merge-Missing([string]$fromDir, [string]$toDir) {
  foreach ($f in (Get-ChildItem -LiteralPath $fromDir -File -Force)) {
    if ($script:skipGames -and $f.Name -match '^game_.*\.dll$' -and $f.Name -ne 'game_skyrimse.dll') { continue }
    if ($script:skipFiles -contains $f.Name) { continue }
    Copy-Missing $f.FullName (Join-Path $toDir $f.Name)
  }
  foreach ($d in (Get-ChildItem -LiteralPath $fromDir -Directory -Force)) {
    if ($script:skipGames -and $d.Name -eq 'basic_games') { continue }
    $dst = Join-Path $toDir $d.Name
    if (-not (Test-Path -LiteralPath $dst)) {
      if ($Apply) { Copy-Item -LiteralPath $d.FullName -Destination $dst -Recurse -Force }
      $script:added += $dst
    } else {
      Merge-Missing $d.FullName $dst
    }
  }
}

foreach ($root in @((Join-Path $BuildRoot 'mo2\install\bin'), $LocalRoot)) {
  if (-not $root) { continue }
  $added = @()
  Merge-Missing $src (Join-Path $root 'plugins')
  $tag = if ($root -eq $LocalRoot) { 'LOCAL' } else { 'BUILDROOT' }
  "$tag MISSING_ITEMS=" + $added.Count
  $added | ForEach-Object { '  + ' + (Split-Path $_ -Leaf) } | Select-Object -First 40
}
if (-not $Apply) { 'DRY_RUN (pass -Apply to copy; existing files are never overwritten)'; exit 0 }
'DONE'
