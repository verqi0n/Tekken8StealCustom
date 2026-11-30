@echo off
rem Usage: build.bat [install]
rem   (no args)  configure + build Release into build\
rem   install    build, then copy StealCustom.asi into the game's plugins folder
setlocal

set "GAME_PLUGINS=C:\Program Files (x86)\Steam\steamapps\common\TEKKEN 8\Polaris\Binaries\Win64\plugins"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"

if defined VCINSTALLDIR goto :build
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio with the C++ x64 tools was not found.
    goto :error
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || goto :error

:build
cmake -S "%~dp0." -B "%~dp0build" -G Ninja -DCMAKE_BUILD_TYPE=Release || goto :error
cmake --build "%~dp0build" || goto :error

if /i not "%~1"=="install" exit /b 0
tasklist /FI "IMAGENAME eq Polaris-Win64-Shipping.exe" | find /i "Polaris" >nul
if not errorlevel 1 (
    echo The game is running. Close TEKKEN 8 before installing.
    exit /b 1
)
copy /y "%~dp0build\StealCustom.asi" "%GAME_PLUGINS%\StealCustom.asi" || goto :error
echo Installed to "%GAME_PLUGINS%"
exit /b 0

:error
echo Build failed.
exit /b 1
