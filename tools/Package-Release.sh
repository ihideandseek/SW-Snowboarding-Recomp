#!/bin/sh
# Packs a release the way RecompLauncher installs it (docs/DEVELOPERS.md in elripalda/RecompLauncher):
#   dist/SW-Snowboarding-Recomp-<version>-Windows-x64.zip            recomplauncher.json, Prepare.cmd, Play.cmd, Install-SWS.ps1,
#                                                    README.txt, LICENSE and sws-bundle.zip (this commit's source)
#   dist/SW-Snowboarding-Recomp-<version>-setup-tool-Windows-x64.exe  the one-window setup for players without the launcher
# Usage: tools/Package-Release.sh v1.0.0      (needs git, python3, and mono-devel for the exe)
set -e
cd "$(dirname "$0")/.."
ver="${1:?usage: $0 <version tag, e.g. v1.0.0>}"
name="SW-Snowboarding-Recomp-$ver-Windows-x64"
rm -rf dist && mkdir -p "dist/$name"
for f in recomplauncher.json Prepare.cmd Play.cmd Install-SWS.ps1 README.txt; do cp "launcher/$f" "dist/$name/"; done
cp LICENSE "dist/$name/"
git archive --format=zip -o "dist/$name/sws-bundle.zip" HEAD
python3 - "dist/$name/sws-bundle.zip" "SWSBR $ver $(git rev-parse --short HEAD)" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'a', zipfile.ZIP_DEFLATED) as z:
    z.writestr('sws_bundled.txt', sys.argv[2] + '\r\n')
PY
python3 - "dist/$name" "dist/$name.zip" <<'PY'
import os, sys, zipfile
src, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
    for f in sorted(os.listdir(src)):          # flat: recomplauncher.json at the top of the zip
        z.write(os.path.join(src, f), f)
PY
rm -rf "dist/$name"
if command -v mcs >/dev/null 2>&1; then
    sh setup/build.sh >/dev/null
    cp setup/out/SWS-Setup.exe "dist/SW-Snowboarding-Recomp-$ver-setup-tool-Windows-x64.exe"
fi
ls -la dist
