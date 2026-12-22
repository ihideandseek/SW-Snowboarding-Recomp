# Patch-SdkGraphics.ps1 - sws's edits to its own ReXGlue SDK copy (.deps\rexglue-sdk). Idempotent.
#  1. include\rex\ui\presenter.h: turns on the spatial AMD CAS / FSR 1 filters. Their code and compiled shaders ship in
#     the SDK behind REX_HAS_FIDELITYFX_SDK, which is only set together with the large FidelityFX download that just the
#     temporal FSR 2/3 path (REX_HAS_FIDELITYFX_RUNTIME, left off) needs. Defined in the header, not on the command
#     line, so every module sees the same class layout.
#  2. src\graphics\graphics_system.cpp: the vblank clock the game paces itself by. New live cvar sws_vblank_hz (60 =
#     the console), and it waits on a high-resolution timer instead of Sleep(1), so vblanks arrive evenly.
#  3. src\graphics\d3d12\command_processor.cpp: counts the game's frames; rexgpu-xenos.dll exports
#         extern "C" int sws_frame_stats(float* fps, float* worst_ms)
#     (the last half second). app\src\sws_cheats.cpp finds it with GetProcAddress.
# Exit code: 0 = already applied, 10 = applied now (SDK must be rebuilt), 1 = could not apply.
param([Parameter(Mandatory = $true)][string]$Sdk)
$files = [ordered]@{
    presenter = Join-Path $Sdk 'include/rex/ui/presenter.h'
    system    = Join-Path $Sdk 'src/graphics/graphics_system.cpp'
    command   = Join-Path $Sdk 'src/graphics/d3d12/command_processor.cpp'
}
$text = @{}
foreach ($k in $files.Keys) {
    if (-not (Test-Path $files[$k])) { Write-Host "Patch-SdkGraphics: $($files[$k]) not found" -ForegroundColor Red; exit 1 }
    $text[$k] = [IO.File]::ReadAllText($files[$k])
}
# Each file is checked on its own, so a run that was cut off half way is finished by the next one.
$todo = @($files.Keys | Where-Object { $text[$_] -notmatch 'Patch-SdkGraphics' })
if ($todo.Count -eq 0) { Write-Host 'Patch-SdkGraphics: already applied'; exit 0 }

function Edit-Once([string]$key, [string]$old, [string]$new) {
    $crlf = $script:text[$key].Contains("`r`n")
    $s = $script:text[$key].Replace("`r`n", "`n"); $old = $old.Replace("`r`n", "`n"); $new = $new.Replace("`r`n", "`n")
    $i = $s.IndexOf($old, [StringComparison]::Ordinal)
    if ($i -lt 0 -or $s.IndexOf($old, $i + 1, [StringComparison]::Ordinal) -ge 0) {
        Write-Host "Patch-SdkGraphics: anchor not found once in ${key}: $old (SDK source differs)" -ForegroundColor Red; exit 1
    }
    $s = $s.Substring(0, $i) + $new + $s.Substring($i + $old.Length)
    if ($crlf) { $s = $s.Replace("`n", "`r`n") }
    $script:text[$key] = $s
}

if ($todo -contains 'presenter') {
Edit-Once 'presenter' "#pragma once`n" @'
#pragma once
// sws (tools\Patch-SdkGraphics.ps1): the spatial CAS / FSR 1 filters, without the FidelityFX download.
#if !defined(REX_HAS_FIDELITYFX_SDK)
#define REX_HAS_FIDELITYFX_SDK 1
#endif

'@
}

if ($todo -contains 'system') {
Edit-Once 'system' @'
#include <rex/ui/windowed_app_context.h>

'@ @'
#include <rex/ui/windowed_app_context.h>

// sws (tools\Patch-SdkGraphics.ps1)
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

REXCVAR_DEFINE_INT32(sws_vblank_hz, 60, "GPU",
                     "Vertical blanks per second the game sees with vsync on (60 = the console)")
    .range(24, 1000)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

'@
Edit-Once 'system' @'
        uint64_t vsync_interval_ticks =
            std::max(uint64_t(1), uint64_t(double(guest_tick_frequency) / refresh_rate_hz));
'@ @'
        // sws: the rate is read live from sws_vblank_hz (60 = the video mode's own rate).
        auto vsync_interval = [guest_tick_frequency, refresh_rate_hz]() {
          const int32_t hz = REXCVAR_GET(sws_vblank_hz);
          const double rate = hz == 60 ? refresh_rate_hz : double(std::max(int32_t(24), hz));
          return std::max(uint64_t(1), uint64_t(double(guest_tick_frequency) / rate));
        };
#if defined(_WIN32)
        HANDLE sws_timer = CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
'@
Edit-Once 'system' 'REXCVAR_GET(vsync) ? vsync_interval_ticks : no_vsync_interval_ticks;' 'REXCVAR_GET(vsync) ? vsync_interval() : no_vsync_interval_ticks;'
Edit-Once 'system' @'
            last_frame_time += interval_ticks;
          }
          rex::thread::Sleep(std::chrono::milliseconds(1));
        }
        return 0;
'@ @'
            last_frame_time += interval_ticks;
          }
#if defined(_WIN32)
          // sws: sleep to just before the next vblank on a high-resolution timer, then yield up to it. Sleep(1) woke
          // up to a couple of milliseconds late, by a different amount every time (uneven frames).
          if (sws_timer && REXCVAR_GET(vsync)) {
            const uint64_t due = last_frame_time + interval_ticks;
            const uint64_t now = chrono::Clock::QueryGuestTickCount();
            const double left_us =
                due > now ? double(due - now) * 1000000.0 / double(guest_tick_frequency) : 0.0;
            if (left_us > 700.0) {
              LARGE_INTEGER wait;
              wait.QuadPart = -LONGLONG((left_us - 500.0) * 10.0);
              if (SetWaitableTimer(sws_timer, &wait, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(sws_timer, 50);
              } else {
                rex::thread::Sleep(std::chrono::milliseconds(1));
              }
            } else {
              rex::thread::MaybeYield();
            }
            continue;
          }
#endif
          rex::thread::Sleep(std::chrono::milliseconds(1));
        }
#if defined(_WIN32)
        if (sws_timer) CloseHandle(sws_timer);
#endif
        return 0;
'@
}

if ($todo -contains 'command') {
Edit-Once 'command' "std::atomic<uint32_t> g_bs_pso_new{0};`n" @'
std::atomic<uint32_t> g_bs_pso_new{0};
// sws (tools\Patch-SdkGraphics.ps1): the game's frame rate and longest frame over the last half second.
std::atomic<float> g_sws_fps{0.0f}, g_sws_worst_ms{0.0f};
extern "C" __declspec(dllexport) int sws_frame_stats(float* fps, float* worst_ms) {
  if (fps) *fps = g_sws_fps.load(std::memory_order_relaxed);
  if (worst_ms) *worst_ms = g_sws_worst_ms.load(std::memory_order_relaxed);
  return 1;
}

'@
Edit-Once 'command' @'
    s_last = now;
    ++s_frame;
'@ @'
    s_last = now;
    ++s_frame;
    {   // sws: for sws_frame_stats
      static double s_sum_ms = 0.0, s_worst_ms = 0.0;
      static uint32_t s_count = 0;
      s_sum_ms += ms;
      s_worst_ms = ms > s_worst_ms ? ms : s_worst_ms;
      ++s_count;
      if (s_sum_ms >= 500.0) {
        g_sws_fps.store(float(double(s_count) * 1000.0 / s_sum_ms), std::memory_order_relaxed);
        g_sws_worst_ms.store(float(s_worst_ms), std::memory_order_relaxed);
        s_sum_ms = s_worst_ms = 0.0;
        s_count = 0;
      }
    }
'@
}

foreach ($k in $todo) { [IO.File]::WriteAllText($files[$k], $text[$k], (New-Object Text.UTF8Encoding $false)) }
Write-Host 'Patch-SdkGraphics: applied' -ForegroundColor Green
exit 10
