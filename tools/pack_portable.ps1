$ErrorActionPreference = 'Stop'
$dist = 'E:\Modding\projects\mo2-rust-rebuild\dist'
$zip = 'C:\Users\yaojunneng\Desktop\RUST MO2\MO2-2.5.2-Rust-Portable.zip'
if (Test-Path -LiteralPath $zip) {
  $old = Join-Path $dist ('old_MO2-2.5.2-Rust-Portable_' + (Get-Date -Format 'HHmmss') + '.zip')
  Move-Item -LiteralPath $zip -Destination $old
}
Push-Location $dist
try {
  & 'C:\Program Files\7-Zip\7z.exe' a -tzip -mx=5 -mcu=on -bso0 -bsp0 $zip 'MO2-Rust-Portable'
  $code = $LASTEXITCODE
} finally {
  Pop-Location
}
Write-Output ("7Z_EXIT=$code")
$i = Get-Item -LiteralPath $zip
Write-Output ("ZIP bytes={0} size={1:N1} MB mtime={2}" -f $i.Length, ($i.Length / 1MB), $i.LastWriteTime.ToString('HH:mm:ss'))
$lines = & 'C:\Program Files\7-Zip\7z.exe' l -bso0 -bsp0 $zip
$lines | Select-String -Pattern 'profiles\Default|ModOrganizer.exe|mo2core.dll|Run_V3_Dataset.cmd|README.txt|helper.exe' | Select-Object -First 16 | ForEach-Object { $_.Line.Trim() }
