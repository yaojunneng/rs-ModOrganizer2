@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d E:\Modding\projects\mo2-rust-rebuild\mo2\build\usvfs\vsbuild
msbuild usvfs.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /t:usvfs_dll /m /v:minimal
