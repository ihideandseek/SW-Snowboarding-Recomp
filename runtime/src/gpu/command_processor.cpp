// PM4 command processor. It consumes the ring buffer the title's Direct3D writes, keeps the register
// file, executes synchronisation packets (memory writes, fences, waits, interrupts) and hands shader loads,
// draws, resolves and swaps to the Direct3D 11 renderer (renderer.cpp).
#include "gpu.h"
#include "renderer.h"
#include "../kernel/kernel.h"

#include <map>
#include <string>
#include <vector>

#include <atomic>
#include <timeapi.h>
#include <mutex>
#include <thread>

namespace gpu {

namespace {

constexpr uint32_t kRegCount = 0x6000;
constexpr uint32_t kMmioBase = 0x7FC80000;
constexpr uint32_t REG_CP_RB_WPTR = 0x01C5;
constexpr uint32_t REG_CP_RB_RPTR = 0x01C4;
constexpr uint32_t REG_COHER_STATUS_HOST = 0x0A31;
constexpr uint32_t REG_RBBM_STATUS = 0x05D0;

uint32_t g_regs[kRegCount];
std::atomic<uint32_t> g_ring_phys{0}, g_ring_dwords{0}, g_rptr_writeback{0};
uint32_t g_rptr = 0;
std::atomic<uint32_t> g_irq_callback{0}, g_irq_data{0};
std::mutex g_stats_lock;
Stats g_stats;
std::atomic<bool> g_running{false};
PPCContext* g_irq_ctx = nullptr;
std::mutex g_irq_lock;

inline uint32_t phys(uint32_t a) { return mem::gpu_to_guest(a); }
inline uint32_t ring_read(uint32_t index) { return mem::r32(phys(g_ring_phys + (index % g_ring_dwords) * 4)); }

uint32_t gpu_swap(uint32_t v, uint32_t endian) {
    switch (endian & 3) {
        case 1: return ((v & 0x00FF00FF) << 8) | ((v >> 8) & 0x00FF00FF);  // 8in16
        case 2: return _byteswap_ulong(v);                                   // 8in32
        case 3: return (v << 16) | (v >> 16);                                // 16in32
        default: return v;
    }
}

// value is in GPU-native order; memory is little-endian from the GPU's point of view
void gpu_store(uint32_t address, uint32_t value) {
    const uint32_t endian = address & 3;
    const uint32_t a = phys(address & ~3u);
    const uint32_t v = gpu_swap(value, endian);
    memcpy(mem::host(a), &v, 4);
}
uint32_t gpu_load(uint32_t address) {
    uint32_t v;
    memcpy(&v, mem::host(phys(address & ~3u)), 4);
    return gpu_swap(v, address & 3);
}

void dispatch_interrupt(uint32_t source, uint32_t cpu) {
    const uint32_t cb = g_irq_callback;
    if (!cb) return;
    std::lock_guard lk(g_irq_lock);
    if (!g_irq_ctx) g_irq_ctx = kernel::create_host_context("gpu-interrupt");
    PPCContext& ctx = *g_irq_ctx;
    // the handler reads the current processor number from the PCR (r13 + 0x10C)
    mem::w8(ctx.r[13].u32 + 0x10C, uint8_t(cpu));
    ctx.r[3].u64 = source;
    ctx.r[4].u64 = g_irq_data;
    kernel::call_guest(ctx, cb);
}

constexpr uint32_t REG_SCRATCH_UMSK = 0x01DC;
constexpr uint32_t REG_SCRATCH_ADDR = 0x01DD;
constexpr uint32_t REG_SCRATCH_REG0 = 0x0578;

// SWSBR_CONSTLOG: logs which packet writes vertex shader constant c4 (the first bone register), once per kind
uint32_t g_cur_packet = 0;  // 0x100 | type-3 opcode, or 0 for type 0
const bool g_constlog = GetEnvironmentVariableW(L"SWSBR_CONSTLOG", nullptr, 0) != 0;

void write_register(uint32_t index, uint32_t value) {
    if (index >= kRegCount) return;
    if (g_constlog && index == 0x4010) {
        static uint32_t seen[4] = {};
        const uint32_t k = g_cur_packet & 0x7F;
        if (!(seen[k >> 5] & (1u << (k & 31)))) {
            seen[k >> 5] |= 1u << (k & 31);
            LOGI("CONST c4 written by %s %02X (value %08X)", g_cur_packet ? "type-3 op" : "type-0", k, value);
        }
    }
    g_regs[index] = value;
    // scratch registers are mirrored to memory when enabled in SCRATCH_UMSK; D3D uses this for
    // CPU callbacks and fences that the command stream itself waits on
    if (index >= REG_SCRATCH_REG0 && index < REG_SCRATCH_REG0 + 8) {
        const uint32_t n = index - REG_SCRATCH_REG0;
        if (g_regs[REG_SCRATCH_UMSK] & (1u << n)) mem::w32(phys(g_regs[REG_SCRATCH_ADDR] + n * 4), value);
    } else if (index == REG_SCRATCH_ADDR || index == REG_SCRATCH_UMSK) {
        LOGI("GPU scratch %s = %08X", index == REG_SCRATCH_ADDR ? "ADDR" : "UMSK", value);
    }
}

bool compare(uint32_t func, uint32_t value, uint32_t ref) {
    switch (func & 7) {
        case 0: return false;
        case 1: return value < ref;
        case 2: return value <= ref;
        case 3: return value == ref;
        case 4: return value != ref;
        case 5: return value >= ref;
        case 6: return value > ref;
        default: return true;
    }
}

struct Reader {
    // reads either from the ring (wrapping) or from an indirect buffer
    uint32_t base;   // physical
    uint32_t count;  // dwords
    uint32_t pos;
    bool ring;
    uint32_t read() {
        uint32_t v = ring ? ring_read(pos) : mem::r32(phys(base + pos * 4));
        pos++;
        return v;
    }
    bool done() const { return !ring && pos >= count; }
};

void execute(Reader& r, uint32_t end_pos, int depth);

bool g_trace = GetEnvironmentVariableW(L"SWSBR_PM4", nullptr, 0) != 0;

// Predicated tiling: D3D replays a command buffer once per EDRAM tile and marks per-tile packets with the
// predicate bit (header bit 0). Such a packet runs only when the current bin select overlaps the bin mask.
uint64_t g_bin_mask = ~0ull, g_bin_select = ~0ull;
// SWSBR_BINLOG=1: log bin selects and how many predicated draws each one ran / skipped (development aid)
// (the value is a delay in seconds before logging starts)
const uint64_t g_binlog_start = [] {
    wchar_t b[16];
    return GetEnvironmentVariableW(L"SWSBR_BINLOG", b, 16) ? GetTickCount64() + uint64_t(_wtoi(b)) * 1000 : ~0ull;
}();
bool g_binlog = false;
uint32_t g_bin_ran = 0, g_bin_skipped = 0, g_binlog_lines = 0;
std::map<uint64_t, uint32_t> g_mask_hist;
std::map<std::string, uint32_t> g_mask_src;  // how bin masks were set
uint32_t g_op_hist[128];
void binlog_flush(const char* why) {
    g_binlog = GetTickCount64() >= g_binlog_start;
    if (!g_binlog || g_binlog_lines > 400 || (!g_bin_ran && !g_bin_skipped)) return;
    g_binlog_lines++;
    std::string masks;
    for (auto& [m, n] : g_mask_hist) {
        char b[48];
        snprintf(b, sizeof(b), " %llX:%u", (unsigned long long)m, n);
        masks += b;
        if (masks.size() > 300) break;
    }
    std::string src;
    for (auto& [k, n] : g_mask_src) {
        src += " " + k + ":" + std::to_string(n);
        if (src.size() > 400) break;
    }
    LOGI("BIN select %016llX (%s): predicated draws ran %u skipped %u; masks%s; packets%s", (unsigned long long)g_bin_select,
         why, g_bin_ran, g_bin_skipped, masks.c_str(), src.c_str());
    g_mask_src.clear();
    std::string ops;
    for (int i = 0; i < 128; i++)
        if (g_op_hist[i]) ops += " " + std::to_string(i) + ":" + std::to_string(g_op_hist[i]), g_op_hist[i] = 0;
    LOGI("BIN   ops (decimal opcode:count)%s", ops.c_str());
    g_bin_ran = g_bin_skipped = 0;
    g_mask_hist.clear();
}

}  // namespace
// VdSwap writes this marker into the NOP packet it leaves in the ring (see kernel_video.cpp)
extern const uint32_t kSwapMarker = 0x53574150;  // 'SWAP'
namespace {

void execute_type3(Reader& r, uint32_t header, int depth) {
    const uint32_t op = (header >> 8) & 0x7F;
    const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
    g_cur_packet = 0x100 | op;
    const uint32_t start = r.pos;
    const bool is_draw = op == 0x22 || op == 0x36;
    if (g_binlog) g_op_hist[op]++;
    if (g_binlog && (op == 0x50 || op == 0x51 || (op >= 0x60 && op <= 0x63) || op == 0x59)) {
        char k[64];
        Reader peek = r;
        snprintf(k, sizeof(k), "op%02X%s%s n%u v%08X", op, (header & 1) ? "P" : "", r.ring ? "rb" : "ib", count, peek.read());
        g_mask_src[k]++;
    }
    if (header & 1) {
        const bool pass = (g_bin_mask & g_bin_select) != 0;
        if (g_binlog && is_draw) {
            (pass ? g_bin_ran : g_bin_skipped)++;
            g_mask_hist[g_bin_mask]++;
        }
        if (!pass) {
            r.pos = start + count;
            return;
        }
    }
    if (g_trace && op != 0x22 && op != 0x36 && op != 0x2D && op != 0x10) {
        Reader peek = r;
        uint32_t d[6] = {};
        for (uint32_t i = 0; i < std::min<uint32_t>(count, 6); i++) d[i] = peek.read();
        LOGI("PM4 %s op %02X n %u: %08X %08X %08X %08X %08X %08X", r.ring ? "RB" : "IB", op, count, d[0], d[1], d[2], d[3], d[4], d[5]);
    }
    auto skip_rest = [&] { r.pos = start + count; };
    switch (op) {
        case 0x10: {  // NOP; VdSwap leaves its swap marker in one
            if (count >= 9) {
                Reader peek = r;
                if (peek.read() == kSwapMarker) {
                    uint32_t words[7];
                    for (uint32_t& w : words) w = peek.read();
                    render::swap(words[0], words + 1);
                }
            }
            skip_rest();
            break;
        }
        case 0x27: {  // IM_LOAD: shader microcode from memory
            const uint32_t addr_type = r.read(), start_size = r.read();
            const uint32_t size = start_size & 0xFFFF;
            std::vector<uint32_t> words(size);
            for (uint32_t i = 0; i < size; i++) words[i] = mem::r32(phys((addr_type & ~3u) + i * 4));
            render::load_shader((addr_type & 3) == 1, words.data(), size);
            skip_rest();
            break;
        }
        case 0x2B: {  // IM_LOAD_IMMEDIATE: shader microcode inline
            const uint32_t type = r.read(), start_size = r.read();
            const uint32_t size = std::min<uint32_t>(start_size & 0xFFFF, count - 2);
            std::vector<uint32_t> words(size);
            for (uint32_t i = 0; i < size; i++) words[i] = r.read();
            render::load_shader((type & 3) == 1, words.data(), size);
            skip_rest();
            break;
        }
        case 0x2F: {  // LOAD_ALU_CONSTANT: constants from memory
            const uint32_t address = r.read() & 0x3FFFFFFF, offset_type = r.read(), size = r.read() & 0xFFF;
            static const uint32_t bases[] = {0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
            const uint32_t type = (offset_type >> 16) & 0xFF;
            if (type < 5) {
                uint32_t index = bases[type] + (offset_type & 0x7FF);
                for (uint32_t i = 0; i < size; i++) write_register(index++, mem::r32(phys(address + i * 4)));
            }
            skip_rest();
            break;
        }
        case 0x48:  // ME_INIT
        case 0x26:  // WAIT_FOR_IDLE
        case 0x3B:  // INVALIDATE_STATE
        case 0x5E:  // CONTEXT_UPDATE
        case 0x4A:  // SET_SHADER_BASES
        case 0x2E:  // LOAD_CONSTANT_CONTEXT
        case 0x4B:  // SET_BIN_BASE_OFFSET
        case 0x23:  // VIZ_QUERY
            skip_rest();
            break;
        case 0x50: {  // SET_BIN_MASK (64-bit)
            const uint64_t hi = r.read(), lo = r.read();
            g_bin_mask = (hi << 32) | lo;
            skip_rest();
            break;
        }
        case 0x51: {  // SET_BIN_SELECT (64-bit)
            binlog_flush("0x51");
            const uint64_t hi = r.read(), lo = r.read();
            g_bin_select = (hi << 32) | lo;
            skip_rest();
            break;
        }
        case 0x60:  // SET_BIN_MASK_LO
            g_bin_mask = (g_bin_mask & 0xFFFFFFFF00000000ull) | r.read();
            skip_rest();
            break;
        case 0x61:  // SET_BIN_MASK_HI
            g_bin_mask = (g_bin_mask & 0xFFFFFFFFull) | (uint64_t(r.read()) << 32);
            skip_rest();
            break;
        case 0x62:  // SET_BIN_SELECT_LO
            binlog_flush("0x62");
            g_bin_select = (g_bin_select & 0xFFFFFFFF00000000ull) | r.read();
            skip_rest();
            break;
        case 0x63:  // SET_BIN_SELECT_HI
            g_bin_select = (g_bin_select & 0xFFFFFFFFull) | (uint64_t(r.read()) << 32);
            skip_rest();
            break;
        case 0x22:    // DRAW_INDX (viz query token, initiator, [index base, index size])
        case 0x36: {  // DRAW_INDX_2 (initiator, [inline indices])
            if (op == 0x22) r.read();
            const uint32_t initiator = r.read();
            write_register(0x21FC, initiator);
            render::IndexInfo ii{};
            const uint32_t source = (initiator >> 6) & 3;
            if (source == 0 && r.pos - start + 2 <= count) {  // DMA
                ii.indexed = true;
                ii.base = r.read();
                const uint32_t dma_size = r.read();
                ii.endian = dma_size >> 30;
                ii.is32 = (initiator >> 11) & 1;
                ii.base &= ii.is32 ? ~3u : ~1u;
                write_register(0x21FA, ii.base);
                write_register(0x21FB, dma_size);
            }
            const uint32_t num = initiator >> 16;
            ii.count = num;
            const uint32_t viz = g_regs[0x2293];
            if (source != 1 && !((viz & 1) && ((viz >> 7) & 1))) render::draw(g_regs, initiator & 0x3F, num, ii);
            {
                std::lock_guard lk(g_stats_lock);
                g_stats.draws++;
            }
            skip_rest();
            break;
        }
        case 0x34: case 0x35: {
            std::lock_guard lk(g_stats_lock);
            g_stats.draws++;
            skip_rest();
            break;
        }
        case 0x2D: {  // SET_CONSTANT
            const uint32_t offset_type = r.read();
            uint32_t index = offset_type & 0x7FF;
            const uint32_t type = (offset_type >> 16) & 0xFF;
            static const uint32_t bases[] = {0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
            uint32_t base = type < 5 ? bases[type] : 0x2000;
            if (type == 4) base = 0x2000;
            for (uint32_t i = 1; i < count; i++) write_register(base + index++, r.read());
            break;
        }
        case 0x55: {  // SET_CONSTANT2
            const uint32_t offset_type = r.read();
            uint32_t index = offset_type & 0xFFFF;
            for (uint32_t i = 1; i < count; i++) write_register(index++, r.read());
            break;
        }
        case 0x56: {  // SET_SHADER_CONSTANTS
            const uint32_t offset_type = r.read();
            uint32_t index = offset_type & 0xFFFF;
            for (uint32_t i = 1; i < count; i++) write_register(index++, r.read());
            break;
        }
        case 0x3F:    // INDIRECT_BUFFER
        case 0x37: {  // INDIRECT_BUFFER_PFD
            const uint32_t addr = r.read();
            const uint32_t size = r.read() & 0xFFFFF;
            if (depth < 4) {
                Reader ib{addr & ~3u, size, 0, false};
                execute(ib, size, depth + 1);
            }
            skip_rest();
            break;
        }
        case 0x3C: {  // WAIT_REG_MEM
            const uint32_t info = r.read(), poll = r.read(), ref = r.read(), mask = r.read(), wait = r.read();
            (void)wait;
            const uint64_t deadline = GetTickCount64() + 2000;
            for (;;) {
                uint32_t v;
                if (info & 0x10) v = gpu_load(poll);
                else {
                    const uint32_t reg = poll & 0x7FFF;
                    v = reg < kRegCount ? g_regs[reg] : 0;
                    if (reg == REG_COHER_STATUS_HOST) v = 0;  // coherency flushes complete immediately
                }
                if (compare(info, v & mask, ref)) break;
                if (GetTickCount64() > deadline || kernel::g_shutdown) {
                    LOGW("PM4 WAIT_REG_MEM timed out (info %X addr %08X ref %X mask %X)", info, poll, ref, mask);
                    break;
                }
                SwitchToThread();
            }
            skip_rest();
            break;
        }
        case 0x52:    // WAIT_REG_EQ
        case 0x53:    // WAIT_REG_GTE
            skip_rest();
            break;
        case 0x21: {  // REG_RMW
            const uint32_t info = r.read(), and_mask = r.read(), or_mask = r.read();
            const uint32_t reg = info & 0x1FFF;
            uint32_t v = reg < kRegCount ? g_regs[reg] : 0;
            v &= (info & 0x80000000) ? (reg < kRegCount ? g_regs[and_mask & 0x1FFF] : 0) : and_mask;
            v |= (info & 0x40000000) ? (reg < kRegCount ? g_regs[or_mask & 0x1FFF] : 0) : or_mask;
            write_register(reg, v);
            skip_rest();
            break;
        }
        case 0x3E: {  // REG_TO_MEM
            const uint32_t reg = r.read() & 0x7FFF, addr = r.read();
            gpu_store(addr, reg < kRegCount ? g_regs[reg] : 0);
            skip_rest();
            break;
        }
        case 0x3D: {  // MEM_WRITE
            uint32_t addr = r.read();
            for (uint32_t i = 1; i < count; i++) {
                gpu_store(addr, r.read());
                addr = ((addr & ~3u) + 4) | (addr & 3);
            }
            break;
        }
        case 0x45: {  // COND_WRITE
            const uint32_t info = r.read(), poll = r.read(), ref = r.read(), mask = r.read();
            const uint32_t waddr = r.read(), wdata = r.read();
            uint32_t v = (info & 0x10) ? gpu_load(poll) : ((poll & 0x7FFF) < kRegCount ? g_regs[poll & 0x7FFF] : 0);
            if (compare(info, v & mask, ref)) {
                if (info & 0x100) gpu_store(waddr, wdata);
                else write_register(waddr & 0x7FFF, wdata);
            }
            skip_rest();
            break;
        }
        case 0x46:  // EVENT_WRITE
            skip_rest();
            break;
        case 0x58: {  // EVENT_WRITE_SHD
            const uint32_t initiator = r.read(), addr = r.read(), value = r.read();
            uint32_t data = value;
            if (initiator & 0x80000000) {
                std::lock_guard lk(g_stats_lock);
                data = uint32_t(g_stats.swaps);
            }
            gpu_store(addr, data);
            skip_rest();
            break;
        }
        case 0x59:  // EVENT_WRITE_CFL: cache flush done event (nothing to do)
            skip_rest();
            break;
        case 0x5A: {  // EVENT_WRITE_EXT: screen extents of the previous draws
            // D3D builds predicated-tiling bin masks from these. x/y are in units of 8 pixels, z is 0..1: report the
            // whole 8192x8192 surface (values as in Xenia) so every tile keeps the draws.
            const uint32_t initiator = r.read(), addr = r.read();
            (void)initiator;
            const uint16_t extents[] = {0, 8192 >> 3, 0, 8192 >> 3, 0, 1};
            if (g_binlog && g_binlog_lines < 380) {
                const uint32_t a = phys(addr & ~3u);
                g_binlog_lines++;
                LOGI("BIN ext @%08X (endian %u, initiator %08X) before: %08X %08X %08X %08X | %08X %08X", addr & ~3u,
                     addr & 3, initiator, mem::r32(a - 4), mem::r32(a), mem::r32(a + 4), mem::r32(a + 8),
                     mem::r32(a + 12), mem::r32(a + 16));
            }
            for (int i = 0; i < 6; i++) mem::w16(phys(addr & ~3u) + i * 2, extents[i]);
            skip_rest();
            break;
        }
        case 0x5B: {  // EVENT_WRITE_ZPD: occlusion query begin/end
            // D3D writes 0xFFFFFEED into ZPass_A/B (little-endian, as the GPU sees it) when it ends a query and
            // polls until the GPU replaces the block with sample counts. Without real occlusion results, report a
            // fixed number of passing samples so queries finish and objects count as visible.
            r.read();
            const uint32_t addr = g_regs[0x2325];  // RB_SAMPLE_COUNT_ADDR
            if (addr) {
                uint32_t* block = reinterpret_cast<uint32_t*>(mem::host(phys(addr & ~3u)));
                const uint32_t kFinished = 0xFFFFFEEDu;  // host (little-endian) view of the GPU value
                const bool end = (block[0] == kFinished && block[1] == kFinished) ||
                                 (block[2] == kFinished && block[3] == kFinished) ||
                                 (block[4] == kFinished && block[5] == kFinished);
                memset(block, 0, 8 * sizeof(uint32_t));
                if (end) {
                    // SWSBR_ZPD_SAMPLES overrides the count (for testing what the game does with the results)
                    static const uint32_t kFakeSamples = [] {
                        wchar_t b[16];
                        return GetEnvironmentVariableW(L"SWSBR_ZPD_SAMPLES", b, 16) ? uint32_t(_wtoi(b)) : 1000u;
                    }();
                    block[0] = kFakeSamples;  // ZPass_A
                    block[4] = kFakeSamples;  // Total_A
                }
            }
            skip_rest();
            break;
        }
        case 0x54: {  // INTERRUPT
            const uint32_t cpu_mask = r.read();
            if (g_binlog && g_binlog_lines < 390) {
                const uint32_t blk = mem::r32(g_irq_data + 10900);
                g_binlog_lines++;
                LOGI("BIN interrupt mask %X: cb %08X item %08X", cpu_mask, blk ? mem::r32(blk + 16) : 0,
                     blk ? mem::r32(blk + 20) : 0);
            }
            for (uint32_t cpu = 0; cpu < 6; cpu++)
                if (cpu_mask & (1u << cpu)) dispatch_interrupt(1, cpu);
            skip_rest();
            break;
        }
        default:
            skip_rest();
            break;
    }
    std::lock_guard lk(g_stats_lock);
    g_stats.packets++;
}

void execute(Reader& r, uint32_t end_pos, int depth) {
    while (r.ring ? r.pos != end_pos : !r.done()) {
        const uint32_t h = r.read();
        switch (h >> 30) {
            case 0: {  // type 0: register writes
                g_cur_packet = 0;
                const uint32_t base = h & 0x7FFF;
                const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
                const bool one_reg = h & 0x8000;
                for (uint32_t i = 0; i < count; i++) write_register(one_reg ? base : base + i, r.read());
                break;
            }
            case 1: {  // type 1: two registers
                const uint32_t a = r.read(), b = r.read();
                write_register(h & 0x7FF, a);
                write_register((h >> 11) & 0x7FF, b);
                break;
            }
            case 2:  // type 2: filler
                break;
            case 3:
                execute_type3(r, h, depth);
                break;
        }
        if (r.ring) r.pos %= g_ring_dwords;
    }
}

void command_thread() {
    SetThreadDescription(GetCurrentThread(), L"GPU command processor");
    while (g_running) {
        const uint32_t dwords = g_ring_dwords;
        if (!dwords) {
            Sleep(1);
            continue;
        }
        const uint32_t wptr = mem::r32(kMmioBase + REG_CP_RB_WPTR * 4) % dwords;
        if (wptr == g_rptr) {
            SwitchToThread();
            continue;
        }
        Reader r{g_ring_phys, dwords, g_rptr, true};
        execute(r, wptr, 0);
        g_rptr = wptr;
        g_regs[REG_CP_RB_RPTR] = g_rptr;
        mem::w32(kMmioBase + REG_CP_RB_RPTR * 4, g_rptr);
        if (const uint32_t wb = g_rptr_writeback) mem::w32(phys(wb), g_rptr);
    }
}

void vblank_thread() {
    SetThreadDescription(GetCurrentThread(), L"GPU vblank");
    timeBeginPeriod(1);
    LARGE_INTEGER freq, next, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&next);
    const int64_t period = freq.QuadPart / 60;
    while (g_running) {
        next.QuadPart += period;
        for (;;) {
            QueryPerformanceCounter(&now);
            const int64_t left = next.QuadPart - now.QuadPart;
            if (left <= 0) break;
            if (left > freq.QuadPart / 500) Sleep(1);
            else SwitchToThread();
        }
        {
            std::lock_guard lk(g_stats_lock);
            g_stats.vblanks++;
        }
        // D1MODE_VBLANK_VLINE_STATUS (0x1951): bit 0 = vblank occurred; the title's handler checks it
        mem::w32(kMmioBase + 0x1951 * 4, 1);
        dispatch_interrupt(0, 2);
    }
}

}  // namespace

void init() {
    g_regs[REG_RBBM_STATUS] = 0;
    g_running = true;
    std::thread(command_thread).detach();
    std::thread(vblank_thread).detach();
}

void shutdown() { g_running = false; }

Stats stats() {
    std::lock_guard lk(g_stats_lock);
    Stats s = g_stats;
    s.ring_initialized = g_ring_dwords != 0;
    return s;
}

uint32_t reg(uint32_t index) { return index < kRegCount ? g_regs[index] : 0; }

void on_swap(uint32_t frontbuffer, uint32_t width, uint32_t height) {
    std::lock_guard lk(g_stats_lock);
    g_stats.swaps++;
    g_stats.last_frontbuffer = frontbuffer;
    g_stats.last_swap_width = width;
    g_stats.last_swap_height = height;
}

void set_interrupt_callback(uint32_t callback, uint32_t user_data) {
    g_irq_callback = callback;
    g_irq_data = user_data;
    LOGI("GPU interrupt callback %08X (%08X)", callback, user_data);
}

void init_ring_buffer(uint32_t ring_phys, uint32_t size_log2) {
    g_ring_phys = ring_phys & 0x1FFFFFFF;
    g_ring_dwords = (1u << (size_log2 + 3)) / 4;
    g_rptr = 0;
    LOGI("GPU ring buffer at %08X, %u dwords", ring_phys, uint32_t(g_ring_dwords));
}

void enable_rptr_writeback(uint32_t addr, uint32_t block_log2) {
    g_rptr_writeback = addr & 0x1FFFFFFF;
    LOGI("GPU read pointer write-back at %08X (block %u)", addr, block_log2);
}

}  // namespace gpu
