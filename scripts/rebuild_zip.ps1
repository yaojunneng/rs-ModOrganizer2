$ErrorActionPreference = 'Stop'
$proj = 'E:\Modding\projects\mo2-rust-rebuild'
$dist = Join-Path $proj 'dist'
$oldStaging = Join-Path $dist 'MO2-Rust-Portable'
if (Test-Path -LiteralPath $oldStaging) {
  $bak = Join-Path $dist ('_old_staging_v2_' + (Get-Date -Format 'HHmmss'))
  Move-Item -LiteralPath $oldStaging -Destination $bak
}
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $proj 'make_portable2.ps1')
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $proj 'pack_portable.ps1')
