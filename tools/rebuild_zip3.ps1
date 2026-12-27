$ErrorActionPreference = 'Stop'
$proj = 'E:\Modding\projects\mo2-rust-rebuild'
$dist = Join-Path $proj 'dist'
$old = Join-Path $dist 'MO2-Rust-Portable'
if (Test-Path -LiteralPath $old) {
  Move-Item -LiteralPath $old -Destination (Join-Path $dist ('_old_staging_v6_' + (Get-Date -Format 'HHmmss')))
}
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $proj 'make_portable3.ps1')
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $proj 'pack_portable.ps1')
