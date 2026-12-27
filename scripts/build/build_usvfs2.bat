@echo off
setlocal
if "%MO2_BUILD_ROOT%"=="" (
  echo ERROR: MO2_BUILD_ROOT is not set. See scripts\README.md.
  exit /b 2
)
if "%MO2_VCVARS64%"=="" set "MO2_VCVARS64=C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%MO2_VCVARS64%" (
  echo ERROR: vcvars64.bat not found: "%MO2_VCVARS64%". Set MO2_VCVARS64 to your vcvars64.bat path.
  exit /b 2
)
if "%MO2_PLATFORM_TOOLSET%"=="" set "MO2_PLATFORM_TOOLSET=v145"
call "%MO2_VCVARS64%" >nul
cd /d "%MO2_BUILD_ROOT%\mo2\build\usvfs\vsbuild"
msbuild usvfs.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=%MO2_PLATFORM_TOOLSET% /t:usvfs_dll /m /v:minimal
exit /b %ERRORLEVEL%
