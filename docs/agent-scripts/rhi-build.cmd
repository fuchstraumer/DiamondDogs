@echo off
REM usage: dd_build.cmd <preset> <config> [targets...]
set "PRESET=%~1"
set "CONFIG=%~2"
shift
shift
set "TARGETS="
:collect
if "%~1"=="" goto build
set "TARGETS=%TARGETS% %~1"
shift
goto collect

:build
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d C:\SoftwareDev\DiamondDogs
if "%TARGETS%"=="" (
    cmake --build build\%PRESET% --config %CONFIG%
) else (
    cmake --build build\%PRESET% --config %CONFIG% --target %TARGETS%
)
exit /b %ERRORLEVEL%
