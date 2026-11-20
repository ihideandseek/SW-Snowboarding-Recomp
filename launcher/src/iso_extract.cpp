#include "iso_extract.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace {
constexpr uint64_t kSector = 2048;
const char kMagic[] = "MICROSOFT*XBOX*MEDIA";

struct Entry {
    std::wstring path;
    uint32_t sector;
    uint32_t size;
    bool dir;
};

bool read_at(HANDLE f, uint64_t off, void* buf, DWORD n) {
    LARGE_INTEGER li;
    li.QuadPart = int64_t(off);
    if (!SetFilePointerEx(f, li, nullptr, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(f, buf, n, &got, nullptr) && got == n;
}

void walk(HANDLE f, uint64_t base, uint32_t sector, uint32_t size, const std::wstring& prefix, std::vector<Entry>& out, int depth) {
    if (!size || depth > 32) return;
    std::vector<uint8_t> t(size);
    if (!read_at(f, base + sector * kSector, t.data(), size)) return;
    std::vector<uint32_t> stack{0};
    std::vector<bool> seen(size / 4 + 1);
    while (!stack.empty()) {
        const uint32_t off = stack.back();
        stack.pop_back();
        if (off + 14 > size || seen[off / 4]) continue;
        seen[off / 4] = true;
        const uint16_t left = uint16_t(t[off] | (t[off + 1] << 8)), right = uint16_t(t[off + 2] | (t[off + 3] << 8));
        uint32_t start, length;
        memcpy(&start, &t[off + 4], 4);
        memcpy(&length, &t[off + 8], 4);
        const uint8_t attr = t[off + 12], nlen = t[off + 13];
        if (left == 0xFFFF && right == 0xFFFF && start == 0xFFFFFFFF) continue;
        if (off + 14 + nlen > size) continue;
        std::wstring name;
        for (int i = 0; i < nlen; i++) name += wchar_t(t[off + 14 + i]);
        const std::wstring path = prefix.empty() ? name : prefix + L"\\" + name;
        if (attr & 0x10) {
            out.push_back({path, 0, 0, true});
            walk(f, base, start, length, path, out, depth + 1);
        } else {
            out.push_back({path, start, length, false});
        }
        if (left && left != 0xFFFF) stack.push_back(uint32_t(left) * 4);
        if (right && right != 0xFFFF) stack.push_back(uint32_t(right) * 4);
    }
}
}  // namespace

std::wstring iso_extract(const std::wstring& iso, const std::wstring& out_dir,
                         const std::function<void(uint64_t, uint64_t, const std::wstring&)>& progress, std::atomic<bool>& cancel) {
    HANDLE f = CreateFileW(iso.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"Cannot open the disc image.";
    uint64_t base = UINT64_MAX;
    for (uint64_t cand : {0x0ull, 0xFD90000ull, 0x2080000ull, 0x18300000ull}) {
        char m[20];
        if (read_at(f, cand + 32 * kSector, m, 20) && !memcmp(m, kMagic, 20)) {
            base = cand;
            break;
        }
    }
    if (base == UINT64_MAX) {
        CloseHandle(f);
        return L"This file is not an Xbox 360 disc image (no XDVDFS volume found).";
    }
    uint32_t root[2];
    read_at(f, base + 32 * kSector + 20, root, 8);
    std::vector<Entry> entries;
    walk(f, base, root[0], root[1], L"", entries, 0);
    bool has_xex = false;
    uint64_t total = 0;
    for (auto& e : entries) {
        total += e.size;
        if (!_wcsicmp(e.path.c_str(), L"default.xex")) has_xex = true;
    }
    if (!has_xex) {
        CloseHandle(f);
        return L"The disc image does not contain default.xex.";
    }
    std::vector<uint8_t> buf(8 << 20);
    uint64_t done = 0;
    for (auto& e : entries) {
        if (cancel) break;
        const fs::path dst = fs::path(out_dir) / e.path;
        std::error_code ec;
        if (e.dir) {
            fs::create_directories(dst, ec);
            continue;
        }
        fs::create_directories(dst.parent_path(), ec);
        if (fs::exists(dst, ec) && fs::file_size(dst, ec) == e.size) {
            done += e.size;
            continue;
        }
        HANDLE o = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (o == INVALID_HANDLE_VALUE) {
            CloseHandle(f);
            return L"Cannot write " + dst.wstring();
        }
        uint64_t left = e.size, pos = base + uint64_t(e.sector) * kSector;
        while (left && !cancel) {
            const DWORD n = DWORD(std::min<uint64_t>(left, buf.size()));
            if (!read_at(f, pos, buf.data(), n)) {
                CloseHandle(o);
                CloseHandle(f);
                return L"Read error (the disc image may be truncated).";
            }
            DWORD put = 0;
            WriteFile(o, buf.data(), n, &put, nullptr);
            pos += n;
            left -= n;
            done += n;
            progress(done, total, e.path);
        }
        CloseHandle(o);
    }
    CloseHandle(f);
    return cancel ? L"Cancelled." : L"";
}
