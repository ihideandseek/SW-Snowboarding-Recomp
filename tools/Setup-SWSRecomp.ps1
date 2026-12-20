# Setup-SWSRecomp.ps1 - Shaun White Snowboarding (Xbox 360, title 5553081E) static recomp bootstrap (ReXGlue 0.10).
# Re-runnable: every stage skips itself when its output exists. Also the rebuild command after a manifest/source change.
# Stages: 1 extract ISO -> game\   2 verify default.xex   3 SDK + rexglue init + seed our files
#         4 configure + codegen (auto-adds missing branch targets, 6 tries)   4b vtable-scan bulk import (once)
#         5 build (first build about 1 h)   6 boot bring-up loop (run, screenshot, summary, declare missing, rebuild)
#   -SkipBuild   stop after codegen          -NoLaunch   build, do not start
#   -Play        stage 6 starts the game normally instead of the bring-up loop
#   -NoImport    skip stage 4b               -Sdk <dir>  use this built ReXGlue SDK
#   -OwnSdk      build this repo's own SDK copy (.deps\rexglue-sdk, 30-60 min) instead of borrowing the TFU2 one
param(
    [string]$Root = '',
    [string]$Sdk  = '',
    [string]$Iso  = '',
    [switch]$SkipBuild,
    [switch]$NoLaunch,
    [switch]$Play,
    [switch]$NoImport,
    [switch]$OwnSdk
)
$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$Repo   = Split-Path -Parent $PSScriptRoot
if (-not $Root) { $Root = Split-Path -Parent $Repo }
$App    = Join-Path $Repo 'app'
$Logs   = Join-Path $Repo 'logs'
$Tools  = Join-Path $Repo 'tools'
$Game   = Join-Path $Repo 'game'
$Proj   = 'sws'
$Preset = 'win-amd64-relwithdebinfo'
# default.xex builds this project supports. Both carry the same program (PE timestamp 2008-10-21 16:01:14): every
# function, jump table, setjmp/longjmp and cheat-menu address in this repo was checked against the Target build.
$KnownShas = @{
    '7C8D0274C61702246B099F4B4415FEF7FB9AE488' = 'retail disc (media 7A985515, v0.0.0.6)'
    '7C2692FE8AEA7268793D7DA60F5C38CE50A84294' = 'Target Limited Edition disc (media 46B8BE6B, v0.0.0.7)'
}
$KnownSha = ($KnownShas.Keys | Sort-Object) -join ' or '
$BorrowSdk = "$env:SWS_BORROW_SDK"   # optional: folder of an already built ReXGlue SDK with the same pin and patches, used read-only
New-Item -ItemType Directory -Force $Logs, (Join-Path $Repo 'docs'), (Join-Path $Repo 'run') | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
Start-Transcript -Path (Join-Path $Logs "setup_$stamp.log") | Out-Null
# Under RecompLauncher (SWS_LAUNCHER=1, set by launcher\Install-SWS.ps1) each stage also prints a progress line.
$StageFrac = @{ '1' = 0.05; '2' = 0.10; '3' = 0.12; '4' = 0.45; '5' = 0.55; '6' = 0.99 }
function Step($t) {
    Write-Host "`n=== $t ===" -ForegroundColor Cyan
    if ($env:SWS_LAUNCHER -and $t -match '^(\d)' -and $StageFrac.ContainsKey($Matches[1])) {
        [Console]::Out.WriteLine('progress ' + ([double]$StageFrac[$Matches[1]]).ToString('0.00', [Globalization.CultureInfo]::InvariantCulture) + ' ' + ($t -replace '^\S+\s+', ''))
        [Console]::Out.Flush()
    }
}
function Fail($t) { Write-Host "STOP: $t" -ForegroundColor Red; try { Stop-Transcript | Out-Null } catch {}; exit 1 }
function Status($t) { Add-Content (Join-Path $Repo 'docs\STATUS.md') "- $(Get-Date -Format 'yyyy-MM-dd HH:mm') - $t" }

if (Get-Process $Proj -ErrorAction SilentlyContinue) { Fail 'The game is running. Close it before building.' }
if ((Get-Command git -ErrorAction SilentlyContinue) -and -not (Test-Path (Join-Path $Repo '.git'))) { Push-Location $Repo; git init -q 2>$null; Pop-Location }

# ---------- 1. extract ----------
Step '1/6 Extract ISO'
$xex = Join-Path $Game 'default.xex'
if (Test-Path $xex) { Write-Host "skip: already extracted to $Game" }
else {
    if (-not $Iso) { $Iso = Get-ChildItem $Root -Filter '*.iso' -ErrorAction SilentlyContinue | Sort-Object Length -Descending | Select-Object -First 1 -ExpandProperty FullName }
    if (-not $Iso -or -not (Test-Path -LiteralPath $Iso)) { Fail "No .iso in $Root. Pass -Iso <path>." }
    # tools\xiso.py (this repo, standard-library Python) reads the image; extract-xiso.exe is used when someone dropped it in.
    $xiso = Get-ChildItem (Join-Path $Tools 'extract-xiso') -Recurse -Filter 'extract-xiso.exe' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
    $pyx = (Get-Command python -ErrorAction SilentlyContinue).Source
    if (-not $pyx) { $pyx = (Get-Command py -ErrorAction SilentlyContinue).Source }
    if (-not $xiso -and -not $pyx) { Fail 'Python is needed to read the disc image (tools\xiso.py). Install Python 3 and run again.' }
    # Read into game.partial and rename when complete: a read that was cancelled or cut off must never look finished.
    $part = "$Game.partial"
    if (Test-Path $part) { Remove-Item $part -Recurse -Force }
    if (Test-Path $Game) { Remove-Item $Game -Recurse -Force }
    Write-Host "extracting $Iso -> $Game (4.6 GB, 41 files)"
    Push-Location $Repo
    $ErrorActionPreference = 'Continue'
    if ($xiso) { & $xiso -d $part -x $Iso | Select-Object -Last 3 }
    else { & $pyx (Join-Path $Tools 'xiso.py') $Iso $part | Select-Object -Last 2 }
    $code = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    Pop-Location
    if ($code -eq 0 -and (Test-Path (Join-Path $part 'default.xex'))) { Rename-Item -LiteralPath $part -NewName (Split-Path -Leaf $Game) }
    if ($code -ne 0 -or -not (Test-Path $xex)) { Fail 'Reading the disc image failed (no default.xex). Is it an Xbox 360 disc image of this game?' }
}

# ---------- 2. verify ----------
Step '2/6 Verify default.xex'
$sha = (Get-FileHash $xex -Algorithm SHA1).Hash
$shaOk = $KnownShas.ContainsKey($sha)
if ($shaOk) { Write-Host "default.xex sha1 $sha (known build: $($KnownShas[$sha]))" -ForegroundColor Green }
elseif ($env:SWS_LAUNCHER) {
    # A player's build: every address in this repo (function list, fixes, cheat menu) belongs to one disc build.
    Remove-Item $Game -Recurse -Force -ErrorAction SilentlyContinue
    Fail "Different disc version: default.xex sha1 $sha, this project supports $KnownSha only."
}
else { Write-Host "default.xex sha1 $sha is NOT the build the addresses in this repo were found on ($KnownSha). setjmp/longjmp will not be mapped automatically." -ForegroundColor Yellow }

# ---------- 3. SDK + init ----------
Step '3/6 ReXGlue SDK + init'
# Order: -Sdk <dir>  >  this repo's own copy (.deps\rexglue-sdk, once it exists or with -OwnSdk)  >  the TFU2 recomp's built copy.
# Borrowing is read-only: nothing is written into the TFU2 folder. Switch to -OwnSdk the day SWS needs its own SDK edit.
if (-not $Sdk) {
    $own = Join-Path $Repo '.deps\rexglue-sdk'
    $haveBorrow = [bool]$BorrowSdk -and (Test-Path (Join-Path $BorrowSdk 'out\install\win-amd64\lib\cmake\rexglue'))
    if ($OwnSdk -and -not (Test-Path (Join-Path $own '.git')) -and $haveBorrow) {
        # start from the TFU2 copy's source tree (already cloned and patched): no download. Its build output is not copied.
        Write-Host 'copying the TFU2 SDK source tree to .deps\rexglue-sdk (no download) ...'
        New-Item -ItemType Directory -Force $own | Out-Null
        # /XJ: skip links. The tree has dangling macOS-only symlinks (thirdparty\moltenvk) that make robocopy report exit 8+ for nothing.
        & robocopy $BorrowSdk $own /E /XJ /XD (Join-Path $BorrowSdk 'out') /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
        $rc = $LASTEXITCODE
        $need = @('.git\HEAD', 'CMakeLists.txt', 'CMakePresets.json', 'src\audio\xma_context.cpp', 'thirdparty\libmspack') | Where-Object { -not (Test-Path (Join-Path $own $_)) }
        if ($rc -ge 16 -or $need) { Fail "robocopy of the SDK failed (exit $rc; missing: $($need -join ', '))" }
        if ($rc -ge 8) { Write-Host "robocopy skipped some files (exit $rc) - the source tree is complete, continuing" }
    }
    if ($OwnSdk -or (Test-Path (Join-Path $own '.git')) -or -not $haveBorrow) {
        $Sdk = $own
        $ErrorActionPreference = 'Continue'
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Tools 'Get-Sdk.ps1')
        $gc = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        if ($gc -ne 0) { Fail 'Could not prepare the SDK (messages above). Fix and rerun; it resumes.' }
    } else { $Sdk = $BorrowSdk; Write-Host 'using the SDK already built for the TFU2 recomp (read-only)' }
}
if (-not (Test-Path (Join-Path $Sdk 'out\install\win-amd64\lib\cmake\rexglue'))) { Fail "No built SDK at $Sdk" }
Write-Host "SDK: $Sdk"
$rexDir = Join-Path $Sdk 'out\install\win-amd64\lib\cmake\rexglue'
$rex = Get-ChildItem (Join-Path $Sdk 'out') -Recurse -Depth 6 -Filter 'rexglue.exe' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
if (-not $rex) { Fail "rexglue.exe not found under $Sdk\out" }
. (Join-Path $Tools 'vsenv.ps1')
$ErrorActionPreference = 'Continue'   # PS 5.1 turns native stderr into terminating errors under 'Stop'; exit codes are checked instead

$manifest = Join-Path $App "${Proj}_manifest.toml"
if (-not (Test-Path (Join-Path $App 'CMakeLists.txt'))) {
    & $rex init --project-name $Proj --xex-path $xex --game-root $Game --project-root $App
    if ($LASTEXITCODE -ne 0) { Fail 'rexglue init failed (see transcript)' }
    Status "rexglue init (default.xex sha1 $sha, SDK $Sdk)"
} else { Write-Host 'skip: app already initialised' }
if (-not (Test-Path $manifest)) { Fail "manifest not found: $manifest" }

# our files on top of the template (each edit is applied once)
$src = Join-Path $App 'src'
if (-not (Test-Path (Join-Path $src 'crash_trace.cpp'))) { Copy-Item (Join-Path $Tools 'seed\crash_trace.cpp') $src }
$hdr = Join-Path $src "${Proj}_app.h"
if ((Test-Path $hdr) -and -not (Select-String -Path $hdr -Pattern 'BsInstallCrashTrace' -Quiet)) {
    $h = Get-Content $hdr -Raw
    $h = $h -replace '(#include <rex/rex_app.h>)', "`$1`r`n`r`nvoid BsInstallCrashTrace();   // crash_trace.cpp: symbolized host stack -> logs\crash_*.txt"
    $h = $h -replace '//\s*void OnPostInitLogging\(\) override \{\}', 'void OnPostInitLogging() override { BsInstallCrashTrace(); }'
    Set-Content $hdr $h -Encoding ASCII
    if (-not (Select-String -Path $hdr -Pattern 'override \{ BsInstallCrashTrace' -Quiet)) { Write-Host "WARN: could not hook OnPostInitLogging in $hdr - crash reporter not installed" -ForegroundColor Yellow }
}
$cm = Join-Path $App 'CMakeLists.txt'
$cmText = Get-Content $cm -Raw
if ($cmText -notmatch 'crash_trace') {
    $cmText = $cmText -replace "rexglue_setup_target\(\s*$Proj\s*\)", "rexglue_setup_target($Proj GPU_PLUGINS xenos)"
    $cmText = $cmText.TrimEnd() + @"


# --- sws additions (tools\Setup-SWSRecomp.ps1) ---
target_sources($Proj PRIVATE src/crash_trace.cpp)
# x86-64-v3 for the recompiled guest code; -ffp-contract=off keeps a*b+c as two roundings like the guest's fmul/fadd.
# Must be set on the recompiled object library as well as the app (TFU1 lesson).
target_compile_options($Proj PRIVATE -march=x86-64-v3 -ffp-contract=off)
if(TARGET ${Proj}_recomp)
    target_compile_options(${Proj}_recomp PRIVATE -march=x86-64-v3 -ffp-contract=off)
endif()
if(WIN32)
    target_link_libraries($Proj PRIVATE dbghelp)
endif()
"@
    Set-Content $cm $cmText -Encoding ASCII
    Write-Host 'CMakeLists: GPU_PLUGINS xenos, crash_trace.cpp, x86-64-v3, dbghelp'
}
# manifest: guest setjmp/longjmp (24-instruction masked match against TFU2's CRT routines 0x82FCC5F0 / 0x82FCCC70, one hit each)
$mt = Get-Content $manifest -Raw
if ($shaOk -and $mt -notmatch 'setjmp_address') {
    $ins = "# guest CRT setjmp/longjmp -> host ppc_setjmp/ppc_longjmp (tools\sigmatch.py against TFU2, unique 24-instruction hits)`r`nsetjmp_address = 0x82ECA0E0`r`nlongjmp_address = 0x82EC9C40`r`n"
    $rx = [regex]'(?m)^includes\s*=\s*\[\]\s*\r?\n'
    if ($rx.IsMatch($mt)) { $mt = $rx.Replace($mt, { param($m) $m.Value + "`r`n" + $ins }, 1) } else { Write-Host 'WARN: includes = [] not found in manifest; setjmp/longjmp not mapped' -ForegroundColor Yellow }
}
if ($mt -notmatch '\[entrypoint\.functions\]') { $mt = $mt.TrimEnd() + "`r`n`r`n[entrypoint.functions]`r`n" }
Set-Content $manifest $mt.TrimEnd() -Encoding ASCII

# ---------- 4. configure + codegen ----------
function Configure {
    cmake --preset $Preset "-Drexglue_DIR=$($rexDir -replace '\\','/')" 2>&1 | Tee-Object (Join-Path $Logs "configure_$stamp.log") | Out-Null
    if ($LASTEXITCODE -ne 0) { Pop-Location; Fail "configure failed: logs\configure_$stamp.log" }
}
function Codegen([string]$tag) {
    # TOML rejects duplicate keys (ReXGlue misreports it as "no [project] section"): drop repeated function entries
    $seen = @{}; $dedup = foreach ($l in (Get-Content $manifest)) {
        if ($l -match '^"(0x[0-9A-Fa-f]{8})"\s*=') { $k = $Matches[1].ToUpper(); if ($seen.ContainsKey($k)) { continue }; $seen[$k] = 1 }
        $l }
    Set-Content $manifest $dedup -Encoding ASCII
    for ($try = 1; $try -le 6; $try++) {
        $script:cgLog = Join-Path $Logs "codegen_${stamp}_$tag$try.log"
        cmake --build --preset $Preset --target "${Proj}_codegen" 2>&1 | Tee-Object $script:cgLog | Out-Null
        if ($LASTEXITCODE -eq 0) { return }
        # "0xTARGET from 0xSOURCE: b 0xTARGET ... - target not in any function" -> declare TARGET
        $targets = Select-String -Path $script:cgLog -Pattern '^\s*(0x8[0-9A-Fa-f]{7}) from 0x8[0-9A-Fa-f]{7}' | ForEach-Object {
            '0x' + $_.Matches[0].Groups[1].Value.Substring(2).ToUpper() } | Sort-Object -Unique
        $text = Get-Content $manifest -Raw
        $new  = @($targets | Where-Object { $text -notmatch [regex]::Escape("`"$_`"") })
        if ($new.Count -eq 0) { Pop-Location; Fail "codegen failed and no new addresses to add. Log: $($script:cgLog)" }
        Add-Content $manifest (@("# $(Get-Date -Format yyyy-MM-dd): codegen 'target not in any function' ($($new.Count))") + ($new | ForEach-Object { "`"$_`" = {}" }))
        Write-Host "codegen try $try failed; declared $($new.Count) branch targets, retrying" -ForegroundColor Yellow
        Status "codegen: declared $($new.Count) branch targets ($($new -join ' '))"
    }
    Pop-Location; Fail 'codegen still failing after 6 tries (newest logs\codegen_*.log).'
}
Step '4/6 Configure + codegen'
Push-Location $App
Configure
Codegen 'a'

# ---------- 4b. vtable-scan bulk import (once) ----------
# Scimitar has no RTTI outside Havok/std and thousands of 3-instruction virtual getters with no .pdata entry, so this import is
# large here: about 12,000 expected (TFU2: 131). Static estimate 2026-12-05: 12,325 candidates that are neither a .pdata start
# nor a direct branch target.
if (-not $NoImport -and -not (Select-String -Path $manifest -Pattern 'vtable-scan bulk import' -Quiet)) {
    Step '4b Vtable-scan import (functions only reached through pointers)'
    $py = (Get-Command python -ErrorAction SilentlyContinue).Source
    if (-not $py) { Write-Host 'WARN: python not on PATH - skipping the import. Expect "FATAL unregistered" at boot; install Python and rerun.' -ForegroundColor Yellow }
    else {
        & $py -c "import pefile, cryptography" 2>$null
        if ($LASTEXITCODE -ne 0) { & $py -m pip install --quiet pefile cryptography }
        Pop-Location
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Tools 'import_functions.ps1') -MaxNew 20000
        $ic = $LASTEXITCODE
        Push-Location $App
        if ($ic -ne 0) { Write-Host 'WARN: import_functions.ps1 failed (output above); continuing without it.' -ForegroundColor Yellow }
        else { Codegen 'b' }
    }
}
$unres = @(Select-String -Path $script:cgLog -Pattern 'Unresolved' -ErrorAction SilentlyContinue)
if ($unres.Count) {
    Write-Host "WARNING: $($unres.Count) 'Unresolved' lines in $($script:cgLog). Each one is a future crash (rule: a build must show 0)." -ForegroundColor Yellow
    $unres | Select-Object -First 10 | ForEach-Object { Write-Host "  $($_.Line)" }
    Status "codegen: $($unres.Count) Unresolved warnings in $(Split-Path $script:cgLog -Leaf)"
} else { Write-Host 'codegen: 0 Unresolved' -ForegroundColor Green }
Configure   # 0.10 only picks up generated sources.cmake at configure time

# ---------- 5. build ----------
$exe = Join-Path $App "out\build\$Preset\$Proj.exe"
if (-not $SkipBuild) {
    Step '5/6 Build (a few minutes on a fast PC, up to an hour on a slow one)'
    $sw = [Diagnostics.Stopwatch]::StartNew()
    cmake --build --preset $Preset 2>&1 | Tee-Object (Join-Path $Logs "build_$stamp.log") | Select-String -Pattern '^\[\d+/\d+\]|error' | ForEach-Object {
        if ($_.Line -match '^\[(\d+)/(\d+)\]') { if (([int]$Matches[1] % 20) -eq 0 -or $Matches[1] -eq $Matches[2]) { Write-Host $_.Line.Substring(0, [math]::Min(110, $_.Line.Length)) } } else { Write-Host $_.Line }
    }
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe)) { Pop-Location; Fail "build failed: logs\build_$stamp.log" }
    Write-Host "built in $([int]$sw.Elapsed.TotalMinutes) min" -ForegroundColor Green
    Status "build ok in $([int]$sw.Elapsed.TotalMinutes) min"
    $bin = Join-Path $Sdk 'out\install\win-amd64\bin'
    Copy-Item (Join-Path $bin 'rexruntime.dll'), (Join-Path $bin 'rexgpu-xenos.dll') (Split-Path $exe) -Force -ErrorAction SilentlyContinue
}
Pop-Location

# ---------- 6. first runs ----------
Step '6/6 Run'
try { Stop-Transcript | Out-Null } catch {}
if ((Test-Path $exe) -and -not $NoLaunch -and -not $SkipBuild) {
    if ($Play) { Start-Process powershell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$(Join-Path $Tools 'run.ps1')`"" }
    else {
        Write-Host 'Boot bring-up loop: runs 90 s, screenshots, declares missing functions, rebuilds, up to 6 rounds. Leave it alone.' -ForegroundColor Green
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Tools 'Run-SWS.ps1') -AddMissing -Loops 6
    }
}
Write-Host "`nDone." -ForegroundColor Green
exit 0
