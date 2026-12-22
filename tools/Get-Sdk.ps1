# Get-Sdk.ps1 - download the ReXGlue SDK, apply this project's patches and build it.
# Used by Play.ps1 when no built SDK is found. Re-runnable: finished steps are skipped.
#   .\tools\Get-Sdk.ps1                    # -> <repo>\.deps\rexglue-sdk  (git-ignored)
#   .\tools\Get-Sdk.ps1 -Dest D:\sdk\rex   # somewhere else
# Needs git, Visual Studio 2022 C++ tools and clang 20+. First run: about 30-60 minutes and several GB.
# The SDK is pinned to the exact commit the patch was made against (sdk\BASE_COMMIT.txt).
param([string]$Dest = '')
$ErrorActionPreference = 'Continue'   # native tools write progress to stderr; we check exit codes ourselves
$Repo  = Split-Path -Parent $PSScriptRoot
$Patch = Join-Path $Repo 'sdk\rexglue-tfu.patch'
$Base  = (Get-Content (Join-Path $Repo 'sdk\BASE_COMMIT.txt') -TotalCount 1).Trim()
$Url   = 'https://github.com/rexglue/rexglue-sdk.git'
if (-not $Dest) { $Dest = Join-Path $Repo '.deps\rexglue-sdk' }
$Done  = Join-Path $Dest 'out\install\win-amd64\lib\cmake\rexglue\rexglueConfig.cmake'
$Mark  = Join-Path $Dest '.tfu_patch_applied'
function Stop-With($msg) { Write-Host "STOP (SDK): $msg" -ForegroundColor Red; exit 1 }
function Step($t) { Write-Host "`n--- SDK: $t ---" -ForegroundColor Cyan }

# Git for Windows checks a symlink out as a small text file holding the target path, unless symlinks are enabled
# (Developer Mode or core.symlinks=true). The SDK's libmspack has some (cabextract/mspack/lzxd.c -> ../../libmspack/...),
# and clang then fails on "../../libmspack/mspack/lzxd.c" as source code. Replace each such stub with what it points to.
function Repair-Symlinks([string]$root) {
    $repos = @($root) + @(git -C $root submodule foreach --recursive --quiet 'echo $displaypath' 2>$null | ForEach-Object { Join-Path $root $_ })
    $fixed = 0
    for ($pass = 0; $pass -lt 3; $pass++) {   # a link to another link resolves on the next pass
        foreach ($r in $repos) {
            foreach ($line in @(git -C $r ls-files -s 2>$null)) {
                if ($line -notmatch '^120000 \S+ \d+\t(.+)$') { continue }
                $link = Join-Path $r $Matches[1]
                if (-not (Test-Path -LiteralPath $link -PathType Leaf)) { continue }
                $item = Get-Item -LiteralPath $link -Force
                if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }   # a real symlink: fine
                if ($item.Length -gt 1024) { continue }                                       # already the real file
                $target = (Get-Content -LiteralPath $link -Raw).Trim()
                if (-not $target -or $target -match '[\r\n]') { continue }
                $src = [IO.Path]::GetFullPath((Join-Path (Split-Path -Parent $link) $target))
                if (Test-Path -LiteralPath $src -PathType Leaf) {
                    if ((Get-Item -LiteralPath $src).Length -le 1024 -and (Get-Content -LiteralPath $src -Raw).Trim() -eq $target) { continue }
                    Copy-Item -LiteralPath $src -Destination $link -Force; $fixed++
                } elseif (Test-Path -LiteralPath $src -PathType Container) {
                    Remove-Item -LiteralPath $link -Force
                    Copy-Item -LiteralPath $src -Destination $link -Recurse -Force; $fixed++
                }
            }
        }
    }
    if ($fixed) { Write-Host "replaced $fixed symlink stub(s) with the files they point to" }
}

# sws: with -OwnSdk this repo keeps its OWN SDK copy: tfu patch + tools\Patch-SdkRptr.ps1 + tools\Patch-SdkXma.ps1 (the TFU2 copy is left alone)
$SdkRev = '6-sws4'   # bump when tools\Patch-SdkRptr.ps1 gains an edit: forces an incremental SDK rebuild
$RptrBuilt = Join-Path $Dest '.tfu2_rptr_built'
$haveRev = if (Test-Path $RptrBuilt) { (Get-Content $RptrBuilt -TotalCount 1).Trim() } else { '' }
if ((Test-Path $Done) -and $haveRev -eq $SdkRev) { Write-Host "SDK already built: $Dest"; exit 0 }
if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Stop-With 'git is not installed (winget install Git.Git).' }
if (-not (Test-Path $Patch)) { Stop-With "missing $Patch" }

# Leftovers of a run that was cancelled or cut off: git lock files, and a download git cannot use.
if (Test-Path (Join-Path $Dest '.git')) {
    Get-ChildItem -LiteralPath (Join-Path $Dest '.git') -Recurse -Force -File -Filter '*.lock' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    if (-not (Test-Path $Mark)) {
        git -C $Dest rev-parse --verify --quiet "$Base^{commit}" 2>$null | Out-Null
        if ($LASTEXITCODE -ne 0) {
            Write-Host 'unfinished SDK download found: starting it again'
            Remove-Item -LiteralPath $Dest -Recurse -Force -ErrorAction SilentlyContinue
            if (Test-Path -LiteralPath $Dest) { cmd /c rd /s /q $Dest 2>$null }
        }
    }
}

if (-not (Test-Path (Join-Path $Dest '.git'))) {
    Step "download ($Url)"
    New-Item -ItemType Directory -Force (Split-Path -Parent $Dest) | Out-Null
    git clone $Url $Dest
    if ($LASTEXITCODE -ne 0) { Stop-With 'git clone failed.' }
}
Push-Location $Dest
try {
    if (-not (Test-Path $Mark)) {
        Step "pin to $Base"
        git checkout --force $Base
        if ($LASTEXITCODE -ne 0) { Stop-With "commit $Base not found in the SDK repo." }
        git clean -fdq   # files a cut-off patch step left behind; the tree was never built at this point
        git submodule update --init --recursive
        if ($LASTEXITCODE -ne 0) { Stop-With 'downloading the SDK submodules failed. Run again to resume.' }
        Step 'apply tfu patch'
        git apply --check $Patch
        if ($LASTEXITCODE -ne 0) { Stop-With 'the patch does not apply to this SDK commit.' }
        git apply $Patch
        if ($LASTEXITCODE -ne 0) { Stop-With 'git apply failed.' }
        Set-Content $Mark $Base -Encoding ASCII
    } else { Write-Host 'patch already applied' }

    Step 'symlinks'
    Repair-Symlinks $Dest
    Step 'tfu2 read-pointer patch'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo 'tools\Patch-SdkRptr.ps1') -Sdk $Dest
    if ($LASTEXITCODE -eq 1) { Stop-With 'tools\Patch-SdkRptr.ps1 could not be applied.' }
    Step 'sws XMA empty-ring patch'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo 'tools\Patch-SdkXma.ps1') -Sdk $Dest
    if ($LASTEXITCODE -eq 1) { Stop-With 'tools\Patch-SdkXma.ps1 could not be applied.' }
    Step 'sws shader status export'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo 'tools\Patch-SdkShaderStatus.ps1') -Sdk $Dest
    if ($LASTEXITCODE -eq 1) { Stop-With 'tools\Patch-SdkShaderStatus.ps1 could not be applied.' }
    Step 'sws graphics patch (CAS / FSR filters, even frame clock, frame stats)'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo 'tools\Patch-SdkGraphics.ps1') -Sdk $Dest
    if ($LASTEXITCODE -eq 1) { Stop-With 'tools\Patch-SdkGraphics.ps1 could not be applied.' }
    . (Join-Path $Repo 'tools\vsenv.ps1')   # Visual Studio environment + clang 20+ (throws with a clear message if missing)
    $ErrorActionPreference = 'Continue'
    Step 'configure'
    cmake --preset win-amd64
    if ($LASTEXITCODE -ne 0) { Stop-With 'cmake configure failed.' }
    Step 'build (Release) - this is the long part'
    cmake --build --preset win-amd64-release
    if ($LASTEXITCODE -ne 0) { Stop-With 'SDK build failed.' }
    Step 'install'
    cmake --install (Join-Path $Dest 'out\build\win-amd64') --config Release
    if ($LASTEXITCODE -ne 0) { Stop-With 'SDK install failed.' }
    # The SDK's install step registers itself in the per-user CMake package registry (HKCU). This project always
    # passes the SDK's path explicitly, so that entry is taken out again: nothing stays outside the project's folder.
    $rk = 'HKCU:\Software\Kitware\CMake\Packages\rexglue'
    if (Test-Path $rk) {
        $pfx = ((Join-Path $Dest 'out\install\win-amd64') -replace '\\', '/').TrimEnd('/')
        $props = Get-ItemProperty -Path $rk
        foreach ($n in @((Get-Item -Path $rk).Property)) {
            $val = ("" + $props.$n) -replace '\\', '/'
            if ($val.TrimEnd('/') -ieq $pfx) { Remove-ItemProperty -Path $rk -Name $n -ErrorAction SilentlyContinue }
        }
    }
} finally { Pop-Location }
Set-Content $RptrBuilt $SdkRev -Encoding ASCII
if (-not (Test-Path $Done)) { Stop-With "build finished but $Done is missing." }
Write-Host "SDK ready: $Dest" -ForegroundColor Green
exit 0
