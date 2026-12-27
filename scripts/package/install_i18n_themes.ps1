param(
  [Parameter(Mandatory=$true)][string]$SourceDir,
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$LocalRoot = '',
  [switch]$Apply
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { throw 'MO2_BUILD_ROOT is not set (or pass -BuildRoot).' }
# SourceDir may be an extracted MO2 release root or its bin/ directory.
$srcTranslations = Join-Path $SourceDir 'translations'
$srcStylesheets  = Join-Path $SourceDir 'stylesheets'
if (-not (Test-Path -LiteralPath $srcTranslations)) {
  $srcTranslations = Join-Path (Split-Path $SourceDir -Parent) 'translations'
  $srcStylesheets  = Join-Path (Split-Path $SourceDir -Parent) 'stylesheets'
}
if (-not (Test-Path -LiteralPath $srcTranslations)) { throw "no translations dir under $SourceDir" }

$qmMagic = '3cb86418caef9c95cd211cbf60a1bddd'
function Test-Qm([string]$p) {
  $b = [IO.File]::ReadAllBytes($p)
  if ($b.Length -lt 16) { return $false }
  return (($b[0..15] | ForEach-Object { $_.ToString('x2') }) -join '') -eq $qmMagic
}

$dstTrans = Join-Path $BuildRoot 'mo2\install\bin\translations'
$langFiles = @()
$emptyQm = 0
$badQm = @()
foreach ($f in (Get-ChildItem -LiteralPath $srcTranslations -Filter '*.qm' -File)) {
  if (-not (Test-Qm $f.FullName)) { $badQm += $f.Name; continue }
  if ($f.Length -le 33) { $emptyQm++; continue }
  $langFiles += $f
}
$langs = @($langFiles | ForEach-Object {
  if ($_.Name -match '_([a-z]{2,3}(_[A-Z]{2,2})?)\.qm$') { $Matches[1] }
} | Sort-Object -Unique)
'SOURCE_QM=' + (Get-ChildItem -LiteralPath $srcTranslations -Filter '*.qm' -File).Count +
  ' NONEMPTY=' + $langFiles.Count + ' EMPTY=' + $emptyQm +
  ' LANGUAGES=' + ($langs -join ',')
if ($badQm.Count) { 'BAD_QM=' + ($badQm -join ',') }
if (-not ($langs -contains 'zh_CN')) { 'WARN: organizer_zh_CN.qm not found' }

$styles = if (Test-Path -LiteralPath $srcStylesheets) {
  @(Get-ChildItem -LiteralPath $srcStylesheets -File -Filter '*.qss')
} else { @() }
'SOURCE_THEMES=' + $styles.Count + ' (' + (($styles | ForEach-Object { $_.BaseName }) -join ', ') + ')'

if (-not $Apply) { 'DRY_RUN (pass -Apply to copy)'; exit 0 }

$copied = 0
foreach ($f in $langFiles) {
  $dst = Join-Path $dstTrans $f.Name
  if ((-not (Test-Path -LiteralPath $dst)) -or
      ((Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash)) {
    Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
    $copied++
  }
}
$dstStyles = Join-Path $BuildRoot 'mo2\install\bin\stylesheets'
foreach ($f in $styles) {
  $dst = Join-Path $dstStyles $f.Name
  if (-not (Test-Path -LiteralPath $dst)) { Copy-Item -LiteralPath $f.FullName -Destination $dst -Force; $copied++ }
}
foreach ($d in (Get-ChildItem -LiteralPath $srcStylesheets -Directory -ErrorAction SilentlyContinue)) {
  $dst = Join-Path $dstStyles $d.Name
  if (-not (Test-Path -LiteralPath $dst)) { Copy-Item -LiteralPath $d.FullName -Destination $dst -Recurse -Force; $copied++ }
}
'BUILDROOT_COPIED=' + $copied

if ($LocalRoot) {
  $ini = Join-Path $LocalRoot 'ModOrganizer.ini'
  $iniBefore = (Get-FileHash -LiteralPath $ini -Algorithm SHA256).Hash
  $localCopied = 0
  foreach ($f in $langFiles) {
    $dst = Join-Path $LocalRoot ('translations\' + $f.Name)
    if ((-not (Test-Path -LiteralPath $dst)) -or
        ((Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash)) {
      Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
      $localCopied++
    }
  }
  foreach ($f in $styles) {
    $dst = Join-Path $LocalRoot ('stylesheets\' + $f.Name)
    if (-not (Test-Path -LiteralPath $dst)) { Copy-Item -LiteralPath $f.FullName -Destination $dst -Force; $localCopied++ }
  }
  foreach ($d in (Get-ChildItem -LiteralPath $srcStylesheets -Directory -ErrorAction SilentlyContinue)) {
    $dst = Join-Path $LocalRoot ('stylesheets\' + $d.Name)
    if (-not (Test-Path -LiteralPath $dst)) { Copy-Item -LiteralPath $d.FullName -Destination $dst -Recurse -Force; $localCopied++ }
  }
  $iniAfter = (Get-FileHash -LiteralPath $ini -Algorithm SHA256).Hash
  if ($iniBefore -ne $iniAfter) { throw 'ModOrganizer.ini changed unexpectedly' }
  'LOCAL_COPIED=' + $localCopied + ' INI_UNCHANGED=True'
}
