@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d E:\Modding\projects\mo2-rust-rebuild\qtprobe
cl /nologo /EHsc /O2 /Fe:E:\Modding\projects\mo2-rust-rebuild\vfstest.exe vfstest.cpp >nul
