# Shaun White Snowboarding recomp launcher. Each run writes logs\run_*.log (the newest one is the one to read after a problem).
#   -Scale 1..4      internal render scale. Default 2 = 2560x1440 (1 = the console's 1280x720; use it if the picture
#                    breaks or the frame rate drops)                -Profile x   use run\userdata_x (experiments)
#   -Aa fxaa|fxaa_extreme|none   edge smoothing on the final image (default fxaa).
#   -Readback none|fast|some|full   copy render-to-texture results back to guest memory. Try 'full' if the world is
#                    black while UI draws (TFU2 needed it: CPU-read exposure). Default none.
#   -Rov             exact render-target emulation in the pixel shader (slower). SR2 needed it for a black world.
#   -NoRptr          do not publish the GPU read pointer per packet (default on: TFU2 hung on a black window without it)
#   -Mnk             keyboard/mouse as the pad
#   -GpuDebug        D3D12 debug layer (slow); on 'device removed' the log gets the reason
#   -Diag            bigger log file
#   -NoXmaDiag       do not log the XMA voice table every 2 s (on by default while the music cut-out is being hunted;
#                    F9 > 'Mark in the log: the music just stopped' drops a marker)
#   -AudioDiag       audio layer logging at debug level
#   -NoXmaFix        own SDK only: turn the first music fix off (empty output ring, A/B test)
#   -NoXmaCarry      own SDK only: turn the second music fix off (split frame carried over a buffer change, A/B test)
#   -NoDareFix       turn the third music fix off (the game's stream feed throttle is written off when it can never clear)
#   -UserData <dir>  keep saves and settings in this folder instead of run\userdata (the launcher package uses it)
#   -Extra ...       extra switches passed straight to the game
#   -Upscale x       final picture filter: bilinear (default), cas (AMD sharpening) or fsr (AMD FidelityFX upscaling)
#   -Preset x        Play.cmd's start (sharp, fast, ultra, extreme or none when nothing was given): also use the settings made in the
#                    in-game menu (setup.ini). The setup tool passes everything itself and leaves this out.
#   -Tearing         show frames the moment they are done, even in the middle of a screen refresh: for variable refresh
#                    rate screens (G-Sync / FreeSync). Without it frames never tear.
#   -PreciseDepth    ignored (2026-12-21: the driver refuses the depth-only pipelines it needs, so parts of the picture went missing)
#   -Aniso 0..5      texture filtering: 0 off, 3 = 4x, 4 = 8x, 5 = 16x anisotropic (default)
#   -Cheat list      cheats applied on every start, as SWS_CHEAT: money,respect,unlock,powers,items,mtn,req is Base game + (unlock everything)
#                    (a SWS_CHEAT already set by Play.cmd is kept)
param([int]$Scale = 2, [ValidateSet('none','fxaa','fxaa_extreme')][string]$Aa = 'fxaa', [string]$Profile = '', [ValidateSet('none','fast','some','full')][string]$Readback = 'none',
      [switch]$Rov, [switch]$NoRptr, [switch]$Mnk, [switch]$GpuDebug, [switch]$Diag, [switch]$NoXmaDiag, [switch]$AudioDiag, [switch]$NoXmaFix, [switch]$NoXmaCarry, [switch]$NoDareFix, [string]$UserData = '', [string[]]$Extra = @(), [string]$Cheat = '',
      [ValidateSet('bilinear','cas','fsr')][string]$Upscale = 'bilinear', [ValidateRange(0,5)][int]$Aniso = 5,
      [switch]$PreciseDepth, [switch]$Tearing, [string]$Preset = '')
$Repo = Split-Path -Parent $PSScriptRoot
# Started with Play.cmd (RecompLauncher, or by hand): the in-game menu keeps its start settings in setup.ini, which only the
# setup tool used to read, so changes made in the menu never applied. The picture preset and Base game + can be set in
# the launcher as well as in the menu: whichever was changed last counts (launcher_* remembers the launcher's last choice).
if ($Preset -and $env:LOCALAPPDATA) {
    try {
        $iniFile = Join-Path $env:LOCALAPPDATA 'SWSBR\setup.ini'
        $ini = [ordered]@{}
        if (Test-Path -LiteralPath $iniFile) { foreach ($l in [IO.File]::ReadAllLines($iniFile)) { $e = $l.IndexOf('='); if ($e -gt 0) { $ini[$l.Substring(0, $e)] = $l.Substring($e + 1) } } }
        $scales = @{ fast = 1; sharp = 2; ultra = 3; extreme = 4 }
        $unlockNow = if ("$env:SWS_CHEAT" -match 'unlock') { '1' } else { '0' }
        if ($scales.ContainsKey($Preset) -and $ini['launcher_picture'] -ne $Preset) { $ini['picture'] = $Preset; $ini['launcher_picture'] = $Preset }
        if ($scales.ContainsKey($Preset) -and $ini['launcher_unlock'] -ne $unlockNow) { $ini['unlock'] = $unlockNow; $ini['launcher_unlock'] = $unlockNow }
        if ($scales.ContainsKey("$($ini['picture'])")) { $Scale = $scales["$($ini['picture'])"] }
        if (@('none', 'fxaa', 'fxaa_extreme') -contains $ini['aa']) { $Aa = $ini['aa'] }
        if (@('bilinear', 'cas', 'fsr') -contains $ini['upscale']) { $Upscale = $ini['upscale'] }
        if ("$($ini['aniso'])" -match '^[0-5]$') { $Aniso = [int]$ini['aniso'] }
        if ($ini['tearing'] -eq '1') { $Tearing = $true }
        if ($ini['mnk'] -eq '1') { $Mnk = $true }
        if ($ini['unlock'] -eq '1') { $Cheat = 'money,respect,unlock,powers,items,mtn,req' } elseif ($unlockNow -eq '1') { $env:SWS_CHEAT = '' }
        New-Item -ItemType Directory -Force (Split-Path -Parent $iniFile) | Out-Null
        [IO.File]::WriteAllLines($iniFile, [string[]]@($ini.Keys | ForEach-Object { "$_=$($ini[$_])" }))
    } catch { Write-Host "menu settings not read: $($_.Exception.Message)" }
}
$t    = Get-Date -Format 'yyyyMMdd_HHmmss'
$exe  = Join-Path $Repo 'app\out\build\win-amd64-relwithdebinfo\sws.exe'
$log  = Join-Path $Repo "logs\run_$t.log"
$udr  = if ($UserData) { $UserData.TrimEnd('\', '/') } else { Join-Path $Repo ('run\userdata' + $(if ($Profile) { "_$Profile" } else { '' })) }
$freshSaves = $UserData -and -not (Test-Path -LiteralPath $udr)   # a new install: Restore-Saves below
New-Item -ItemType Directory -Force $udr, (Join-Path $Repo 'logs') | Out-Null
$a = @('--gpu_plugin','xenos','--game_data_root',(Join-Path $Repo 'game'),'--log_file',$log,'--log_flush_interval','1',
       "--resolution_scale=$Scale", "--anisotropic_override=$Aniso",
       # Bigger texture cache (SDK default 384 / 768 MB): at 2x-3x resolution textures in view may be thrown out and
       # reloaded (suspected cause of the blinking bindings and some hitches). Any card the higher picture settings make sense on has the memory.
       "--texture_cache_memory_limit_soft=1024", "--texture_cache_memory_limit_hard=2048", '--user_data_root', $udr) + $Extra
# The SDK presents with DXGI_PRESENT_ALLOW_TEARING unless told not to. Off, the newest finished frame is shown at each
# refresh: no tearing, and the game still does not wait for the screen.
if (-not $Tearing) { $a += @('--d3d12_allow_variable_refresh_rate_and_tearing=false') }
# Always note long frames and the frame rate in the log (a line per event), so a stutter can be looked up afterwards.
if (-not ($Extra -match 'hitch_log_ms')) { $a += @('--hitch_log_ms=50') }
if ($Upscale -ne 'bilinear') { $a += @("--present_effect=$Upscale") }
if ($Aa -ne 'none') { $a += @("--swap_post_effect=$Aa") }   # anti-aliasing on the final image (same switch the TFU2 recomp uses)
if (-not $NoRptr) { $a += @('--rptr_writeback_per_packet=true') }   # SDK cvar from tools\Patch-SdkRptr.ps1
if ($Readback -ne 'none') { $a += @("--readback_resolve=$Readback", '--d3d12_readback_resolve=true') }
if ($Rov) { $a += @('--render_target_path_d3d12=rov') }
if ($Mnk) { $a += @('--mnk_mode=true') }
if ($GpuDebug) { $a += @('--d3d12_debug=true') }
if ($Diag -or $AudioDiag) { $a += @('--log_max_file_size_mb=200') }
$cheatEnv = $env:SWS_CHEAT
Get-ChildItem Env: | Where-Object { $_.Name -like 'SWS_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
if ($Cheat) { $env:SWS_CHEAT = $Cheat } elseif ($cheatEnv) { $env:SWS_CHEAT = $cheatEnv }
if (-not $NoXmaDiag) { $env:SWS_XMA_DIAG = '2'; $env:SWS_STATUS = '10' }
if ($AudioDiag) { $env:SWS_AUDIO_DIAG = '1' }
if ($NoDareFix) { $env:SWS_DARE_FIX = '0' }
# The music cut-out fix lives in this repo's own SDK copy (Setup-SWSRecomp.ps1 -OwnSdk). -NoXmaFix turns it off for an A/B test.
$ownSdk = Test-Path (Join-Path $Repo '.deps\rexglue-sdk\out\install\win-amd64\bin\rexruntime.dll')
if ($ownSdk -and $NoXmaFix) { $a += @('--xma_empty_ring_fix=false') }
if ($ownSdk -and $NoXmaCarry) { $a += @('--xma_split_frame_carry=false') }
"args: $($a -join ' ')" | Set-Content ($log + '.args.txt')
Set-Location $Repo   # crash_trace.cpp writes logs\crash_*.txt relative to the working dir
# Start-Process joins an argument list with plain spaces, so a path with a space in it (D:\SWS Recomp\...) reached the
# game in pieces ("--game_data_root does not exist: D:\SWS"). Quote every argument that has a space.
$argLine = ($a | ForEach-Object { if ("$_" -match '\s') { '"' + "$_".TrimEnd('\') + '"' } else { "$_" } }) -join ' '
# Saves are copied to save-backups before the game starts and after it closes, when they changed. An installed game's
# backups live in %LOCALAPPDATA%\SWSBR, outside the game folder, so deleting or reinstalling the game keeps them, and a
# new install starts from the newest one. The setup tool's SAVES button restores any of them. A backup problem never
# stops the game.
$backupRoot = if ($UserData -and $env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA 'SWSBR\save-backups' } else { Join-Path (Split-Path -Parent $udr) 'save-backups' }
function Restore-Saves {
    try {
        if (-not (Test-Path -LiteralPath $backupRoot)) { return }
        $b = Get-ChildItem -LiteralPath $backupRoot -Directory | Where-Object { $_.Name -match '^\d{8}_\d{6}' -and (Test-Path -LiteralPath (Join-Path $_.FullName 'files.txt')) } | Sort-Object Name | Select-Object -Last 1
        if (-not $b) { return }
        Get-ChildItem -LiteralPath (Join-Path $b.FullName 'saves') | Copy-Item -Destination $udr -Recurse -Force
        "new install: saves brought back from $($b.FullName)" | Add-Content ($log + '.args.txt')
    } catch { "saves could not be brought back: $($_.Exception.Message)" | Add-Content ($log + '.args.txt') }
}
function Backup-Saves([string]$when) {
    try {
        $files = @(Get-ChildItem -LiteralPath $udr -Directory | Where-Object { $_.Name -ne 'cache' } | Get-ChildItem -Recurse -File)
        if (-not $files.Count) { return }
        $sig = ($files | Sort-Object FullName | ForEach-Object { $_.FullName.Substring($udr.Length) + '=' + (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA1).Hash }) -join "`n"
        $root = $backupRoot
        $old = @(if (Test-Path -LiteralPath $root) { Get-ChildItem -LiteralPath $root -Directory | Where-Object { $_.Name -match '^\d{8}_\d{6}' } | Sort-Object Name })
        if ($old.Count) {
            $last = Join-Path $old[-1].FullName 'files.txt'
            if ((Test-Path -LiteralPath $last) -and ([IO.File]::ReadAllText($last) -eq $sig)) { return }
        }
        $to = Join-Path $root ((Get-Date -Format 'yyyyMMdd_HHmmss') + "_$when")
        foreach ($f in $files) {
            $d = Join-Path $to ('saves' + $f.FullName.Substring($udr.Length))
            New-Item -ItemType Directory -Force (Split-Path -Parent $d) | Out-Null
            Copy-Item -LiteralPath $f.FullName -Destination $d
        }
        [IO.File]::WriteAllText((Join-Path $to 'files.txt'), $sig)   # last: a backup without it was cut short
        if ($old.Count -ge 40) { $old | Select-Object -First ($old.Count - 39) | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force } }
    } catch { "save backup failed: $($_.Exception.Message)" | Add-Content ($log + '.args.txt') }
}
if ($freshSaves) { Restore-Saves }
Backup-Saves 'before'
$p = Start-Process $exe -ArgumentList $argLine -WorkingDirectory $Repo -PassThru
$p.WaitForExit()
Backup-Saves 'after'
"exit code: $($p.ExitCode)" | Add-Content ($log + '.args.txt')
# A crash on a function the recompiler never saw ("FATAL ... unregistered function at guest address X") is fixed by declaring X.
# Do that here so the next rebuild already has it.
$man = Join-Path $Repo 'app\sws_manifest.toml'
$bad = @(Select-String -Path $log -Pattern 'unregistered function at guest address (0x[0-9A-Fa-f]{8})' -ErrorAction SilentlyContinue | ForEach-Object { '0x' + $_.Matches[0].Groups[1].Value.Substring(2).ToUpper() } | Sort-Object -Unique)
if ($bad.Count) {
    $mt = Get-Content $man -Raw
    $new = @($bad | Where-Object { $mt -notmatch [regex]::Escape("`"$_`"") })
    if ($new.Count) {
        Add-Content $man (@("# $(Get-Date -Format 'yyyy-MM-dd HH:mm'): found at runtime (unregistered, tools\run.ps1)") + ($new | ForEach-Object { "`"$_`" = {}" }))
        Add-Content (Join-Path $Repo 'docs\STATUS.md') "- $(Get-Date -Format 'yyyy-MM-dd HH:mm') - runtime FATAL unregistered -> declared $($new -join ' ') (run.ps1)"
        Write-Host "`nThe game stopped on a function the recompiler had not seen: $($new -join ' ')." -ForegroundColor Yellow
        Write-Host 'It is now declared. Rebuild and play again:' -ForegroundColor Yellow
        Write-Host '  powershell -ExecutionPolicy Bypass -File .\tools\Setup-SWSRecomp.ps1 -NoLaunch; powershell -ExecutionPolicy Bypass -File .\tools\run.ps1' -ForegroundColor Yellow
    }
}
