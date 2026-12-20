# Patch-SdkXma.ps1 - Shaun White's own change to its private ReXGlue SDK copy (.deps\rexglue-sdk). Idempotent.
# Adds cvars xma_empty_ring_fix and xma_split_frame_carry (both default true) to the XMA decoder.
# Why (docs\STATUS.md 2026-12-06): XmaContext::Work ends with "if (output_rb.empty()) output_buffer_valid = 0". The ring is
# "empty" when read offset == write offset, which is true both when the decoder has just FILLED the ring (correct: wait for the
# game to drain it) and when the game has drained everything and this call decoded NOTHING because the stream was starved
# (frame continues in the next input buffer, which the game has not supplied yet: error_status 4). In the second case the
# decoder switched its own output off, Work() then returns at the top forever, the game never sees new samples and never
# feeds the stream again: a streamed voice (music) goes silent for good. Seen in the voice table as  v10 o0 ... p1/1 ... e4
# frozen for minutes. Fix: only switch the output off when this call actually wrote blocks.
# Exit code: 0 = already applied, 10 = applied now (SDK must be rebuilt), 1 = could not apply.
param([Parameter(Mandatory = $true)][string]$Sdk)
$f = Join-Path $Sdk 'src\audio\xma_context.cpp'
if (-not (Test-Path $f)) { Write-Host "Patch-SdkXma: $f not found" -ForegroundColor Red; exit 1 }
$s = [IO.File]::ReadAllText($f)
$did = $false
if ($s -notmatch 'xma_empty_ring_fix') {
$nl = if ($s -match "`r`n") { "`r`n" } else { "`n" }
$rx1 = [regex]'#include <rex/audio/xma/helpers\.h>\r?\n'
$rx2 = [regex]'(?m)^namespace rex::audio \{\r?\n'
$rx3 = [regex]'(  while \(remaining_subframe_blocks_in_output_buffer_ >= minimum_subframe_decode_count\) \{\r?\n    Decode\(&data\);)'
$rx4 = [regex]'  if \(output_rb\.empty\(\)\) \{\r?\n    data\.output_buffer_valid = 0;\r?\n  \}\r?\n'
foreach ($rx in $rx1, $rx2, $rx3, $rx4) { if ($rx.Matches($s).Count -lt 1) { Write-Host "Patch-SdkXma: anchor not found: $rx" -ForegroundColor Red; exit 1 } }
if ($rx3.Matches($s).Count -ne 1 -or $rx4.Matches($s).Count -ne 1) { Write-Host 'Patch-SdkXma: Work() anchors not unique' -ForegroundColor Red; exit 1 }
$add1 = '#include <rex/audio/xma/helpers.h>' + $nl + '#include <rex/cvar.h>' + $nl
$add2 = 'REXCVAR_DEFINE_BOOL(xma_empty_ring_fix, true, "Audio",' + $nl +
        '                    "sws: keep an XMA output buffer valid when a starved decode wrote nothing into an empty ring");' + $nl + $nl +
        'namespace rex::audio {' + $nl
$add3 = '  const int32_t sws_blocks_before = remaining_subframe_blocks_in_output_buffer_;' + $nl
$add4 = @(
    '  // sws: read offset == write offset means "full" only if this call wrote something. If nothing was written the game',
    '  // has drained the ring and the stream is starved; switching the output off here would stop the voice for good.',
    '  const bool sws_wrote = remaining_subframe_blocks_in_output_buffer_ != sws_blocks_before;',
    '  if (output_rb.empty()) {',
    '    if (sws_wrote || !REXCVAR_GET(xma_empty_ring_fix)) {',
    '      data.output_buffer_valid = 0;',
    '    } else {',
    '      static std::atomic<uint32_t> sws_kept{0};',
    '      const uint32_t sws_n = ++sws_kept;',
    '      if (sws_n <= 20 || (sws_n % 1000) == 0) {',
    '        REXAPU_INFO("XmaContext {}: starved with an empty output ring, output kept valid (xma_empty_ring_fix, {} so far)",',
    '                    id(), sws_n);',
    '      }',
    '    }',
    '  }'
) -join $nl
$s = $rx1.Replace($s, { param($m) $add1 }, 1)
$s = $rx2.Replace($s, { param($m) $add2 }, 1)
$s = $rx3.Replace($s, { param($m) $add3 + $m.Groups[1].Value }, 1)
$s = $rx4.Replace($s, { param($m) $add4 + $nl }, 1)
if ($s -notmatch '#include <atomic>') { $s = $s -replace '#include <algorithm>', ('#include <algorithm>' + $nl + '#include <atomic>') }
[IO.File]::WriteAllText($f, $s, (New-Object Text.UTF8Encoding $false))
Write-Host 'Patch-SdkXma: empty-ring edit applied' -ForegroundColor Green
$did = $true
}
# Stage 2 (2026-12-06): cvar xma_split_frame_carry (default true). When the last frame of an input buffer continues in a
# buffer the game has not supplied yet, the decoder used to set error_status 4 and keep the current buffer valid, waiting.
# The game feeds a stream in chunks and reuses the chunk memory: at a chunk end it waits for the last packet to be released
# before it loads the next chunk. The hardware releases an exhausted buffer even in the middle of a frame; the emulated
# decoder never did, so every streamed voice (music, ambience loops) stopped for good at its first chunk end, at the same
# bit offset in every session. The edit keeps the part of the frame already read, releases the buffer, and finishes the
# frame when the next buffer arrives. The edit itself is tools\patch_sdk_xma_carry.py (needs python on PATH).
if ([IO.File]::ReadAllText($f) -notmatch 'xma_split_frame_carry') {
    & python (Join-Path $PSScriptRoot 'patch_sdk_xma_carry.py') $f $f
    if ($LASTEXITCODE -ne 0) { Write-Host 'Patch-SdkXma: split-frame carry edit failed' -ForegroundColor Red; exit 1 }
    Write-Host 'Patch-SdkXma: split-frame carry edit applied' -ForegroundColor Green
    $did = $true
}
if ($did) { exit 10 }
Write-Host 'Patch-SdkXma: already applied'
exit 0
