// Diagnostics: periodic stack sampling of guest threads, resolved to recompiled function names through
// the linker map (SWSBR.map), plus the last kernel call each thread made. Enabled with SWSBR_SAMPLE=1.
#include "kernel/kernel.h"
#include "config.h"
#include "gpu/gpu.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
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

// ---- write watch: SWSBR_WATCH=<guest addr hex>:<len hex>@<seconds> --------------------------------------
// Makes the host pages of that guest range read-only (physical addresses are protected in all three views)
// after the delay, and logs the host stack of each distinct writer (up to 60), then lets the write through by
// single-stepping it with the page writable.
namespace {
struct WatchRange {
    uintptr_t lo, hi;
};
WatchRange g_watch[16];
std::atomic<int> g_watch_n{0};
std::string g_follow;          // SWSBR_WATCH_FOLLOW: a writer whose guest r4 page range gets watched too
std::atomic<bool> g_followed{false};
std::mutex g_watch_mu;
std::vector<std::string> g_watch_seen;
thread_local uintptr_t t_rearm = 0;
thread_local uintptr_t t_addr = 0;
uint8_t g_value[16];     // SWSBR_WATCH_VALUE: 4 big-endian dwords as stored in guest memory
bool g_value_set = false;
uint32_t g_exact_lo = 0, g_exact_hi = 0;  // SWSBR_WATCH's own byte range (logging is limited to it)

// SWSBR_WATCH_PAGES=<addr>:<len>@<seconds>: records the first distinct writers of every 4 KB page in the range
// (then leaves the page writable); a followed copy source reports its pages' writers
uintptr_t g_pt_lo = 0, g_pt_hi = 0;
std::atomic<bool> g_pt_active{false};
std::unordered_map<uint32_t, std::vector<std::string>> g_page_writers;
constexpr size_t kPageWriters = 6;

std::string names_only(const std::string& st, int frames) {
    std::string key;
    int n = 0;
    for (size_t i = 0; i < st.size() && n <= frames; i++) {
        if (st[i] == '+') {
            while (i < st.size() && st[i] != '\n') i++;
        }
        if (i < st.size()) {
            if (st[i] == '\n') n++;
            key += st[i];
        }
    }
    return key;
}

void log_page_writers(uint32_t guest_page) {
    auto it = g_page_writers.find(guest_page);
    if (it == g_page_writers.end()) {
        LOGI("[watch] page %08X: no recorded writers", guest_page);
        return;
    }
    for (const std::string& w : it->second) LOGI("[watch] page %08X written by:%s", guest_page, w.c_str());
}

LONG CALLBACK watch_veh(EXCEPTION_POINTERS* ep) {
    const auto* rec = ep->ExceptionRecord;
    if (rec->ExceptionCode == EXCEPTION_SINGLE_STEP && t_rearm) {
        if (g_value_set && t_addr) {
            // value trace: who writes a 16-byte line equal to SWSBR_WATCH_VALUE, and who writes 4 lines after one
            const uintptr_t line = t_addr & ~uintptr_t(15);
            const char* what = !memcmp(reinterpret_cast<const void*>(line), g_value, 16)       ? "value line"
                               : !memcmp(reinterpret_cast<const void*>(line - 64), g_value, 16) ? "line +64 (c4)"
                                                                                                 : nullptr;
            if (what) {
                std::lock_guard lk(g_watch_mu);
                const std::string st = crash_stack(ep->ContextRecord);
                const std::string key = std::string(what) + names_only(st, 6);
                if (g_watch_seen.size() < 80 && std::find(g_watch_seen.begin(), g_watch_seen.end(), key) == g_watch_seen.end()) {
                    g_watch_seen.push_back(key);
                    const kernel::ThreadObject* th = kernel::current_thread();
                    const PPCContext* g = th ? th->ctx : nullptr;
                    LOGI("[watch] %s written at guest %08llX (r3 %08X r4 %08X r5 %08X lr %08llX):%s", what,
                         (unsigned long long)(t_addr - uintptr_t(mem::g_base)), g ? g->r[3].u32 : 0, g ? g->r[4].u32 : 0,
                         g ? g->r[5].u32 : 0, g ? (unsigned long long)g->lr : 0ull, st.c_str());
                }
            }
            t_addr = 0;
        }
        DWORD old;
        VirtualProtect(reinterpret_cast<void*>(t_rearm), 0x1000, PAGE_READONLY, &old);
        t_rearm = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || rec->NumberParameters < 2 || rec->ExceptionInformation[0] != 1)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t a = rec->ExceptionInformation[1];
    if (a >= g_pt_lo && a < g_pt_hi) {
        const uint32_t page = uint32_t(a - uintptr_t(mem::g_base)) & ~0xFFFu;
        bool keep = true;
        {
            std::lock_guard lk(g_watch_mu);
            auto& v = g_page_writers[page];
            const std::string st = names_only(crash_stack(ep->ContextRecord), 8);
            if (std::find(v.begin(), v.end(), st) == v.end()) v.push_back(st);
            keep = v.size() < kPageWriters;
        }
        DWORD old;
        VirtualProtect(reinterpret_cast<void*>(a & ~uintptr_t(0xFFF)), 0x1000, PAGE_READWRITE, &old);
        if (keep) {
            t_rearm = a & ~uintptr_t(0xFFF);
            ep->ContextRecord->EFlags |= 0x100;
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    bool hit = false;
    for (int i = 0, n = g_watch_n.load(); i < n; i++) hit |= a >= g_watch[i].lo && a < g_watch[i].hi;
    if (!hit) return EXCEPTION_CONTINUE_SEARCH;
    if (g_value_set) {  // value trace: no per-writer logging, check the line after the write
        DWORD old;
        VirtualProtect(reinterpret_cast<void*>(a & ~uintptr_t(0xFFF)), 0x1000, PAGE_READWRITE, &old);
        t_rearm = a & ~uintptr_t(0xFFF);
        t_addr = a;
        ep->ContextRecord->EFlags |= 0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    const uint32_t ga = uint32_t(a - uintptr_t(mem::g_base));
    if (g_exact_hi && (ga < g_exact_lo || ga >= g_exact_hi) && g_follow.empty()) {
        DWORD old;  // elsewhere on a watched page: let it through quietly
        VirtualProtect(reinterpret_cast<void*>(a & ~uintptr_t(0xFFF)), 0x1000, PAGE_READWRITE, &old);
        t_rearm = a & ~uintptr_t(0xFFF);
        ep->ContextRecord->EFlags |= 0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    {
        std::lock_guard lk(g_watch_mu);
        const kernel::ThreadObject* fth = kernel::current_thread();
        // only a copy whose destination follows a type-0 packet header for register 0x4010 (VS constant c4)
        const uint32_t dst = fth ? fth->ctx->r[3].u32 : 0;
        const uint32_t srcp = fth ? fth->ctx->r[4].u32 : 0;
        const bool c4_copy = !g_follow.empty() && !g_followed && dst >= 0xA0001000 && srcp >= 0x40000000 &&
                             srcp < 0x7F000000 && fth->ctx->r[5].u32 >= 0x400 && fth->ctx->r[5].u32 < 0x10000;
        if (g_watch_seen.size() < 60 || c4_copy) {
            const std::string st = crash_stack(ep->ContextRecord);
            if (c4_copy && st.find(g_follow) != std::string::npos && !g_followed.exchange(true)) {
                // watch the pages the copy reads from (guest r4) as well
                const uint32_t src = fth->ctx->r[4].u32 & ~0xFFFu;
                const uintptr_t lo = uintptr_t(mem::host(src - 0x1000)), hi = uintptr_t(mem::host(src + 0x2000));
                const int n = g_watch_n.load();
                if (n < 16) {
                    g_watch[n] = {lo, hi};
                    g_watch_n = n + 1;
                    DWORD old;
                    VirtualProtect(reinterpret_cast<void*>(lo), hi - lo, PAGE_READONLY, &old);
                    LOGI("[watch] following %s: now watching guest %08X-%08X (copy source %08X, %u bytes)", g_follow.c_str(),
                         src - 0x1000, src + 0x2000, fth->ctx->r[4].u32, fth->ctx->r[5].u32);
                    for (uint32_t pg = src - 0x1000; pg <= src + 0x1000; pg += 0x1000) log_page_writers(pg);
                    const uint32_t s4 = fth->ctx->r[4].u32 & ~0xFu;
                    for (uint32_t o = 0; o < 0x80; o += 16)
                        LOGI("[watch] source %08X: %08X %08X %08X %08X", s4 + o, mem::r32(s4 + o), mem::r32(s4 + o + 4),
                             mem::r32(s4 + o + 8), mem::r32(s4 + o + 12));
                    g_watch_seen.clear();
                }
            }
            // dedupe on the first three frames
            size_t cut = 0;
            for (int i = 0; i < 3 && cut != std::string::npos; i++) cut = st.find('\n', cut + 1);
            std::string key;  // function names only, without offsets
            for (size_t i = 0; i < cut && i < st.size(); i++) {
                if (st[i] == '+') {
                    while (i < st.size() && st[i] != '\n') i++;
                }
                if (i < st.size()) key += st[i];
            }
            if (g_watch_seen.size() < 60 &&
                std::find(g_watch_seen.begin(), g_watch_seen.end(), key) == g_watch_seen.end()) {
                g_watch_seen.push_back(key);
                const kernel::ThreadObject* th = kernel::current_thread();
                const PPCContext* g = th ? th->ctx : nullptr;
                LOGI("[watch] write to guest %08llX (guest r3 %08X r4 %08X r5 %08X r31 %08X lr %08llX):%s",
                     (unsigned long long)(a - uintptr_t(mem::g_base)), g ? g->r[3].u32 : 0, g ? g->r[4].u32 : 0,
                     g ? g->r[5].u32 : 0, g ? g->r[31].u32 : 0, g ? (unsigned long long)g->lr : 0ull, st.c_str());
            }
        }
    }
    DWORD old;
    VirtualProtect(reinterpret_cast<void*>(a & ~uintptr_t(0xFFF)), 0x1000, PAGE_READWRITE, &old);
    t_rearm = a & ~uintptr_t(0xFFF);
    ep->ContextRecord->EFlags |= 0x100;  // trap after the write, then re-protect
    return EXCEPTION_CONTINUE_EXECUTION;
}
// adds a write watch on [addr, addr+len) at run time (logging limited to that range)
void arm_watch(uint32_t addr, uint32_t len) {
    static bool veh = false;
    std::call_once(g_map_once, load_map);
    if (!veh) AddVectoredExceptionHandler(1, watch_veh), veh = true;
    g_exact_lo = addr, g_exact_hi = addr + len;
    const uintptr_t lo = uintptr_t(mem::host(addr)) & ~uintptr_t(0xFFF);
    const uintptr_t hi = (uintptr_t(mem::host(addr)) + len + 0xFFF) & ~uintptr_t(0xFFF);
    const int n = g_watch_n.load();
    if (n >= 16) return;
    g_watch[n] = {lo, hi};
    g_watch_n = n + 1;
    DWORD old;
    VirtualProtect(reinterpret_cast<void*>(lo), hi - lo, PAGE_READONLY, &old);
    LOGI("[watch] armed on guest %08X-%08X", addr, addr + len);
}
}  // namespace

void start_watch() {
    wchar_t spec[128];
    if (GetEnvironmentVariableW(L"SWSBR_WATCH_PAGES", spec, 128)) {
        wchar_t* end = nullptr;
        const uint32_t addr = uint32_t(wcstoul(spec, &end, 16)) & ~0xFFFu;
        uint32_t len = 0x100000, delay = 0;
        if (end && *end == L':') len = uint32_t(wcstoul(end + 1, &end, 16));
        if (end && *end == L'@') delay = uint32_t(wcstoul(end + 1, &end, 10));
        std::call_once(g_map_once, load_map);
        std::thread([addr, len, delay] {
            Sleep(delay * 1000);
            g_pt_active = true;
            AddVectoredExceptionHandler(1, watch_veh);
            g_pt_lo = uintptr_t(mem::host(addr));
            g_pt_hi = uintptr_t(mem::host(addr)) + len;
            uint32_t armed = 0;
            for (uint32_t p = 0; p < len; p += 0x1000) {
                DWORD old;
                armed += VirtualProtect(mem::host(addr + p), 0x1000, PAGE_READONLY, &old) != 0;
            }
            LOGI("[watch] page tracer on %08X-%08X: %u pages armed", addr, addr + len, armed);
        }).detach();
    }
    if (!GetEnvironmentVariableW(L"SWSBR_WATCH", spec, 128)) return;
    wchar_t* end = nullptr;
    const uint32_t addr = uint32_t(wcstoul(spec, &end, 16));
    uint32_t len = 0x1000, delay = 0;
    if (end && *end == L':') len = uint32_t(wcstoul(end + 1, &end, 16));
    if (end && *end == L'@') delay = uint32_t(wcstoul(end + 1, &end, 10));
    std::call_once(g_map_once, load_map);
    char follow[128];
    if (GetEnvironmentVariableA("SWSBR_WATCH_FOLLOW", follow, sizeof(follow))) g_follow = follow;
    if (GetEnvironmentVariableA("SWSBR_WATCH_VALUE", follow, sizeof(follow))) {
        char* p = follow;
        for (int k = 0; k < 4; k++) {
            const uint32_t v = _byteswap_ulong(uint32_t(strtoul(p, &p, 16)));
            memcpy(g_value + k * 4, &v, 4);
            while (*p == ',' || *p == ' ') p++;
        }
        g_value_set = true;
    }
    if (addr < 0xA0000000) g_exact_lo = addr, g_exact_hi = addr + len;
    std::thread([addr, len, delay] {
        Sleep(delay * 1000);
        std::vector<uint32_t> views = {addr};
        if (addr >= 0xA0000000) {  // physical: protect every alias
            const uint32_t phys = addr >= 0xE0000000 ? (addr & 0x1FFFFFFF) + 0x1000 : addr & 0x1FFFFFFF;
            views = {0xA0000000 + phys, 0xC0000000 + phys, 0xE0000000 + phys - 0x1000};
        }
        AddVectoredExceptionHandler(1, watch_veh);
        for (uint32_t v : views) {
            const uintptr_t lo = uintptr_t(mem::host(v)) & ~uintptr_t(0xFFF);
            const uintptr_t hi = (uintptr_t(mem::host(v)) + len + 0xFFF) & ~uintptr_t(0xFFF);
            g_watch[g_watch_n] = {lo, hi};
            g_watch_n++;
        }
        for (int i = 0; i < g_watch_n; i++) {
            const WatchRange& w = g_watch[i];
            DWORD old;
            const BOOL ok = VirtualProtect(reinterpret_cast<void*>(w.lo), w.hi - w.lo, PAGE_READONLY, &old);
            LOGI("[watch] guest range %08llX-%08llX armed (%d)", (unsigned long long)(w.lo - uintptr_t(mem::g_base)),
                 (unsigned long long)(w.hi - uintptr_t(mem::g_base)), ok);
        }
    }).detach();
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

bool dbg_pages_traced() { return dbg::g_pt_active; }

// ---- SWSBR_PARAMLOG: logs each distinct shader-parameter handler call (handler index, register, key) ------------
// The engine applies material/effect parameters through a 14-entry handler table (sub_826302A0 dispatches on the
// byte at parameter+6). Used to find the bone-palette parameter of skinned draws.
void ppc_override_function(uint32_t guest, PPCFunc* fn);
#define SWSBR_HANDLER(n, addr) PPC_EXTERN_FUNC(__imp__sub_##addr);
SWSBR_HANDLER(0, 82638468) SWSBR_HANDLER(1, 826384D0) SWSBR_HANDLER(2, 82638538) SWSBR_HANDLER(3, 82638580)
SWSBR_HANDLER(4, 826385C8) SWSBR_HANDLER(5, 82638600) SWSBR_HANDLER(6, 82638638) SWSBR_HANDLER(7, 82638648)
SWSBR_HANDLER(8, 82638668) SWSBR_HANDLER(9, 826386F8) SWSBR_HANDLER(10, 82638750) SWSBR_HANDLER(11, 826387E0)
#undef SWSBR_HANDLER
PPC_EXTERN_FUNC(__imp__sub_8265EB40);
namespace dbg {
namespace {
std::mutex g_param_mu;
std::vector<uint64_t> g_param_seen;
template <uint32_t Addr, PPCFunc* Fn>
PPC_FUNC(param_hook) {
    const uint32_t data = ctx.r[3].u32, reg = ctx.r[4].u32 & 0xFFFF, ctxp = ctx.r[6].u32;
    const uint64_t key = ctx.r[5].u64;
    uint32_t limit = ~0u;
    if (Addr == 0x82638668 || Addr == 0x82638750) {
        // the handler clamps the register count to *sub_8265EB40(ctx + 16, &key): evaluate it on a scratch context
        PPCContext c = ctx;
        const uint32_t key_addr = (ctx.r[1].u32 - 0x400) & ~7u;
        mem::w64(key_addr, key);
        c.r[1].u32 = ctx.r[1].u32 - 0x500;
        c.r[3].u64 = ctxp + 16;
        c.r[4].u64 = key_addr;
        __imp__sub_8265EB40(c, base);
        limit = mem::r32(c.r[3].u32);
    }
    {
        std::lock_guard lk(g_param_mu);
        const uint64_t sig = (uint64_t(Addr) << 32) ^ (uint64_t(reg) << 16) ^ key * 0x9E3779B97F4A7C15ull;
        if (g_param_seen.size() < 400 && std::find(g_param_seen.begin(), g_param_seen.end(), sig) == g_param_seen.end()) {
            g_param_seen.push_back(sig);
            LOGI("[param] handler %08X reg %u limit %d key %016llX data %08X (%08X %08X %08X %08X) ctx %08X lr %08llX", Addr, reg, int(limit),
                 (unsigned long long)key, data, data >= 0x40000000 ? mem::r32(data) : 0,
                 data >= 0x40000000 ? mem::r32(data + 4) : 0, data >= 0x40000000 ? mem::r32(data + 8) : 0,
                 data >= 0x40000000 ? mem::r32(data + 12) : 0, ctxp, (unsigned long long)ctx.lr);
        }
    }
    Fn(ctx, base);
    static std::atomic<bool> armed{false};
    if (Addr == 0x82638668 && reg >= 26 && GetEnvironmentVariableW(L"SWSBR_PARAMWATCH", nullptr, 0) && !armed.exchange(true))
        arm_watch(data, reg * 64);  // who writes this skinning palette?
    static std::atomic<int> dumps{0};
    if (Addr == 0x82638668 && reg >= 10 && dumps < 4 && ++dumps) {
        // compare the palette source with D3D's shadow vertex constants (device 0x40043880 + 1920) after the upload
        for (int r = 0; r < 8; r++) {
            const uint32_t sp = data + r * 16, dp = 0x40044000 + (4 + r) * 16;
            LOGI("[param]   src row %d: %08X %08X %08X %08X   shadow c%d: %08X %08X %08X %08X", r, mem::r32(sp),
                 mem::r32(sp + 4), mem::r32(sp + 8), mem::r32(sp + 12), 4 + r, mem::r32(dp), mem::r32(dp + 4),
                 mem::r32(dp + 8), mem::r32(dp + 12));
        }
    }
}
}  // namespace
void install_param_log() {
    if (!GetEnvironmentVariableW(L"SWSBR_PARAMLOG", nullptr, 0)) return;
    ppc_override_function(0x82638468, param_hook<0x82638468, __imp__sub_82638468>);
    ppc_override_function(0x826384D0, param_hook<0x826384D0, __imp__sub_826384D0>);
    ppc_override_function(0x82638538, param_hook<0x82638538, __imp__sub_82638538>);
    ppc_override_function(0x82638580, param_hook<0x82638580, __imp__sub_82638580>);
    ppc_override_function(0x826385C8, param_hook<0x826385C8, __imp__sub_826385C8>);
    ppc_override_function(0x82638600, param_hook<0x82638600, __imp__sub_82638600>);
    ppc_override_function(0x82638638, param_hook<0x82638638, __imp__sub_82638638>);
    ppc_override_function(0x82638648, param_hook<0x82638648, __imp__sub_82638648>);
    ppc_override_function(0x82638668, param_hook<0x82638668, __imp__sub_82638668>);
    ppc_override_function(0x826386F8, param_hook<0x826386F8, __imp__sub_826386F8>);
    ppc_override_function(0x82638750, param_hook<0x82638750, __imp__sub_82638750>);
    ppc_override_function(0x826387E0, param_hook<0x826387E0, __imp__sub_826387E0>);
    LOGI("[param] shader-parameter handlers hooked");
}
}  // namespace dbg
