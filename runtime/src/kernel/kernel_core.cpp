// xboxkrnl: initialisation, memory, Rtl*, time, strings, printf, crypto, XEX and misc exports.
#include "kernel.h"
#include "../config.h"

#include <mutex>
#include <string>
#include <thread>

namespace kernel {

XexModule g_module;
uint32_t g_ldr_entry = 0;
uint32_t g_timestamp_bundle = 0;
std::atomic<bool> g_shutdown{false};

static uint32_t g_var_ExThreadObjectType, g_var_KeDebugMonitorData, g_var_KeCertMonitorData, g_var_XboxHardwareInfo,
    g_var_XboxKrnlVersion, g_var_XexExecutableModuleHandle, g_var_ExLoadedCommandLine, g_var_VdGlobalDevice,
    g_var_VdGlobalXamDevice, g_var_VdGpuClockInMHz, g_var_VdHSIOCalibrationLock;

uint64_t system_time_filetime() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

void request_exit(uint32_t code) {
    LOGI("Title requested exit (%u)", code);
    g_shutdown = true;
    ExitProcess(code);
}

static void timestamp_thread() {
    SetThreadDescription(GetCurrentThread(), L"KeTimeStampBundle");
    const uint64_t start = GetTickCount64();
    while (!g_shutdown) {
        const uint64_t now = system_time_filetime();
        const uint64_t ticks = GetTickCount64() - start;
        mem::w64(g_timestamp_bundle + 0, ticks * 10000);
        mem::w64(g_timestamp_bundle + 8, now);
        mem::w32(g_timestamp_bundle + 16, uint32_t(ticks));
        Sleep(1);
    }
}

void init(const XexModule& module) {
    g_module = module;
    // LDR_DATA_TABLE_ENTRY for the executable (+0x18 dll_base, +0x1C image_base, +0x20 size, +0x3C entry, +0x58 xex header)
    g_ldr_entry = mem::heap_alloc(0x100);
    mem::w32(g_ldr_entry + 0x00, g_ldr_entry);
    mem::w32(g_ldr_entry + 0x04, g_ldr_entry);
    mem::w32(g_ldr_entry + 0x18, module.base);
    mem::w32(g_ldr_entry + 0x1C, module.base);
    mem::w32(g_ldr_entry + 0x20, module.image_size);
    mem::w32(g_ldr_entry + 0x3C, module.entry_point);
    mem::w32(g_ldr_entry + 0x58, module.header_guest);

    g_timestamp_bundle = mem::heap_alloc(0x18);
    g_var_ExThreadObjectType = mem::heap_alloc(0x40);
    g_var_KeDebugMonitorData = mem::heap_alloc(0x100);
    g_var_KeCertMonitorData = mem::heap_alloc(0x100);
    g_var_XboxHardwareInfo = mem::heap_alloc(0x10);
    mem::w32(g_var_XboxHardwareInfo, 0x00000000);
    mem::w8(g_var_XboxHardwareInfo + 4, 6);  // hardware threads
    g_var_XboxKrnlVersion = mem::heap_alloc(0x8);
    mem::w16(g_var_XboxKrnlVersion + 0, 2);
    mem::w16(g_var_XboxKrnlVersion + 2, 0);
    mem::w16(g_var_XboxKrnlVersion + 4, 17559);
    mem::w16(g_var_XboxKrnlVersion + 6, 0);
    g_var_XexExecutableModuleHandle = mem::heap_alloc(0x4);
    mem::w32(g_var_XexExecutableModuleHandle, g_ldr_entry);
    // ExLoadedCommandLine is a char[] variable
    g_var_ExLoadedCommandLine = mem::heap_alloc(0x400);
    memcpy(mem::host(g_var_ExLoadedCommandLine), "\"default.xex\"", 14);
    g_var_VdGlobalDevice = mem::heap_alloc(0x4);
    g_var_VdGlobalXamDevice = mem::heap_alloc(0x4);
    g_var_VdGpuClockInMHz = mem::heap_alloc(0x4);
    mem::w32(g_var_VdGpuClockInMHz, 500);
    g_var_VdHSIOCalibrationLock = mem::heap_alloc(0x10);

    std::thread(timestamp_thread).detach();
    vfs_init();
    patch_import_variables();
}

void patch_import_variables() {
    struct Var {
        const char* name;
        uint32_t* addr;
    } vars[] = {
        {"ExThreadObjectType", &g_var_ExThreadObjectType},
        {"KeDebugMonitorData", &g_var_KeDebugMonitorData},
        {"KeCertMonitorData", &g_var_KeCertMonitorData},
        {"XboxHardwareInfo", &g_var_XboxHardwareInfo},
        {"XboxKrnlVersion", &g_var_XboxKrnlVersion},
        {"XexExecutableModuleHandle", &g_var_XexExecutableModuleHandle},
        {"ExLoadedCommandLine", &g_var_ExLoadedCommandLine},
        {"KeTimeStampBundle", &g_timestamp_bundle},
        {"VdGlobalDevice", &g_var_VdGlobalDevice},
        {"VdGlobalXamDevice", &g_var_VdGlobalXamDevice},
        {"VdGpuClockInMHz", &g_var_VdGpuClockInMHz},
        {"VdHSIOCalibrationLock", &g_var_VdHSIOCalibrationLock},
    };
    // ordinals of the variables above in xboxkrnl.exe
    struct Ord {
        uint16_t ordinal;
        const char* name;
    } ords[] = {{0x1B, "ExThreadObjectType"}, {0x59, "KeDebugMonitorData"}, {0x266, "KeCertMonitorData"},
                {0x156, "XboxHardwareInfo"},  {0x158, "XboxKrnlVersion"},   {0x193, "XexExecutableModuleHandle"},
                {0x1AE, "ExLoadedCommandLine"}, {0xAD, "KeTimeStampBundle"}, {0x1BE, "VdGlobalDevice"},
                {0x1BF, "VdGlobalXamDevice"}, {0x1C0, "VdGpuClockInMHz"}, {0x1C1, "VdHSIOCalibrationLock"}};
    int patched = 0;
    for (const XexImport& imp : g_module.imports) {
        if (imp.thunk || _stricmp(imp.library.c_str(), "xboxkrnl.exe") != 0) continue;
        for (const Ord& o : ords) {
            if (o.ordinal != imp.ordinal) continue;
            for (const Var& v : vars)
                if (!strcmp(v.name, o.name)) {
                    mem::w32(imp.record, *v.addr);
                    patched++;
                }
        }
    }
    LOGI("Patched %d kernel variable imports", patched);
}

uint32_t complete_overlapped(uint32_t ov, uint32_t result, uint32_t length, uint32_t extended) {
    if (!ov) return result;
    // XOVERLAPPED { InternalLow(result), InternalHigh(length), InternalContext, hEvent, pCompletionRoutine, dwCompletionContext, dwExtendedError }
    mem::w32(ov + 0, result);
    mem::w32(ov + 4, length);
    mem::w32(ov + 0x18, extended);
    const uint32_t ev = mem::r32(ov + 0xC);
    if (ev) {
        if (auto e = get_as<EventObject>(ev)) e->set();
    }
    return X_ERROR_IO_PENDING;
}

}  // namespace kernel

using namespace kernel;

// ---------------------------------------------------------------------------------------------
// Memory
KFUNC(NtAllocateVirtualMemory) {
    // (base_addr_ptr, region_size_ptr, alloc_type, protect, unknown)
    const uint32_t base_ptr = arg(ctx, 0), size_ptr = arg(ctx, 1), type = arg(ctx, 2);
    uint32_t want = mem::r32(base_ptr), size = mem::r32(size_ptr);
    if (want && !(type & 0x2000) && (type & 0x1000)) {
        // commit within an existing reservation
        uint32_t b, s;
        bool c;
        if (mem::query(want, &b, &s, &c) && c) return ret(ctx, X_STATUS_SUCCESS);
    }
    const uint32_t a = mem::virtual_alloc(size, want);
    if (!a) {
        LOGE("NtAllocateVirtualMemory(%08X, %X) failed", want, size);
        return ret(ctx, X_STATUS_NO_MEMORY);
    }
    mem::w32(base_ptr, a);
    mem::w32(size_ptr, (size + 0xFFFF) & ~0xFFFFu);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(NtFreeVirtualMemory) {
    const uint32_t base_ptr = arg(ctx, 0), type = arg(ctx, 2);
    if (type & 0x8000) mem::virtual_free(mem::r32(base_ptr));  // MEM_RELEASE
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(NtQueryVirtualMemory) {
    // (address, mbi_ptr)  MEMORY_BASIC_INFORMATION: base, alloc_base, alloc_protect, size, state, protect, type
    uint32_t b, s;
    bool c;
    mem::query(arg(ctx, 0), &b, &s, &c);
    const uint32_t p = arg(ctx, 1);
    mem::w32(p + 0, b);
    mem::w32(p + 4, b);
    mem::w32(p + 8, 4);
    mem::w32(p + 12, s);
    mem::w32(p + 16, c ? 0x1000 : 0x10000);
    mem::w32(p + 20, c ? 4 : 1);
    mem::w32(p + 24, 0x20000);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(MmAllocatePhysicalMemoryEx) {
    // (flags, size, protect, min_addr, max_addr, alignment)
    const uint32_t size = arg(ctx, 1), protect = arg(ctx, 2), align = arg(ctx, 5);
    const uint32_t page = (protect & 0x20000000) ? 0x1000 : (protect & 0x40000000) ? 0x1000000 : 0x10000;
    const uint32_t a = mem::physical_alloc(size, align, page);
    if (!a) LOGE("MmAllocatePhysicalMemoryEx(%X) failed", size);
    LOGT("MmAllocatePhysicalMemoryEx(size %X, protect %08X, align %X) -> %08X", size, protect, align, a);
    ret(ctx, a);
}
KFUNC(MmFreePhysicalMemory) { mem::physical_free(arg(ctx, 1)); }
KFUNC(MmGetPhysicalAddress) {
    LOGT("MmGetPhysicalAddress(%08X) -> %08X (lr %08llX)", arg(ctx, 0), mem::to_physical(arg(ctx, 0)), ctx.lr);
    ret(ctx, mem::to_physical(arg(ctx, 0)));
}
KFUNC(MmQueryAddressProtect) { ret(ctx, 4); }
KFUNC(MmSetAddressProtect) {}
KFUNC(MmQueryAllocationSize) {
    const uint32_t a = arg(ctx, 0);
    uint32_t s = a >= 0xA0000000 ? mem::physical_size(a) : mem::virtual_size(a);
    ret(ctx, s);
}
KFUNC(ExAllocatePool) { ret(ctx, mem::heap_alloc(arg(ctx, 0))); }
KFUNC(ExAllocatePoolTypeWithTag) { ret(ctx, mem::heap_alloc(arg(ctx, 0))); }
KFUNC(ExFreePool) { mem::heap_free(arg(ctx, 0)); }

// ---------------------------------------------------------------------------------------------
// Time
KFUNC(KeQuerySystemTime) {
    if (arg(ctx, 0)) mem::w64(arg(ctx, 0), system_time_filetime());
}
KFUNC(KeQueryPerformanceFrequency) { ret(ctx, 49875000); }
KFUNC(RtlTimeToTimeFields) {
    FILETIME ft;
    const uint64_t t = mem::r64(arg(ctx, 0));
    ft.dwLowDateTime = DWORD(t);
    ft.dwHighDateTime = DWORD(t >> 32);
    SYSTEMTIME st;
    FileTimeToSystemTime(&ft, &st);
    const uint32_t f = arg(ctx, 1);
    mem::w16(f + 0, st.wYear);
    mem::w16(f + 2, st.wMonth);
    mem::w16(f + 4, st.wDay);
    mem::w16(f + 6, st.wHour);
    mem::w16(f + 8, st.wMinute);
    mem::w16(f + 10, st.wSecond);
    mem::w16(f + 12, st.wMilliseconds);
    mem::w16(f + 14, st.wDayOfWeek);
}
KFUNC(RtlTimeFieldsToTime) {
    const uint32_t f = arg(ctx, 0);
    SYSTEMTIME st = {mem::r16(f), mem::r16(f + 2), mem::r16(f + 14), mem::r16(f + 4),
                     mem::r16(f + 6), mem::r16(f + 8), mem::r16(f + 10), mem::r16(f + 12)};
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) return ret(ctx, 0);
    mem::w64(arg(ctx, 1), (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
    ret(ctx, 1);
}

// ---------------------------------------------------------------------------------------------
// Strings & memory helpers
KFUNC(RtlInitAnsiString) {
    const uint32_t s = arg(ctx, 0), src = arg(ctx, 1);
    const uint16_t len = src ? uint16_t(strlen((const char*)mem::host(src))) : 0;
    mem::w16(s, len);
    mem::w16(s + 2, src ? len + 1 : 0);
    mem::w32(s + 4, src);
}
KFUNC(RtlMultiByteToUnicodeN) {
    // (unicode_buf, max_bytes, out_bytes_ptr, mb_buf, mb_bytes)
    const uint32_t n = std::min(arg(ctx, 1) / 2, arg(ctx, 4));
    for (uint32_t i = 0; i < n; i++) mem::w16(arg(ctx, 0) + i * 2, mem::r8(arg(ctx, 3) + i));
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), n * 2);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(RtlUnicodeToMultiByteN) {
    // (mb_buf, max_bytes, out_bytes_ptr, unicode_buf, unicode_bytes)
    const uint32_t n = std::min(arg(ctx, 1), arg(ctx, 4) / 2);
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t c = mem::r16(arg(ctx, 3) + i * 2);
        mem::w8(arg(ctx, 0) + i, c < 0x100 ? uint8_t(c) : '?');
    }
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), n);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(RtlUpcaseUnicodeChar) { ret(ctx, uint16_t(towupper(wchar_t(arg(ctx, 0))))); }
KFUNC(RtlCompareStringN) {
    // (str1, len1, str2, len2, case_insensitive)
    const char* a = (const char*)mem::host(arg(ctx, 0));
    const char* b = (const char*)mem::host(arg(ctx, 2));
    const uint32_t la = arg(ctx, 1), lb = arg(ctx, 3);
    const uint32_t n = std::min(la, lb);
    int r = arg(ctx, 4) ? _strnicmp(a, b, n) : strncmp(a, b, n);
    if (r == 0) r = int(la) - int(lb);
    ret(ctx, uint64_t(int64_t(r)));
}
KFUNC(RtlCompareMemoryUlong) {
    const uint32_t src = arg(ctx, 0), len = arg(ctx, 1), pat = arg(ctx, 2);
    uint32_t i = 0;
    for (; i + 4 <= len; i += 4)
        if (mem::r32(src + i) != pat) break;
    ret(ctx, i);
}
KFUNC(RtlFillMemoryUlong) {
    const uint32_t dst = arg(ctx, 0), len = arg(ctx, 1), pat = arg(ctx, 2);
    for (uint32_t i = 0; i + 4 <= len; i += 4) mem::w32(dst + i, pat);
}
KFUNC(RtlNtStatusToDosError) {
    const uint32_t s = arg(ctx, 0);
    uint32_t e = 0;
    switch (s) {
        case X_STATUS_SUCCESS: e = 0; break;
        case X_STATUS_OBJECT_NAME_NOT_FOUND:
        case X_STATUS_NO_SUCH_FILE: e = 2; break;
        case X_STATUS_OBJECT_PATH_NOT_FOUND: e = 3; break;
        case X_STATUS_ACCESS_DENIED: e = 5; break;
        case X_STATUS_INVALID_HANDLE: e = 6; break;
        case X_STATUS_NO_MEMORY: e = 8; break;
        case X_STATUS_END_OF_FILE: e = 38; break;
        case X_STATUS_OBJECT_NAME_COLLISION: e = 183; break;
        case X_STATUS_NO_MORE_FILES: e = 18; break;
        case X_STATUS_PENDING: e = 997; break;
        case X_STATUS_TIMEOUT: e = 1460; break;
        default: e = (s & 0xFFFF0000) == 0x80070000 ? (s & 0xFFFF) : 317; break;
    }
    ret(ctx, e);
}
KFUNC(RtlComputeCrc32) {
    static uint32_t table[256] = {};
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    uint32_t crc = ~arg(ctx, 0);
    const uint8_t* p = mem::host(arg(ctx, 1));
    for (uint32_t i = 0; i < arg(ctx, 2); i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    ret(ctx, ~crc);
}

// --- guest printf ------------------------------------------------------------------------------
namespace {
struct ArgSource {
    PPCContext* ctx;
    int next_gpr;
    uint32_t va;  // non-zero: read from a va_list
    uint64_t next() {
        if (va) {
            const uint64_t v = mem::r64(va);
            va += 8;
            return v;
        }
        if (next_gpr <= 10) return ctx->r[next_gpr++].u64;
        const uint32_t sp = ctx->r[1].u32;
        // arguments beyond r10 live in 8-byte slots starting at sp+0x50 (Xenon ABI)
        const uint64_t v = mem::r64(sp + 0x50 + (next_gpr - 11) * 8);
        next_gpr++;
        return v;
    }
};

std::string guest_format(const char* fmt, ArgSource& args) {
    std::string out;
    char spec[32], buf[512];
    for (const char* p = fmt; *p; p++) {
        if (*p != '%') {
            out += *p;
            continue;
        }
        const char* start = p++;
        if (*p == '%') {
            out += '%';
            continue;
        }
        while (*p && strchr("-+ #0", *p)) p++;
        if (*p == '*') { p++; args.next(); } else while (isdigit((unsigned char)*p)) p++;
        if (*p == '.') {
            p++;
            if (*p == '*') { p++; args.next(); } else while (isdigit((unsigned char)*p)) p++;
        }
        bool is64 = false, wide = false;
        if (*p == 'l') { p++; if (*p == 'l') { p++; is64 = true; } else wide = true; }
        else if (*p == 'h') { p++; if (*p == 'h') p++; }
        else if (*p == 'I' && p[1] == '6' && p[2] == '4') { p += 3; is64 = true; }
        else if (*p == 'z' || *p == 'j' || *p == 't') p++;
        if (!*p) break;
        const char conv = *p;
        size_t n = size_t(p - start);
        n = std::min(n, sizeof(spec) - 8);
        memcpy(spec, start, n);
        spec[n] = 0;
        // rebuild a host format without length modifiers
        std::string f;
        for (size_t i = 0; i < n; i++)
            if (!strchr("lhIjzt", spec[i]) && !(spec[i] == '6' && i && spec[i - 1] == 'I') && !(spec[i] == '4' && i > 1 && spec[i - 2] == 'I')) f += spec[i];
        switch (conv) {
            case 'd': case 'i': {
                const uint64_t v = args.next();
                f += "lld";
                snprintf(buf, sizeof(buf), f.c_str(), is64 ? (long long)v : (long long)int32_t(v));
                out += buf;
                break;
            }
            case 'u': case 'x': case 'X': case 'o': {
                const uint64_t v = args.next();
                f += "ll";
                f += conv;
                snprintf(buf, sizeof(buf), f.c_str(), is64 ? (unsigned long long)v : (unsigned long long)uint32_t(v));
                out += buf;
                break;
            }
            case 'p': {
                snprintf(buf, sizeof(buf), "%08X", uint32_t(args.next()));
                out += buf;
                break;
            }
            case 'c': {
                f += 'c';
                snprintf(buf, sizeof(buf), f.c_str(), int(args.next() & 0xFF));
                out += buf;
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
                const uint64_t bits = args.next();
                double d;
                memcpy(&d, &bits, 8);
                f += conv;
                snprintf(buf, sizeof(buf), f.c_str(), d);
                out += buf;
                break;
            }
            case 's': case 'S': {
                const uint32_t a = uint32_t(args.next());
                std::string s;
                if (!a) s = "(null)";
                else if (wide || conv == 'S') {
                    for (uint32_t i = 0; i < 4096; i++) {
                        const uint16_t c = mem::r16(a + i * 2);
                        if (!c) break;
                        s += c < 0x80 ? char(c) : '?';
                    }
                } else s = guest_cstr(a);
                f += 's';
                std::string tmp(s.size() + 512, '\0');
                snprintf(tmp.data(), tmp.size(), f.c_str(), s.c_str());
                out += tmp.c_str();
                break;
            }
            case 'n': args.next(); break;
            default: out += spec; out += conv; break;
        }
    }
    return out;
}

uint32_t write_result(uint32_t dst, uint32_t cap, const std::string& s, bool snprintf_semantics) {
    if (!dst) return uint32_t(s.size());
    if (!snprintf_semantics) {
        memcpy(mem::host(dst), s.c_str(), s.size() + 1);
        return uint32_t(s.size());
    }
    if (cap == 0) return uint32_t(-1);
    const size_t n = std::min<size_t>(s.size(), cap);
    memcpy(mem::host(dst), s.data(), n);
    if (n < cap) mem::w8(dst + uint32_t(n), 0);
    return s.size() > cap ? uint32_t(-1) : uint32_t(s.size());  // MSVC _snprintf semantics
}
}  // namespace

KFUNC(sprintf) {
    ArgSource a{&ctx, 5, 0};
    const std::string s = guest_format((const char*)mem::host(arg(ctx, 1)), a);
    ret(ctx, write_result(arg(ctx, 0), 0, s, false));
}
KFUNC(_snprintf) {
    ArgSource a{&ctx, 6, 0};
    const std::string s = guest_format((const char*)mem::host(arg(ctx, 2)), a);
    ret(ctx, uint64_t(int64_t(int32_t(write_result(arg(ctx, 0), arg(ctx, 1), s, true)))));
}
KFUNC(_vsnprintf) {
    ArgSource a{&ctx, 0, arg(ctx, 3)};
    const std::string s = guest_format((const char*)mem::host(arg(ctx, 2)), a);
    ret(ctx, uint64_t(int64_t(int32_t(write_result(arg(ctx, 0), arg(ctx, 1), s, true)))));
}
KFUNC(DbgPrint) {
    ArgSource a{&ctx, 4, 0};
    std::string s = guest_format((const char*)mem::host(arg(ctx, 0)), a);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    LOGI("[guest] %s", s.c_str());
    ret(ctx, 0);
}
KFUNC(DbgBreakPoint) { LOGW("DbgBreakPoint (lr %08llX)", ctx.lr); }

// ---------------------------------------------------------------------------------------------
// Crypto (state structures live in guest memory)
namespace {
uint32_t rol(uint32_t v, int s) { return _rotl(v, s); }

// XECRYPT_SHA_STATE: be32 count; be32 state[5]; u8 buffer[64]
void sha1_block(uint32_t st, const uint8_t* b) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t(b[i * 4]) << 24) | (b[i * 4 + 1] << 16) | (b[i * 4 + 2] << 8) | b[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t h[5];
    for (int i = 0; i < 5; i++) h[i] = mem::r32(st + 4 + i * 4);
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (bb & c) | (~bb & d); k = 0x5A827999; }
        else if (i < 40) { f = bb ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (bb & c) | (bb & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = bb ^ c ^ d; k = 0xCA62C1D6; }
        const uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(bb, 30); bb = a; a = t;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e;
    for (int i = 0; i < 5; i++) mem::w32(st + 4 + i * 4, h[i]);
}
void sha1_init(uint32_t st) {
    const uint32_t iv[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    mem::w32(st, 0);
    for (int i = 0; i < 5; i++) mem::w32(st + 4 + i * 4, iv[i]);
}
void sha1_update(uint32_t st, const uint8_t* p, uint32_t n) {
    uint32_t count = mem::r32(st);
    uint8_t* buf = mem::host(st + 24);
    for (uint32_t i = 0; i < n; i++) {
        buf[count % 64] = p[i];
        count++;
        if (count % 64 == 0) sha1_block(st, buf);
    }
    mem::w32(st, count);
}
void sha1_final(uint32_t st, uint8_t* out, uint32_t out_len) {
    const uint64_t bits = uint64_t(mem::r32(st)) * 8;
    const uint8_t pad = 0x80, zero = 0;
    sha1_update(st, &pad, 1);
    while (mem::r32(st) % 64 != 56) sha1_update(st, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = uint8_t(bits >> (56 - i * 8));
    sha1_update(st, len, 8);
    uint8_t digest[20];
    for (int i = 0; i < 5; i++) {
        const uint32_t v = mem::r32(st + 4 + i * 4);
        digest[i * 4] = uint8_t(v >> 24); digest[i * 4 + 1] = uint8_t(v >> 16);
        digest[i * 4 + 2] = uint8_t(v >> 8); digest[i * 4 + 3] = uint8_t(v);
    }
    if (out) memcpy(out, digest, std::min<uint32_t>(out_len, 20));
}

// XECRYPT_MD5_STATE: be32 count; le32 state[4] (kept host-order internally); u8 buffer[64]
void md5_block(uint32_t st, const uint8_t* b) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af,
        0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
        0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
        0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244, 0x432aff97,
        0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
        0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t* h = reinterpret_cast<uint32_t*>(mem::host(st + 4));
    uint32_t m[16];
    memcpy(m, b, 64);
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (bb & c) | (~bb & d); g = i; }
        else if (i < 32) { f = (d & bb) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = bb ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (bb | ~d); g = (7 * i) % 16; }
        const uint32_t t = d;
        d = c; c = bb;
        bb = bb + rol(a + f + K[i] + m[g], S[i]);
        a = t;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d;
}
}  // namespace

KFUNC(XeCryptShaInit) { sha1_init(arg(ctx, 0)); }
KFUNC(XeCryptShaUpdate) { sha1_update(arg(ctx, 0), mem::host(arg(ctx, 1)), arg(ctx, 2)); }
KFUNC(XeCryptShaFinal) { sha1_final(arg(ctx, 0), arg(ctx, 1) ? mem::host(arg(ctx, 1)) : nullptr, arg(ctx, 2)); }
KFUNC(XeCryptSha) {
    // (in1, in1_size, in2, in2_size, in3, in3_size, out, out_size)
    const uint32_t st = mem::heap_alloc(0x60);
    sha1_init(st);
    for (int i = 0; i < 3; i++)
        if (arg(ctx, i * 2)) sha1_update(st, mem::host(arg(ctx, i * 2)), arg(ctx, i * 2 + 1));
    sha1_final(st, mem::host(arg(ctx, 6)), arg(ctx, 7));
    mem::heap_free(st);
}
KFUNC(XeCryptMd5Init) {
    const uint32_t st = arg(ctx, 0);
    mem::w32(st, 0);
    uint32_t* h = reinterpret_cast<uint32_t*>(mem::host(st + 4));
    h[0] = 0x67452301; h[1] = 0xefcdab89; h[2] = 0x98badcfe; h[3] = 0x10325476;
}
KFUNC(XeCryptMd5Update) {
    const uint32_t st = arg(ctx, 0);
    uint32_t count = mem::r32(st);
    uint8_t* buf = mem::host(st + 20);
    const uint8_t* p = mem::host(arg(ctx, 1));
    for (uint32_t i = 0; i < arg(ctx, 2); i++) {
        buf[count % 64] = p[i];
        if (++count % 64 == 0) md5_block(st, buf);
    }
    mem::w32(st, count);
}
KFUNC(XeCryptMd5Final) {
    const uint32_t st = arg(ctx, 0);
    uint32_t count = mem::r32(st);
    const uint64_t bits = uint64_t(count) * 8;
    uint8_t* buf = mem::host(st + 20);
    buf[count++ % 64] = 0x80;
    if (count % 64 == 0) md5_block(st, buf);
    while (count % 64 != 56) {
        buf[count++ % 64] = 0;
        if (count % 64 == 0) md5_block(st, buf);
    }
    for (int i = 0; i < 8; i++) buf[56 + i] = uint8_t(bits >> (i * 8));
    md5_block(st, buf);
    if (arg(ctx, 1)) memcpy(mem::host(arg(ctx, 1)), mem::host(st + 4), std::min<uint32_t>(arg(ctx, 2), 16));
}

// ---------------------------------------------------------------------------------------------
// XEX / loader
KFUNC(RtlImageXexHeaderField) {
    // (xex_header_base, key)
    const uint32_t hb = arg(ctx, 0), key = arg(ctx, 1);
    const uint32_t count = mem::r32(hb + 0x14);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t k = mem::r32(hb + 0x18 + i * 8), v = mem::r32(hb + 0x1C + i * 8);
        if (k == key) {
            const uint32_t sc = k & 0xFF;
            return ret(ctx, (sc == 0 || sc == 1) ? v : hb + v);
        }
    }
    ret(ctx, 0);
}
KFUNC(XexCheckExecutablePrivilege) {
    const uint32_t priv = arg(ctx, 0);
    const uint32_t flags = xex_header_field(g_module, 0x00030000);
    ret(ctx, priv < 32 ? ((flags >> priv) & 1) : 0);
}
KFUNC(XexGetModuleHandle) {
    // (name_ptr, handle_ptr)
    const std::string name = guest_cstr(arg(ctx, 0));
    uint32_t h = 0;
    if (name.empty() || !_stricmp(name.c_str(), "default.xex")) h = g_ldr_entry;
    else if (!_stricmp(name.c_str(), "xam.xex")) h = 0xF0000010;
    else if (!_stricmp(name.c_str(), "xboxkrnl.exe")) h = 0xF0000020;
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), h);
    ret(ctx, h ? X_STATUS_SUCCESS : X_STATUS_NOT_FOUND);
}
KFUNC(XexGetProcedureAddress) {
    LOGW("XexGetProcedureAddress(%08X, %u) unsupported", arg(ctx, 0), arg(ctx, 1));
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), 0);
    ret(ctx, X_STATUS_NOT_FOUND);
}
KFUNC(XexLoadImageHeaders) { ret(ctx, X_STATUS_NOT_IMPLEMENTED); }

// ---------------------------------------------------------------------------------------------
// Misc / system
KFUNC(ExGetXConfigSetting) {
    // (category, setting, buffer, buffer_size, required_size_ptr)
    const uint16_t cat = uint16_t(arg(ctx, 0)), set = uint16_t(arg(ctx, 1));
    const uint32_t buf = arg(ctx, 2), size = arg(ctx, 3);
    uint8_t value[16] = {};
    uint32_t len = 4;
    if (cat == 3 && set == 9) {  // XCONFIG_USER_LANGUAGE
        value[3] = uint8_t(cfg::get().language);
    } else if (cat == 3 && set == 10) {  // XCONFIG_USER_VIDEO_FLAGS: widescreen | 720p
        value[2] = 0x00;
        value[3] = 0x03;
    } else if (cat == 2 && set == 2) {  // XCONFIG_SECURED_AV_REGION: NTSC-M
        value[2] = 0x10;
        len = 4;
    } else if (cat == 3 && set == 0xE) {  // XCONFIG_USER_COUNTRY
        value[0] = 103;  // United States
        len = 1;
    }
    if (buf && size) memcpy(mem::host(buf), value, std::min(size, len));
    if (arg(ctx, 4)) mem::w16(arg(ctx, 4), uint16_t(len));
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(ExRegisterTitleTerminateNotification) {}
KFUNC(HalReturnToFirmware) { request_exit(0); }
KFUNC(KeBugCheck) {
    LOGE("KeBugCheck(%08X)", arg(ctx, 0));
    request_exit(4);
}
KFUNC(KeBugCheckEx) {
    LOGE("KeBugCheckEx(%08X, %08X, %08X, %08X, %08X)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4));
    request_exit(4);
}
KFUNC(KeEnableFpuExceptions) {}
KFUNC(KeLockL2) { ret(ctx, 0); }
KFUNC(KeUnlockL2) {}
KFUNC(KiApcNormalRoutineNop) {}
KFUNC(RtlRaiseException) {
    const uint32_t rec = arg(ctx, 0);
    LOGW("RtlRaiseException code %08X (lr %08llX)", rec ? mem::r32(rec) : 0, ctx.lr);
    // 0x406D1388 = MSVC SetThreadName; anything else is ignored and execution continues
}
KFUNC(RtlUnwind) { LOGW("RtlUnwind called (unsupported)"); }
KFUNC(RtlCaptureContext) {}
KFUNC(__C_specific_handler) { ret(ctx, 1); }  // ExceptionContinueSearch

// device / object namespace
KFUNC(ObCreateSymbolicLink) {
    const std::string link = ansi_string(arg(ctx, 0)), target = ansi_string(arg(ctx, 1));
    LOGI("ObCreateSymbolicLink %s -> %s", link.c_str(), target.c_str());
    std::string name = link;
    if (name.rfind("\\??\\", 0) == 0) name = name.substr(4);
    if (!name.empty() && name.back() == ':') name.pop_back();
    vfs_add_link(name, vfs_resolve(target));
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(ObDeleteSymbolicLink) {
    std::string name = ansi_string(arg(ctx, 0));
    if (name.rfind("\\??\\", 0) == 0) name = name.substr(4);
    if (!name.empty() && name.back() == ':') name.pop_back();
    vfs_remove_link(name);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(IoCreateDevice) {
    // (driver_object, device_ext_size, device_name, device_type, characteristics, exclusive, device_object_ptr)
    const uint32_t dev = mem::heap_alloc(0x100 + arg(ctx, 1));
    if (arg(ctx, 6)) mem::w32(arg(ctx, 6), dev);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(IoDeleteDevice) {}
KFUNC(IoCheckShareAccess) { ret(ctx, X_STATUS_SUCCESS); }
KFUNC(IoSetShareAccess) {}
KFUNC(IoRemoveShareAccess) {}
KFUNC(IoCompleteRequest) {}
KFUNC(IoInvalidDeviceRequest) { ret(ctx, X_STATUS_NOT_IMPLEMENTED); }
KFUNC(StfsCreateDevice) { ret(ctx, X_STATUS_SUCCESS); }
KFUNC(StfsControlDevice) { ret(ctx, X_STATUS_SUCCESS); }
