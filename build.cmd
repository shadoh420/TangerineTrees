@echo off
rem Builds TangerineTrees.dll (32-bit, static CRT) with the newest installed Visual Studio C++ tools.
setlocal EnableDelayedExpansion
set "VS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo Visual Studio C++ tools not found. & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
setlocal DisableDelayedExpansion
cd /d "%~dp0" || exit /b 1
if not exist Release mkdir Release || exit /b 1
set "OUT=TangerineTrees.dll"
if /i "%~1"=="check" set "OUT=Release\TangerineTrees.dll"
set "CXX=cl /nologo /O2 /MT /W4 /EHsc /FoRelease\"
%CXX% /LD TangerineTrees.cpp /link /OUT:%OUT% opengl32.lib ole32.lib windowscodecs.lib || exit /b 1
echo Built %~dp0%OUT%
if /i not "%~1"=="check" exit /b 0
%CXX% tests\gl_smoke.cpp /link /OUT:Release\gl_smoke.exe opengl32.lib ole32.lib windowscodecs.lib user32.lib gdi32.lib || exit /b 1
Release\gl_smoke.exe || exit /b 1
exit /b 0
