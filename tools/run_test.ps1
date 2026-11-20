# Runs the recompiled game for N seconds with stack sampling enabled and prints the log.
#   -Keys 13,32 -KeyAt 25 sends those virtual-key codes (Enter, Space, ...) to the game window, 3 s apart.
param([int]$Seconds = 20, [int]$Tail = 80, [switch]$Keep, [int[]]$Keys = @(), [int]$KeyAt = 25)
$bin = Join-Path $PSScriptRoot "..\build\cmake\bin" | Resolve-Path

function Stop-Game($proc) {
    # the object Start-Process returns sometimes cannot kill the game ("access denied"); look the process
    # up again by id for each attempt and fall back to taskkill
    $id = $proc.Id
    for ($i = 0; $i -lt 10; $i++) {
        $live = Get-Process -Id $id -ErrorAction SilentlyContinue
        if (-not $live) { return }
        try { $live.Kill(); $live.WaitForExit(1000) | Out-Null } catch { taskkill /F /PID $id 2>&1 | Out-Null; Start-Sleep -Milliseconds 500 }
    }
}

Get-Process SWSBR -ErrorAction SilentlyContinue | ForEach-Object { Stop-Game $_ }
$env:SWSBR_SAMPLE = "1"
$p = Start-Process -FilePath "$bin\SWSBR.exe" -WorkingDirectory $bin -PassThru
# finally also runs when a caller stops the pipeline early (e.g. "| Select-Object -First 1")
try {
if ($Keys.Count) {
    Start-Sleep ([Math]::Min($KeyAt, $Seconds))
    $shot = Join-Path $env:TEMP "swsbr_key.png"
    foreach ($k in $Keys) { & (Join-Path $PSScriptRoot "screenshot.ps1") -Title "PC Recomp" -Out $shot -Key $k | Out-Null; Start-Sleep 3 }
    Start-Sleep ([Math]::Max(0, $Seconds - $KeyAt - 3 * $Keys.Count))
} else {
    Start-Sleep $Seconds
}
"alive=$(-not $p.HasExited) exit=$($p.ExitCode) cpu=$([int]$p.TotalProcessorTime.TotalSeconds)s"
} finally {
    if (-not $Keep) { Stop-Game $p }
}
$fs = [System.IO.File]::Open("$bin\swsbr.log", 'Open', 'Read', 'ReadWrite')
$sr = New-Object System.IO.StreamReader($fs)
$lines = $sr.ReadToEnd() -split "`n"
$sr.Close()
"log lines: $($lines.Count)"
$lines | Select-Object -Last $Tail
