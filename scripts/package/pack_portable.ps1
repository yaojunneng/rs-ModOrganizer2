param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$ZipPath = $env:MO2_PORTABLE_ZIP,
  [string]$SevenZip = $env:MO2_7ZIP
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
$dist = Join-Path $BuildRoot 'dist'
if (-not $ZipPath) { $ZipPath = Join-Path $dist 'MO2-2.5.2-Rust-Portable.zip' }
if (-not $SevenZip) { $SevenZip = 'C:\Program Files\7-Zip\7z.exe' }
if (-not (Test-Path -LiteralPath $SevenZip)) { Write-Output ('ERROR: 7-Zip not found: ' + $SevenZip + ' (set MO2_7ZIP or pass -SevenZip).'); exit 2 }
if (Test-Path -LiteralPath $ZipPath) {
  $old = Join-Path $dist ('old_MO2-2.5.2-Rust-Portable_' + (Get-Date -Format 'HHmmss') + '.zip')
  Move-Item -LiteralPath $ZipPath -Destination $old
}
Push-Location $dist
try {
  & $SevenZip a -tzip -mx=5 -mcu=on -bso0 -bsp0 $ZipPath 'MO2-Rust-Portable'
  $code = $LASTEXITCODE
} finally {
  Pop-Location
}
Write-Output ("7Z_EXIT=$code")
$i = Get-Item -LiteralPath $ZipPath
Write-Output ("ZIP bytes={0} size={1:N1} MB mtime={2}" -f $i.Length, ($i.Length / 1MB), $i.LastWriteTime.ToString('HH:mm:ss'))
$lines = & $SevenZip l -bso0 -bsp0 $ZipPath
$lines | Select-String -Pattern 'profiles\\Default|ModOrganizer.exe|mo2core.dll|Run_V3_Dataset.cmd|README.txt|helper.exe' | Select-Object -First 16 | ForEach-Object { $_.Line.Trim() }
