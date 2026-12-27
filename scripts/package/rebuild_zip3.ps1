param([string]$BuildRoot = $env:MO2_BUILD_ROOT)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
$dist = Join-Path $BuildRoot 'dist'
$old = Join-Path $dist 'MO2-Rust-Portable'
if (Test-Path -LiteralPath $old) {
  Move-Item -LiteralPath $old -Destination (Join-Path $dist ('_old_staging_v6_' + (Get-Date -Format 'HHmmss')))
}
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'make_portable3.ps1') -BuildRoot $BuildRoot
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'pack_portable.ps1') -BuildRoot $BuildRoot
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
