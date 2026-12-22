# Install-SWS.ps1 - builds the Shaun White Snowboarding recomp from the player's own Xbox 360 disc image.
# Run by RecompLauncher through Prepare.cmd (-Launcher: no prompts, 'progress <0-1> <text>' lines on stdout),
# or by hand:  .\Prepare.cmd -Iso:D:\shaunwhite.iso
#
# What it does: finds or installs the build tools (portable Git, CMake, Ninja and Python; with -AcceptVsLicense
# also Visual Studio Build Tools and LLVM, one administrator prompt), downloads this project's source into
# <InstallDir>\src, then runs its tools\Setup-SWSRecomp.ps1: read the disc image, check default.xex, build the
# patched ReXGlue SDK, generate and compile the game. Writes <InstallDir>\sws_ready.txt when done.
# It never downloads game files. Exit codes: 0 ok, 2 no disc, 3 build tools missing or not installed,
# 4 build failed, 5 wrong disc version, 6 source download failed.
#
# Developer shortcut: a file <InstallDir>\sws_src.txt holding the path of an existing checkout makes the step use
# that folder instead of downloading the source (tools\Package-SWSLauncher.ps1 -Dev writes it).
param(
    [string]$InstallDir = $PSScriptRoot,
    [string]$Iso = '',
    [string]$Branch = 'main',
    [switch]$AcceptVsLicense,   # the player accepted Microsoft's licence: setup may install the Build Tools
    [switch]$Launcher
)
$ErrorActionPreference = 'Continue'   # native tools write to stderr; exit codes are checked by hand
try { [Console]::OutputEncoding = New-Object Text.UTF8Encoding($false) } catch {}   # the launcher reads this step's output as UTF-8
if (-not $InstallDir) { $InstallDir = $PSScriptRoot }
$RepoUrl = 'https://github.com/ihideandseek/SW-Snowboarding-Recomp.git'
$InstallDir = $InstallDir.TrimEnd('\', '/')
$Ready = Join-Path $InstallDir 'sws_ready.txt'
$Log   = Join-Path $InstallDir 'install.log'
function Progress([double]$f, [string]$t) {
    [Console]::Out.WriteLine('progress ' + $f.ToString('0.00', [Globalization.CultureInfo]::InvariantCulture) + ' ' + $t)
    [Console]::Out.Flush()
}
function Fail([string]$m, [int]$code) {
    [Console]::Out.WriteLine("ERROR: $m")
    Add-Content -LiteralPath $Log -Value "$(Get-Date -Format s) ERROR ($code): $m"
    exit $code
}
# Output of the build scripts: to the launcher, and into install.log so a player's report shows why a build failed.
function Relay([string]$m) { [Console]::Out.WriteLine($m); if ($m -notmatch '^progress ') { Add-Content -LiteralPath $Log -Value $m } }
function Note([string]$m) { [Console]::Out.WriteLine($m); Add-Content -LiteralPath $Log -Value "$(Get-Date -Format s) $m" }

New-Item -ItemType Directory -Force $InstallDir | Out-Null
Note "Install-SWS: InstallDir=$InstallDir Branch=$Branch Iso='$Iso'"

# ---- 0. leftovers of a setup that was cancelled or cut off ----
# The launcher ends the whole process tree on Cancel, so nothing gets to clean up after itself: git lock files and
# half-unpacked tool folders are cleared here, before anything else runs. (A developer checkout named by sws_src.txt
# is never touched: only folders inside InstallDir are.)
function Clear-GitLocks([string]$repo) {
    $g = Join-Path $repo '.git'
    if (Test-Path -LiteralPath $g -PathType Container) {
        Get-ChildItem -LiteralPath $g -Recurse -Force -File -Filter '*.lock' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    }
}
Clear-GitLocks (Join-Path $InstallDir 'src')
Clear-GitLocks (Join-Path $InstallDir 'src\.deps\rexglue-sdk')
$toolsDir = Join-Path $InstallDir 'tools'
if (Test-Path -LiteralPath $toolsDir) {
    Get-ChildItem -LiteralPath $toolsDir -Directory -Filter '*.partial' -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
}
# Unpack a downloaded tool beside its final folder and rename it when complete, so a cut-off unpack never looks finished.
function Expand-Tool([string]$zip, [string]$dir) {
    $part = "$dir.partial"
    New-Item -ItemType Directory -Force (Split-Path -Parent $dir) | Out-Null
    Remove-Item -LiteralPath $part -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive -LiteralPath $zip -DestinationPath $part -Force
    Rename-Item -LiteralPath $part -NewName (Split-Path -Leaf $dir)
}

# ---- 1. build tools: found, or installed here ----
# Git: a portable copy in <InstallDir>\tools\git (no administrator rights).
# Visual Studio 2022 Build Tools (C++) and LLVM/clang: the vendors' own installers, run once with administrator
# approval, and only when -AcceptVsLicense was passed (the launcher's "build tools" tick, or by hand).
Progress 0.01 'Checking build tools'
$ProgressPreference = 'SilentlyContinue'
try { [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12 } catch {}
$Tmp = if ($env:TEMP) { $env:TEMP } else { $InstallDir }
function Get-File([string]$url, [string]$dst) {
    Note "Downloading $url"
    Invoke-WebRequest -Uri $url -OutFile $dst -UseBasicParsing -Headers @{ 'User-Agent' = 'sws-setup' }
    if (-not (Test-Path -LiteralPath $dst) -or (Get-Item -LiteralPath $dst).Length -lt 100kb) { throw "download of $url is incomplete" }
}
function Get-Release([string]$repo, [string]$query) {
    Invoke-RestMethod -Uri "https://api.github.com/repos/$repo/releases$query" -Headers @{ 'User-Agent' = 'sws-setup' }
}

# -- Git --
$env:GIT_CONFIG_COUNT = '1'; $env:GIT_CONFIG_KEY_0 = 'core.longpaths'; $env:GIT_CONFIG_VALUE_0 = 'true'   # deep SDK folders under a long install path
$gitDir = Join-Path $InstallDir 'tools\git'
if (-not (Get-Command git -ErrorAction SilentlyContinue) -and (Test-Path (Join-Path $gitDir 'cmd\git.exe'))) { $env:Path = (Join-Path $gitDir 'cmd') + ';' + $env:Path }
if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Progress 0.01 'Downloading Git (portable)'
    try {
        $asset = (Get-Release 'git-for-windows/git' '/latest').assets | Where-Object { $_.name -match '^MinGit-[\d.]+-64-bit\.zip$' } | Select-Object -First 1
        if (-not $asset) { throw 'no MinGit 64-bit zip in the latest Git for Windows release' }
        $zip = Join-Path $Tmp $asset.name
        Get-File $asset.browser_download_url $zip
        Expand-Tool $zip $gitDir
        Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue
    } catch { Note "Git download failed: $($_.Exception.Message)" }
    if (Test-Path (Join-Path $gitDir 'cmd\git.exe')) { $env:Path = (Join-Path $gitDir 'cmd') + ';' + $env:Path }
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Fail 'Git could not be downloaded. Check your connection, or install Git (https://git-scm.com) and press Set Up again.' 3 }
}

# -- Visual Studio Build Tools and clang --
function ClangMajor([string]$exe) { $v = & $exe --version 2>$null | Select-Object -First 1; if ($v -match 'version (\d+)\.') { [int]$Matches[1] } else { 0 } }
function Find-Vs {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    & $vswhere -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
}
function Find-Clang([string]$vs) {
    # Same two places tools\vsenv.ps1 looks: the clang that comes with Visual Studio, then the standalone LLVM install.
    $cands = @()
    if ($vs) { $cands += (Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang.exe') }
    $cands += (Join-Path $env:ProgramFiles 'LLVM\bin\clang.exe')
    $cands | Where-Object { (Test-Path $_) -and (ClangMajor $_) -ge 20 } | Select-Object -First 1
}
function Quote([string]$x) { return [string][char]39 + $x.Replace([string][char]39, [string][char]39 + [string][char]39) + [string][char]39 }
$vs = Find-Vs
$clang = Find-Clang $vs
if (-not $vs -or -not $clang) {
    $need = @(); if (-not $vs) { $need += 'Visual Studio 2022 Build Tools (C++)' }; if (-not $clang) { $need += 'LLVM/clang 20 or newer' }
    if (-not $AcceptVsLicense) {
        [Console]::Out.WriteLine("This PC is missing: " + ($need -join ' and ') + ".")
        Fail 'Tick "Build tools" on the setup screen so setup can install them (or install them yourself), then press Set Up again.' 3
    }
    $vsExe = ''; $llvmExe = ''
    try {
        if (-not $vs) {
            Progress 0.02 'Downloading the Visual Studio Build Tools installer'
            $vsExe = Join-Path $Tmp 'vs_BuildTools.exe'
            Get-File 'https://aka.ms/vs/17/release/vs_BuildTools.exe' $vsExe
        }
        if (-not $clang) {
            Progress 0.02 'Downloading LLVM/clang'
            # Windows PowerShell hands the release list back as ONE object: unroll it before filtering.
            $all  = Get-Release 'llvm/llvm-project' '?per_page=40'
            $rels = @($all | ForEach-Object { $_ }) | Where-Object { $_.tag_name -match '^llvmorg-(\d+)\.\d+\.\d+$' -and -not $_.prerelease }
            $pick = $null
            foreach ($want in 23, 22, 21, 20) {     # 23 is the version this project is built and tested with
                $pick = $rels | Where-Object { $_.tag_name -match "^llvmorg-$want\." -and ($_.assets | Where-Object { $_.name -match '^LLVM-[\d.]+-win64\.exe$' }) } | Select-Object -First 1
                if ($pick) { break }
            }
            if (-not $pick) { throw 'no LLVM 20-23 Windows installer found in the LLVM releases' }
            $asset = $pick.assets | Where-Object { $_.name -match '^LLVM-[\d.]+-win64\.exe$' } | Select-Object -First 1
            $llvmExe = Join-Path $Tmp $asset.name
            Get-File $asset.browser_download_url $llvmExe
        }
    } catch { Fail "A build tool could not be downloaded ($($_.Exception.Message)). Check your connection and press Set Up again." 3 }

    # One elevated helper runs both installers, so Windows asks for approval once. It runs in a visible window
    # with the RemoteSigned policy (enough for a local file). Do not change either (antivirus false positives).
    $res  = Join-Path $Tmp 'sws_tools_result.txt'
    $help = Join-Path $Tmp 'sws_tools_admin.ps1'
    Remove-Item -LiteralPath $res -Force -ErrorAction SilentlyContinue
    $lines = @('$v = "-"; $l = "-"')
    if ($vsExe)   { $lines += '$p = Start-Process -FilePath ' + (Quote $vsExe) + ' -ArgumentList "--quiet --wait --norestart --nocache --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended" -Wait -PassThru; $v = $p.ExitCode' }
    if ($llvmExe) { $lines += '$p = Start-Process -FilePath ' + (Quote $llvmExe) + ' -ArgumentList "/S" -Wait -PassThru; $l = $p.ExitCode' }
    $lines += 'Set-Content -LiteralPath ' + (Quote $res) + ' -Value "vs=$v llvm=$l" -Encoding ASCII'
    Set-Content -LiteralPath $help -Value $lines -Encoding ASCII
    Progress 0.03 ('Installing ' + ($need -join ' and ') + ': approve the Windows prompt')
    $proc = $null
    try {
        $proc = Start-Process -FilePath 'powershell.exe' -Verb RunAs -PassThru -ErrorAction Stop `
                -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'RemoteSigned', '-File', ('"' + $help + '"'))
    } catch { $proc = $null }
    if (-not $proc) { Fail 'The build tools were not installed: the Windows administrator prompt was declined or could not be shown. Press Set Up again and approve it, or install the tools yourself.' 3 }
    $t0 = Get-Date
    while ($true) {
        $over = $false
        try { $over = $proc.HasExited } catch { $over = Test-Path -LiteralPath $res }   # no access to the elevated process: go by its result file
        if ($over -or (Test-Path -LiteralPath $res)) { break }
        if (((Get-Date) - $t0).TotalHours -gt 3) { break }
        Start-Sleep -Seconds 30
        Progress 0.03 ("Installing build tools, {0} min so far (10 to 40 is normal)" -f [int]((Get-Date) - $t0).TotalMinutes)
    }
    $codes = if (Test-Path -LiteralPath $res) { (Get-Content -LiteralPath $res -TotalCount 1) } else { 'no result file' }
    Note "Build tool installers finished: $codes  (Visual Studio: 0 or 3010 = ok)"
    Remove-Item -LiteralPath $help, $res -Force -ErrorAction SilentlyContinue
    if ($vsExe)   { Remove-Item -LiteralPath $vsExe -Force -ErrorAction SilentlyContinue }
    if ($llvmExe) { Remove-Item -LiteralPath $llvmExe -Force -ErrorAction SilentlyContinue }
    $vs = Find-Vs
    $clang = Find-Clang $vs
    $still = @(); if (-not $vs) { $still += 'Visual Studio 2022 Build Tools with the C++ workload' }; if (-not $clang) { $still += 'LLVM/clang 20 or newer (https://github.com/llvm/llvm-project/releases)' }
    if ($still) {
        [Console]::Out.WriteLine("Installer results: $codes")
        Fail ("Still missing after the install: " + ($still -join '; ') + ". Install it yourself (a restart may be needed), then press Set Up again.") 3
    }
}
# -- CMake and Ninja --
# Visual Studio only brings them with its "C++ CMake tools for Windows" component, which many Build Tools installs do
# not have (the dev PC had both from separate installs, which hid this). Portable copies, no administrator rights.
function Add-PortableTool([string]$name, [string]$repo, [string]$assetPattern, [string]$vsRel) {
    if (Get-Command $name -ErrorAction SilentlyContinue) { return }
    # Visual Studio's own copy: put its folder on PATH.
    if ($vs -and (Test-Path -LiteralPath ([IO.Path]::Combine($vs, $vsRel)))) { $env:Path = (Split-Path ([IO.Path]::Combine($vs, $vsRel))) + ';' + $env:Path; return }
    $dir = Join-Path $InstallDir "tools\$name"
    $exe = Get-ChildItem $dir -Recurse -Filter "$name.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $exe) {
        Progress 0.04 "Downloading $name (portable)"
        try {
            $asset = (Get-Release $repo '/latest').assets | Where-Object { $_.name -match $assetPattern } | Select-Object -First 1
            if (-not $asset) { throw "no Windows zip in the latest $name release" }
            $zip = Join-Path $Tmp $asset.name
            Get-File $asset.browser_download_url $zip
            Expand-Tool $zip $dir
            Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue
        } catch { Note "${name} download failed: $($_.Exception.Message)" }
        $exe = Get-ChildItem $dir -Recurse -Filter "$name.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    }
    if (-not $exe) { Fail "${name} is missing and could not be downloaded. Check your connection, or install ${name} and press Set Up again." 3 }
    $env:Path = $exe.DirectoryName + ';' + $env:Path
    Note "${name}: $($exe.FullName)"
}
Add-PortableTool 'cmake' 'Kitware/CMake' '^cmake-[\d.]+-windows-x86_64\.zip$' 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
Add-PortableTool 'ninja' 'ninja-build/ninja' '^ninja-win\.zip$' 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
# -- Python (the disc reader and one SDK patch are Python scripts, standard library only): portable copy when none is installed --
function Test-Python { try { $o = & python -c "print(6*7)" 2>$null; return ("$o".Trim() -eq '42') } catch { return $false } }
# A bare Windows has a "python" that only opens the Store: it must actually run.
if (-not (Test-Python)) {
    $pyDir = Join-Path $InstallDir 'tools\python'
    if (-not (Test-Path (Join-Path $pyDir 'python.exe'))) {
        Progress 0.04 'Downloading Python (portable)'
        try {
            $zip = Join-Path $Tmp 'python-embed.zip'
            Get-File 'https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip' $zip
            Expand-Tool $zip $pyDir
            Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue
        } catch { Note "Python download failed: $($_.Exception.Message)" }
    }
    if (-not (Test-Path (Join-Path $pyDir 'python.exe'))) { Fail 'Python is missing and could not be downloaded. Check your connection, or install Python 3 and press Set Up again.' 3 }
    $env:Path = $pyDir + ';' + $env:Path
    if (-not (Test-Python)) { Fail 'Python was downloaded but does not run. Install Python 3 (python.org) and press Set Up again.' 3 }
}
$env:Path = (Split-Path $clang) + ';' + $env:Path
Note "Build tools: git=$((Get-Command git).Source) vs=$vs clang=$clang"

# ---- 2. source ----
$Src = Join-Path $InstallDir 'src'
$dev = Join-Path $InstallDir 'sws_src.txt'
if (Test-Path $dev) {
    $Src = (Get-Content -LiteralPath $dev -TotalCount 1).Trim()
    if (-not (Test-Path (Join-Path $Src 'tools\Setup-SWSRecomp.ps1'))) { Fail "sws_src.txt points at '$Src', which is not an sws-recomp checkout." 6 }
    Note "Using the existing checkout $Src (sws_src.txt)"
} elseif (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'sws-bundle.zip')) {
    # A release download carries the project source as sws-bundle.zip (tools/Package-Release.sh), so a release always
    # builds its own source and never fetches newer code by itself (RecompLauncher: no self-update under the launcher).
    # It is unpacked into src only when its version differs; build output, the SDK and the game files are not in it.
    $bundle = Join-Path $PSScriptRoot 'sws-bundle.zip'
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($bundle)
    try {
        $entry = $zip.GetEntry('sws_bundled.txt')
        if (-not $entry) { Fail 'sws-bundle.zip has no sws_bundled.txt: the download is damaged. Install the game again.' 6 }
        $r = New-Object IO.StreamReader($entry.Open()); $want = $r.ReadLine().Trim(); $r.Close()
        $stampFile = Join-Path $Src 'sws_bundled.txt'
        $have = if (Test-Path -LiteralPath $stampFile) { (Get-Content -LiteralPath $stampFile -TotalCount 1).Trim() } else { '' }
        if ($have -ne $want -or -not (Test-Path (Join-Path $Src 'tools\Setup-SWSRecomp.ps1'))) {
            Progress 0.03 'Unpacking the project source'
            Note "Unpacking the bundled source ($want) into $Src"
            Remove-Item -LiteralPath $stampFile -Force -ErrorAction SilentlyContinue   # an unpack cut short is redone next time
            $sep = [IO.Path]::DirectorySeparatorChar
            $full = [IO.Path]::GetFullPath($Src).TrimEnd($sep) + $sep
            foreach ($e in $zip.Entries) {
                if ($e.Name -eq '' -or $e.FullName -eq 'sws_bundled.txt') { continue }
                $dst = [IO.Path]::GetFullPath((Join-Path $Src $e.FullName))
                if (-not $dst.StartsWith($full, [StringComparison]::OrdinalIgnoreCase)) { continue }
                New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
                $es = $e.Open(); $ms = New-Object IO.MemoryStream; $es.CopyTo($ms); $es.Close(); $data = $ms.ToArray()
                # An unchanged file keeps its date, so an update rebuilds only what changed.
                if ((Test-Path -LiteralPath $dst) -and (Get-Item -LiteralPath $dst -Force).Length -eq $data.Length -and
                    [Linq.Enumerable]::SequenceEqual([byte[]][IO.File]::ReadAllBytes($dst), [byte[]]$data)) { continue }
                [IO.File]::WriteAllBytes($dst, $data)
                [IO.File]::SetLastWriteTime($dst, [DateTime]::Now)   # zip times carry no time zone (see below)
            }
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $stampFile, $true)
        } else { Note "Bundled source $want is already unpacked" }
    } finally { $zip.Dispose() }
} elseif (Test-Path -LiteralPath (Join-Path $Src 'sws_bundled.txt')) {
    # SWS-Setup.exe unpacked the source it carries into src: nothing to download.
    Note "Using the source bundled with SWS-Setup.exe ($((Get-Content -LiteralPath (Join-Path $Src 'sws_bundled.txt') -TotalCount 1).Trim()))"
} else {
    Progress 0.03 'Downloading the project source'
    $env:GIT_TERMINAL_PROMPT = '0'   # never wait for a password in a windowless step
    # A download of the source that was cut off leaves a folder git cannot use. Nothing was built in it yet: start it again.
    if ((Test-Path -LiteralPath $Src) -and -not (Test-Path -LiteralPath (Join-Path $Src 'tools\Setup-SWSRecomp.ps1'))) {
        Note 'Removing an unfinished download of the source'
        Remove-Item -LiteralPath $Src -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path (Join-Path $Src '.git')) {
        git -C $Src fetch --tags origin
        if ($LASTEXITCODE -ne 0) { Fail 'Could not update the source (git fetch failed). Check your connection and access to the repository.' 6 }
    } else {
        git clone $RepoUrl $Src
        if ($LASTEXITCODE -ne 0) { Fail 'Could not download the source (git clone failed). Check your connection and access to the repository.' 6 }
    }
    git -C $Src checkout --force $Branch
    if ($LASTEXITCODE -ne 0) { Fail "Version '$Branch' was not found in the source." 6 }
    git -C $Src merge --ff-only "origin/$Branch" 2>$null | Out-Null   # a branch moves forward; a tag has nothing to merge
}
# Source files dated in the future make ninja regenerate build.ninja forever ("manifest 'build.ninja' still dirty
# after 100 tries"). Zip times carry no time zone, so source packed on a UTC machine and unpacked west of it lands
# hours ahead. Re-date any such file (not the SDK, the game files or build output, which this never unpacked).
$soon = (Get-Date).AddMinutes(2)
Get-ChildItem -LiteralPath $Src -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -notin @('.deps', 'game', 'game.partial', 'logs') } |
    ForEach-Object { if ($_.PSIsContainer) { Get-ChildItem -LiteralPath $_.FullName -Recurse -File -Force -ErrorAction SilentlyContinue } else { $_ } } |
    Where-Object { $_.LastWriteTime -gt $soon -and $_.FullName -notmatch '\\app\\out\\' } |
    ForEach-Object { try { $_.LastWriteTime = Get-Date } catch { } }
$bundled = Join-Path $Src 'sws_bundled.txt'
$commit = if (Test-Path -LiteralPath $bundled) { (Get-Content -LiteralPath $bundled -TotalCount 1).Trim() } else { (git -C $Src rev-parse HEAD 2>$null | Select-Object -First 1) }
$Exe  = Join-Path $Src 'app\out\build\win-amd64-relwithdebinfo\sws.exe'
$Game = Join-Path $Src 'game\default.xex'
$Run  = Join-Path $Src 'Play.cmd'

# ---- 3. already built from this source? ----
$stamp = "sws-recomp $commit"
if ((Test-Path $Ready) -and (Test-Path $Exe) -and (Test-Path $Game) -and (Test-Path $Run) -and
    ((Get-Content -LiteralPath $Ready -TotalCount 1) -eq $stamp)) {
    Progress 1 'Already built'
    exit 0
}
Remove-Item -LiteralPath $Ready -Force -ErrorAction SilentlyContinue   # a build cut short must never look finished

# ---- 4. game files ----
if (-not $Iso -and -not (Test-Path $Game)) { Fail 'No disc image was given.' 2 }
if ($Iso -and -not (Test-Path -LiteralPath $Iso)) { Fail "Disc image not found: $Iso" 2 }
if (Get-Process sws -ErrorAction SilentlyContinue) { Fail 'The game is running. Close it and run setup again.' 4 }

# ---- 5. extract, SDK, generate, build (the project's own setup script; finished stages are skipped) ----
$env:SWS_LAUNCHER = '1'
$a = @('-NoProfile', '-ExecutionPolicy', 'RemoteSigned', '-File', (Join-Path $Src 'tools\Setup-SWSRecomp.ps1'), '-NoLaunch')
if ($Iso) { $a += @('-Iso', $Iso) }
$script:wrongDisc = $false
$script:badImage = $false
& powershell @a 2>&1 | ForEach-Object { $l = "$_"; if ($l -match 'Different disc version') { $script:wrongDisc = $true }; if ($l -match 'Reading the disc image failed') { $script:badImage = $true }; Relay $l }
$setupCode = $LASTEXITCODE   # an earlier build's sws.exe may still be there, so its existence alone says nothing about this one
# "wrong-input <id> <reason>" sends the player back to the disc row on the launcher's setup screen with the reason.
if ($script:badImage) {
    [Console]::Out.WriteLine('wrong-input game That file could not be read as an Xbox 360 disc image of this game. Pick the .iso made from your own disc.')
    Fail 'The disc image could not be read.' 2
}
if ($script:wrongDisc) { [Console]::Out.WriteLine('wrong-input game This is a different version of the disc. This build needs the Xbox 360 retail or Target Limited Edition disc of Shaun White Snowboarding (no title update).') }
if ($script:wrongDisc) { Fail 'This is not the supported disc: the Xbox 360 retail disc (default.xex SHA-1 7C8D0274C61702246B099F4B4415FEF7FB9AE488) or Target Limited Edition disc (7C2692FE8AEA7268793D7DA60F5C38CE50A84294) of Shaun White Snowboarding is needed.' 5 }
if ($setupCode -ne 0 -or -not (Test-Path $Exe) -or -not (Test-Path $Game) -or -not (Test-Path $Run)) {
    Fail "The build did not finish. Logs: $(Join-Path $Src 'logs') (newest setup_*, codegen_* and build_* files)" 4
}
Set-Content -LiteralPath $Ready -Value $stamp -Encoding ASCII
Progress 1 'Ready to play'
exit 0
