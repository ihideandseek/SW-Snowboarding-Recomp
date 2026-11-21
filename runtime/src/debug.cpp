// Diagnostics: periodic stack sampling of guest threads, resolved to recompiled function names through
// the linker map (SWSBR.map), plus the last kernel call each thread made. Enabled with SWSBR_SAMPLE=1.
#include "kernel/kernel.h"
#include "config.h"
#include "gpu/gpu.h"

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace dbg {
namespace {
struct Sym {
    uint64_t rva;
    std::string name;
};
std::vector<Sym> g_syms;
uint64_t g_image_base = 0;

void load_map() {
    std::ifstream f(cfg::exe_dir() + L"\\SWSBR.map");
    std::string line;
    uint64_t pref_base = 0x140000000;
    while (std::getline(f, line)) {
        if (line.find("Preferred load address is") != std::string::npos) {
            pref_base = std::stoull(line.substr(line.find_last_of(' ') + 1), nullptr, 16);
            continue;
        }
        // " 0001:00000000       ?name@@...  0000000140001000 f   obj"
        if (line.size() < 30 || line[0] != ' ' || line[5] != ':') continue;
        std::istringstream ss(line);
        std::string addr, name, rvabase;
        ss >> addr >> name >> rvabase;
        if (rvabase.size() != 16) continue;
        uint64_t va = std::stoull(rvabase, nullptr, 16);
        if (!va) continue;
        std::string n = name;
        if (n[0] == '?') n = n.substr(1, n.find("@@") - 1);
        g_syms.push_back({va - pref_base, n});
    }
    std::sort(g_syms.begin(), g_syms.end(), [](const Sym& a, const Sym& b) { return a.rva < b.rva; });
    g_image_base = uint64_t(GetModuleHandleW(nullptr));
    LOGI("debug: %zu symbols from SWSBR.map", g_syms.size());
}

std::string resolve(uint64_t pc) {
    const uint64_t rva = pc - g_image_base;
    auto it = std::upper_bound(g_syms.begin(), g_syms.end(), rva, [](uint64_t v, const Sym& s) { return v < s.rva; });
    if (it == g_syms.begin()) return "?";
    --it;
    char buf[32];
    snprintf(buf, sizeof(buf), "+%llX", (unsigned long long)(rva - it->rva));
    return it->name + buf;
}

std::string stack_of(HANDLE th) {
    // capture raw PCs while suspended (no allocation: the thread may hold the heap lock), resolve afterwards
    uint64_t pcs[16];
    int n = 0;
    CONTEXT c = {};
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(th) == DWORD(-1)) return "(cannot suspend)";
    if (GetThreadContext(th, &c)) {
        while (n < 16 && c.Rip) {
            pcs[n++] = c.Rip;
            DWORD64 image_base;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image_base, nullptr);
            if (!fn) {
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
                continue;
            }
            void* handler_data;
            DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, c.Rip, fn, &c, &handler_data, &frame, nullptr);
        }
    }
    ResumeThread(th);
    std::string out;
    for (int i = 0; i < n; i++) {
        const std::string s = resolve(pcs[i]);
        if (s.rfind("sub_", 0) == 0 || s.rfind("__imp__", 0) == 0 || i < 3) {
            if (!out.empty()) out += " <- ";
            out += s;
        }
    }
    return out;
}
std::once_flag g_map_once;
}  // namespace

// Host call stack of a crash, resolved to recompiled function names (sub_XXXXXXXX = guest address).
std::string crash_stack(const CONTEXT* ctx_in) {
    std::call_once(g_map_once, load_map);
    CONTEXT c = *ctx_in;
    std::string out;
    for (int i = 0; i < 16 && c.Rip; i++) {
        out += "\n    " + resolve(c.Rip);
        DWORD64 image_base = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image_base, nullptr);
        if (!fn) {
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        void* handler_data = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, c.Rip, fn, &c, &handler_data, &frame, nullptr);
    }
    return out;
}

void sampler_thread(std::vector<std::pair<uint32_t, HANDLE>> (*threads)()) {
    std::call_once(g_map_once, load_map);
    for (;;) {
        Sleep(4000);
        wchar_t peek[512];
        if (GetEnvironmentVariableW(L"SWSBR_PEEK", peek, 512)) {
            // comma separated guest addresses; "*addr" dereferences once, "addr:len" dumps len bytes (hex)
            for (wchar_t* tok = wcstok(peek, L",", nullptr); tok; tok = wcstok(nullptr, L",", nullptr)) {
                const bool deref = tok[0] == L'*';
                wchar_t* end = nullptr;
                uint32_t a = uint32_t(wcstoul(tok + deref, &end, 16));
                const uint32_t len = (end && *end == L':') ? uint32_t(wcstoul(end + 1, nullptr, 16)) : 16;
                if (deref) a = mem::r32(a);
                if (a < 0x40000000) continue;  // unmapped low memory
                for (uint32_t o = 0; o < len && o < 0x1000; o += 16)
                    LOGI("[peek] %08X: %08X %08X %08X %08X", a + o, mem::r32(a + o), mem::r32(a + o + 4),
                         mem::r32(a + o + 8), mem::r32(a + o + 12));
            }
        }
        if (GetEnvironmentVariableW(L"SWSBR_FIND", peek, 512)) {
            // logs every 4-byte aligned location in physical memory (A0 view) holding the big-endian value
            const uint32_t want = _byteswap_ulong(uint32_t(wcstoul(peek, nullptr, 16)));
            int hits = 0;
            for (uint32_t off = 0; off < 0x20000000 && hits < 32; off += 4)
                if (*reinterpret_cast<const uint32_t*>(mem::host(0xA0000000 + off)) == want) {
                    LOGI("[find] physical %08X: %08X %08X %08X %08X", off, mem::r32(0xA0000000 + off - 8),
                         mem::r32(0xA0000000 + off - 4), mem::r32(0xA0000000 + off), mem::r32(0xA0000000 + off + 4));
                    hits++;
                }
        }
        const gpu::Stats g = gpu::stats();
        LOGI("[sample] gpu: ring=%d packets=%llu draws=%llu swaps=%llu vblanks=%llu wptr=%u rptr=%u", g.ring_initialized,
             g.packets, g.draws, g.swaps, g.vblanks, mem::r32(0x7FC80714), gpu::reg(0x1C4));
        for (auto& [id, h] : threads()) {
            LOGI("[sample] guest thread %u: %s", id, stack_of(h).c_str());
            if (PPCContext* c = kernel::thread_context(id))
                LOGI("[sample]   r1=%08X r3=%08X r4=%08X r5=%08X r6=%08X r10=%08X r11=%08X r29=%08X r30=%08X r31=%08X lr=%08llX",
                     c->r[1].u32, c->r[3].u32, c->r[4].u32, c->r[5].u32, c->r[6].u32, c->r[10].u32, c->r[11].u32,
                     c->r[29].u32, c->r[30].u32, c->r[31].u32, c->lr);
        }
    }
}

}  // namespace dbg
