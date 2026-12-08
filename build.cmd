@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
if not exist src\winmm_proxy.inc powershell -NoProfile -ExecutionPolicy Bypass -File tools\gen-proxy.ps1 || exit /b 1
cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /DUNICODE /D_UNICODE /LD src\ra3access.cpp /Fobuild\ra3access.obj /Febuild\winmm.dll /link /DEF:src\winmm.def user32.lib ole32.lib /IMPLIB:build\winmm.lib >build\compile.log 2>&1
if errorlevel 1 (type build\compile.log & exit /b 1)
echo built build\winmm.dll
