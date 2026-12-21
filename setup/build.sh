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
# Compile against the .NET Framework 4.8 reference assemblies (Mono ships them in 4.8-api), not Mono's own
# libraries: those have newer methods (string.Trim(char), say) that Windows' .NET Framework lacks, which built
# fine here and then crashed on Windows with "Method not found".
R=/usr/lib/mono/4.8-api
[ -f "$R/mscorlib.dll" ] || { echo "build.sh: $R is missing (apt install mono-devel)"; exit 1; }
mcs -nologo -optimize+ -nostdlib -target:winexe -platform:anycpu -out:"$out/SWS-Setup.exe" \
    -win32icon:setup/sws.ico -resource:"$tmp/source.zip",source.zip \
    -r:$R/mscorlib.dll -r:$R/System.dll -r:$R/System.Core.dll -r:$R/System.Drawing.dll -r:$R/System.Windows.Forms.dll \
    -r:$R/System.IO.Compression.dll -r:$R/System.IO.Compression.FileSystem.dll \
    setup/SWSSetup.cs 2>&1 | grep -v CS1702 || true
[ -f "$out/SWS-Setup.exe" ]
rm -rf "$tmp"
echo "$out/SWS-Setup.exe ($version)"
