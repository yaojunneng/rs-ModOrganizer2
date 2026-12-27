$ErrorActionPreference='Continue'
$bin='E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin'
$log=Join-Path $bin 'logs\mo_interface.log'
Get-Process -Name 'ModOrganizer' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300
if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_shot_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force }
$env:MO2_RUST_REFRESHER='1'
$p=Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') -WorkingDirectory $bin -PassThru
Start-Sleep -Seconds 4
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$b=[System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$bmp=New-Object System.Drawing.Bitmap($b.Width, $b.Height)
$g=[System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
$bmp.Save('E:\Modding\projects\mo2-rust-rebuild\qtprobe\shot.png', [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose(); $bmp.Dispose()
Get-Process -Name 'ModOrganizer' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 400
Select-String -LiteralPath $log -Pattern 'window show timing|MainWindow setup|first paint|font warm|error' | ForEach-Object { $_.Line } | Select-Object -First 10
