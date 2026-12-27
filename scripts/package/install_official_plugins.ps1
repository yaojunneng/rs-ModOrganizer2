param(
  [Parameter(Mandatory=$true)][string]$SourceDir,
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$LocalRoot = '',
  [switch]$SkyrimOnly,
  [switch]$Apply
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { throw 'MO2_BUILD_ROOT is not set (or pass -BuildRoot).' }
$src = Join-Path $SourceDir 'plugins'
if (-not (Test-Path -LiteralPath $src)) { throw "no plugins dir under $SourceDir" }
# Default is full-game universal parity with official MO2 2.5.2 (106 plugins).
# -SkyrimOnly is an opt-in fast subset for Skyrim SE-only installs.
$skipGames = $SkyrimOnly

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
    if ($script:skipGames -and @('FNISPatches.py','FNISTool.py','FNISToolReset.py') -contains $f.Name) { continue }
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
