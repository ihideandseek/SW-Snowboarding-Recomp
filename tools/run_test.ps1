# Runs the recompiled game for N seconds with stack sampling enabled and prints the log.
param([int]$Seconds = 20, [int]$Tail = 80, [switch]$Keep)
$bin = Join-Path $PSScriptRoot "..\build\cmake\bin" | Resolve-Path
Get-Process SWSBR -ErrorAction SilentlyContinue | Stop-Process -Force
$env:SWSBR_SAMPLE = "1"
$p = Start-Process -FilePath "$bin\SWSBR.exe" -WorkingDirectory $bin -PassThru
Start-Sleep $Seconds
"alive=$(-not $p.HasExited) exit=$($p.ExitCode) cpu=$([int]$p.TotalProcessorTime.TotalSeconds)s"
if (-not $Keep -and -not $p.HasExited) { $p | Stop-Process -Force }
$fs = [System.IO.File]::Open("$bin\swsbr.log", 'Open', 'Read', 'ReadWrite')
$sr = New-Object System.IO.StreamReader($fs)
$lines = $sr.ReadToEnd() -split "`n"
$sr.Close()
"log lines: $($lines.Count)"
$lines | Select-Object -Last $Tail
