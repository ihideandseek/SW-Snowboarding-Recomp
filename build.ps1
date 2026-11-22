<#
.SYNOPSIS
  End-to-end build of the Shaun White Snowboarding PC recompilation.

  1. extracts the game partition from the disc image into .\game (skipped if already there)
  2. unpacks default.xex (decrypt + decompress) into build\xex
  3. statically recompiles the PowerPC code into C++ (build\generated)
  4. downloads FFmpeg (LGPL shared build, for XMA audio) into build\ffmpeg if missing, then configures and
     builds the runtime + launcher with MSVC/CMake/Ninja (build\cmake\bin)

.EXAMPLE
  .\build.ps1                       # full build, image auto-detected next to the script
  .\build.ps1 -Iso D:\swsb.iso      # explicit disc image
  .\build.ps1 -SkipRecomp           # rebuild C++ only
#>
param(
    [string]$Iso = "",
    [string]$Config = "Release",
    [switch]$SkipRecomp,
    [switch]$Clean
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
Set-Location $root

function Find-VsDevCmd {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($path) { return Join-Path $path "VC\Auxiliary\Build\vcvars64.bat" }
    }
    $candidates = Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio", "$env:ProgramFiles\Microsoft Visual Studio" -Recurse -Filter vcvars64.bat -ErrorAction SilentlyContinue
    return ($candidates | Sort-Object FullName -Descending | Select-Object -First 1).FullName
}

function Import-VsEnv {
    $vcvars = Find-VsDevCmd
    if (-not $vcvars) { throw "MSVC (Visual Studio Build Tools with the C++ workload) was not found." }
    Write-Host "Using $vcvars"
    cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
        if ($_ -match "^(.*?)=(.*)$") { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
    }
    foreach ($tool in "cmake", "ninja") {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            $found = Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio", "$env:ProgramFiles\Microsoft Visual Studio" -Recurse -Filter "$tool.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
            if (-not $found) { throw "$tool was not found (install the 'C++ CMake tools for Windows' component)." }
            $env:PATH = "$($found.DirectoryName);$env:PATH"
        }
    }
}

$python = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $python) { throw "Python 3 is required for the recompiler (python.org)." }

if ($Clean) { Remove-Item -Recurse -Force build -ErrorAction SilentlyContinue }

# 1. game files
if (-not (Test-Path "game\default.xex")) {
    if (-not $Iso) {
        $Iso = (Get-ChildItem -Recurse -Include *.iso -File | Select-Object -First 1).FullName
    }
    if (-not $Iso) { throw "No disc image found. Pass -Iso <path to your Shaun White Snowboarding .iso>." }
    Write-Host "== Extracting $Iso"
    & $python tools\xiso_extract.py $Iso game
    if ($LASTEXITCODE) { throw "extraction failed" }
}

if (-not $SkipRecomp) {
    # 2. unpack executable
    Write-Host "== Unpacking default.xex"
    & $python tools\xex_extract.py game\default.xex build\xex
    if ($LASTEXITCODE) { throw "xex unpack failed" }
    # 3. recompile
    Write-Host "== Recompiling PowerPC -> C++"
    & $python tools\recomp\recomp.py build\xex build\generated
    if ($LASTEXITCODE) { throw "recompilation failed" }
    & $python tools\gen_kernel_stubs.py build\generated\recomp_report.json runtime\src\kernel build\generated\kernel_stubs.cpp
    if ($LASTEXITCODE) { throw "stub generation failed" }
}
if (-not (Test-Path res\swsbr.ico)) { & $python tools\make_icon.py res\swsbr.ico }

# 4. native build (FFmpeg's LGPL DLLs provide XMA audio decoding; without them the game runs silent)
if (-not (Test-Path build\ffmpeg\include\libavcodec\avcodec.h)) {
    try { & (Join-Path $PSScriptRoot "tools\fetch_ffmpeg.ps1") } catch { Write-Warning "FFmpeg download failed: $_ (XMA audio will be silent)" }
}
Import-VsEnv
Write-Host "== Configuring"
cmake -S . -B build\cmake -G Ninja "-DCMAKE_BUILD_TYPE=$Config"
if ($LASTEXITCODE) { throw "cmake configure failed" }
Write-Host "== Building (the recompiled code takes a while the first time)"
cmake --build build\cmake --parallel
if ($LASTEXITCODE) { throw "build failed" }

# 5. stage a runnable folder: bin\SWSBR.exe, bin\SWSBR Launcher.exe, bin\game -> ..\..\..\game
$bin = Join-Path $root "build\cmake\bin"
if (-not (Test-Path "$bin\swsbr.ini")) {
    "[swsbr]`r`ngame_path=$root\game`r`n" | Out-File -Encoding ascii "$bin\swsbr.ini"
}
Write-Host ""
Write-Host "Build complete: $bin"
Write-Host "Run '$bin\SWSBR Launcher.exe' to configure and play."
