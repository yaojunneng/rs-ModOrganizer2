$zip = 'C:\Users\yaojunneng\Desktop\RUST MO2\MO2-2.5.2-Rust-Portable.zip'
$i = Get-Item -LiteralPath $zip
Write-Output ('ZIP ' + $i.FullName)
Write-Output ('bytes=' + $i.Length + '  MB=' + [math]::Round($i.Length / 1MB, 1) + '  mtime=' + $i.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))
Write-Output ('SHA256=' + (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)
Add-Type -AssemblyName System.IO.Compression.FileSystem
$z = [System.IO.Compression.ZipFile]::OpenRead($zip)
try {
  $z.Entries | Where-Object { $_.FullName -like '*profiles*' -or $_.FullName -like '*ModOrganizer.exe' -or $_.FullName -like '*mo2core.dll' -or $_.FullName -like '*README.txt' -or $_.FullName -like '*Run_V3*' } | ForEach-Object { Write-Output ('ENTRY ' + $_.FullName + ' ' + $_.Length) }
  Write-Output ('entry_count=' + $z.Entries.Count)
} finally { $z.Dispose() }
Get-Process -Name 'ModOrganizer' -ErrorAction SilentlyContinue | ForEach-Object { Write-Output ('PROC ' + $_.Id + ' ' + $_.Path) }
