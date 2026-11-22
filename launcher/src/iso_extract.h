#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

// Extracts the XDVDFS game partition of an Xbox 360 disc image (redump XGD2/XGD3 or trimmed XISO).
// progress(done_bytes, total_bytes, current_file). Returns empty string on success, else an error message.
std::wstring iso_extract(const std::wstring& iso, const std::wstring& out_dir,
                         const std::function<void(uint64_t, uint64_t, const std::wstring&)>& progress,
                         std::atomic<bool>& cancel);
