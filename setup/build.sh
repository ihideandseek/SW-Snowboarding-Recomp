#!/bin/sh
# Builds setup/out/SWS-Setup.exe with the committed project source (git HEAD) packed inside it.
# Needs Mono's C# compiler (apt install mono-devel) and Python 3. On Windows, csc from .NET Framework works the same way.
set -e
cd "$(dirname "$0")/.."
out=setup/out; mkdir -p "$out"
tmp=$(mktemp -d)
version="SWSBR $(git rev-parse --short HEAD) $(git log -1 --format=%cs)"
git archive --format=zip -o "$tmp/source.zip" HEAD
python3 - "$tmp/source.zip" "$version" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'a', zipfile.ZIP_DEFLATED) as z:
    z.writestr('sws_bundled.txt', sys.argv[2] + '\r\n')
PY
mcs -nologo -optimize+ -target:winexe -platform:anycpu -out:"$out/SWS-Setup.exe" \
    -win32icon:setup/sws.ico -resource:"$tmp/source.zip",source.zip \
    -r:System.dll -r:System.Core.dll -r:System.Drawing.dll -r:System.Windows.Forms.dll \
    -r:System.IO.Compression.dll -r:System.IO.Compression.FileSystem.dll \
    setup/SWSSetup.cs
rm -rf "$tmp"
echo "$out/SWS-Setup.exe ($version)"
