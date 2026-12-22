@echo off
rem Starts the built game. First argument or SWS_PRESET: sharp (default, 2560x1440 + FXAA), fast (1280x720 + FXAA)
rem ultra (3840x2160 + FXAA) or extreme (5120x2880 + FXAA).
rem SWS_USERDATA: folder for saves and settings (default run\userdata in this folder).
setlocal
set "P=%SWS_PRESET%"
if not "%~1"=="" set "P=%~1"
if "%P%"=="" set "P=none"
set "SCALE=2"
if /i "%P%"=="fast" set "SCALE=1"
if /i "%P%"=="ultra" set "SCALE=3"
if /i "%P%"=="extreme" set "SCALE=4"
if not exist "%~dp0app\out\build\win-amd64-relwithdebinfo\sws.exe" goto notbuilt
if defined SWS_USERDATA goto withdata
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\run.ps1" -Scale %SCALE% -Preset "%P%" -NoXmaDiag
exit /b %ERRORLEVEL%
:withdata
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\run.ps1" -Scale %SCALE% -Preset "%P%" -NoXmaDiag -UserData "%SWS_USERDATA%"
exit /b %ERRORLEVEL%
:notbuilt
echo The game is not built yet. Run tools\Setup-SWSRecomp.ps1 (or the setup package's Prepare.cmd) first.
exit /b 1
