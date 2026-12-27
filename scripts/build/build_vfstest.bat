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
if "%MO2_VFSTEST_SRC%"=="" set "MO2_VFSTEST_SRC=%MO2_BUILD_ROOT%\qtprobe\vfstest.cpp"
if not exist "%MO2_VFSTEST_SRC%" (
  echo ERROR: "%MO2_VFSTEST_SRC%" not found. vfstest is a local developer harness that is not shipped in the repository; put vfstest.cpp there or set MO2_VFSTEST_SRC.
  exit /b 2
)
call "%MO2_VCVARS64%" >nul
for %%F in ("%MO2_VFSTEST_SRC%") do (
  cd /d "%%~dpF"
  cl /nologo /EHsc /O2 /Fe:"%MO2_BUILD_ROOT%\vfstest.exe" "%%~nxF" >nul
)
exit /b %ERRORLEVEL%
