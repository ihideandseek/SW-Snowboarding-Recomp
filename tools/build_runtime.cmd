@echo off
rem Rebuilds the runtime and launcher (no recompilation) with MSVC + Ninja. Prints compiler output.
rem Use this instead of build.ps1 -SkipRecomp when calling from a script: vcvars writes to stderr, which
rem PowerShell 5.1 turns into a terminating error.
setlocal
set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>&1
cd /d "%~dp0.."
cmake -S . -B build\cmake -G Ninja -DCMAKE_BUILD_TYPE=Release >nul || exit /b 1
cmake --build build\cmake --parallel
