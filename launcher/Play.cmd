@echo off
rem Starts the built game. Optional first argument: sharp (default) or fast (picture preset).
setlocal
set "SRC=%~dp0src"
set "DEV="
if exist "%~dp0sws_src.txt" set /p SRC=<"%~dp0sws_src.txt"
if exist "%~dp0sws_src.txt" set "DEV=1"
if not exist "%SRC%\Play.cmd" goto notbuilt
if not "%~1"=="" set "SWS_PRESET=%~1"
rem Saves and settings live beside this file so an update of the source never touches them.
if not defined DEV set "SWS_USERDATA=%~dp0userdata"
call "%SRC%\Play.cmd"
exit /b %ERRORLEVEL%
:notbuilt
echo The game is not built yet. Run its setup in RecompLauncher, or run Prepare.cmd.
exit /b 1
