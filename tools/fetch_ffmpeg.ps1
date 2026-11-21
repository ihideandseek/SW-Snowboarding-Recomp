# Downloads the FFmpeg LGPL shared build (BtbN/FFmpeg-Builds) into build\ffmpeg. The runtime uses its xma2
# decoder for XMA audio; CMake picks it up from there and copies avcodec/avutil/swresample next to SWSBR.exe.
param([string]$Version = "8.1")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$dest = Join-Path $root "build\ffmpeg"
if (Test-Path "$dest\include\libavcodec\avcodec.h") { Write-Host "FFmpeg already present: $dest"; exit 0 }
$name = "ffmpeg-n$Version-latest-win64-lgpl-shared-$Version"
$url = "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/$name.zip"
$tmp = Join-Path $root "build\dl"
New-Item -ItemType Directory -Force $tmp | Out-Null
$zip = Join-Path $tmp "$name.zip"
Write-Host "Downloading $url"
Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
$x = Join-Path $tmp "ffmpeg_extract"
if (Test-Path $x) { Remove-Item -Recurse -Force $x }
Expand-Archive -Force $zip $x
if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
Move-Item (Join-Path $x $name) $dest
Remove-Item -Recurse -Force $x
Write-Host "FFmpeg installed in $dest"
