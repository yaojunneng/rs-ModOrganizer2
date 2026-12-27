@echo off
setlocal
cd /d "%~dp0"
set "V3=E:\Maiden Journey V3"
if not exist "%V3%\mods" (
  echo V3 dataset not found at "%V3%\mods".
  pause
  exit /b 1
)
if not exist mods mkdir mods
if not exist "profiles\V3test" mkdir "profiles\V3test"
for %%f in (modlist.txt loadorder.txt plugins.txt archives.txt) do (
  if exist "%V3%\profiles\Maiden Journey V3\%%f" copy /y "%V3%\profiles\Maiden Journey V3\%%f" "profiles\V3test\%%f" >nul
)
for /d %%d in ("%V3%\mods\*") do (
  if not exist "mods\%%~nxd" mklink /J "mods\%%~nxd" "%%d" >nul
)
powershell -NoProfile -ExecutionPolicy Bypass -Command "$p = Join-Path (Get-Location) 'ModOrganizer.ini'; $t = Get-Content -LiteralPath $p -Raw -Encoding UTF8; $t = $t -replace 'selected_profile=.*', 'selected_profile=@ByteArray(V3test)'; [IO.File]::WriteAllText($p, $t, (New-Object System.Text.UTF8Encoding($false)))"
if /i "%~1"=="cpp" set MO2_RUST_REFRESHER=0
start "" "%~dp0ModOrganizer.exe"
