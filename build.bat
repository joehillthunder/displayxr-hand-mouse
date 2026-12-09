@echo off
setlocal
rem Build hand_mouse.exe with the Visual Studio 2022 x64 tools.
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath 2^>nul`) do set "VSPATH=%%i"
if "%VSPATH%"=="" set "VSPATH=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools"
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul || (echo ERROR: VS 2022 x64 tools not found & exit /b 1)
set "LEAPSDK=%ProgramFiles%\Ultraleap\LeapSDK"
if not exist "%LEAPSDK%\include\LeapC.h" (echo ERROR: LeapC.h not found under %LEAPSDK% - install Ultraleap Hand Tracking & exit /b 1)
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /std:c++17 /O2 /EHsc /W4 /wd4201 /DUNICODE /D_UNICODE /I "%LEAPSDK%\include" hand_mouse.cpp /Fobuild\ /Febuild\hand_mouse.exe /link user32.lib shell32.lib || exit /b 1
echo Built build\hand_mouse.exe
