// Services used by generated code: indirect-call table, traps, timebase, VMX128 pack/unpack.
#include "ppc/ppc_recomp_shared.h"
#include "log.h"
#include "memory.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <mutex>
#include <unordered_set>

extern const PPCFuncMapping PPCFuncMappings[];
extern const uint32_t PPCCodeBase;
extern const uint32_t PPCCodeSize;

PPCFunc** g_ppc_func_table = nullptr;
uint32_t g_ppc_code_base = 0;
uint32_t g_ppc_code_size = 0;

void ppc_init_function_table() {
    g_ppc_code_base = PPCCodeBase;
    g_ppc_code_size = PPCCodeSize;
    g_ppc_func_table = (PPCFunc**)VirtualAlloc(nullptr, size_t(PPCCodeSize / 4) * sizeof(PPCFunc*), MEM_COMMIT | MEM_RESERVE,
                                               PAGE_READWRITE);
    size_t n = 0;
    for (const PPCFuncMapping* m = PPCFuncMappings; m->host; m++, n++) {
        const uint32_t off = m->guest - PPCCodeBase;
        if (off < PPCCodeSize) g_ppc_func_table[off / 4] = m->host;
    }
    LOGI("Function table: %zu entries", n);
}

void ppc_override_function(uint32_t guest, PPCFunc* fn) {
    const uint32_t off = guest - g_ppc_code_base;
    if (off < g_ppc_code_size) g_ppc_func_table[off / 4] = fn;
}

static std::mutex g_report_lock;
static std::unordered_set<uint64_t> g_reported;

static bool report_once(uint64_t key) {
    std::lock_guard lk(g_report_lock);
    return g_reported.insert(key).second;
}

[[noreturn]] void ppc_unresolved_call(PPCContext& ctx, uint32_t guest) {
    LOGE("Call to unrecompiled guest address %08X (lr %08llX). Stopping.", guest, ctx.lr);
    MessageBoxA(nullptr, "The recompiled game jumped to code that was not recompiled.\nSee swsbr.log for details.",
                "SWSBR Recomp", MB_ICONERROR);
    ExitProcess(3);
}

static PPC_FUNC(ppc_null_func) {
    static std::atomic<uint32_t> count{0};
    const uint32_t n = ++count;
    if (n <= 16 || (n & (n - 1)) == 0)  // first few, then at powers of two
        LOGW("Indirect call to null target #%u, lr=%08llX r3=%08X", n, ctx.lr, ctx.r[3].u32);
}

PPCFunc* ppc_lookup_function(uint32_t guest) {
    if (guest == 0) {
        if (report_once(0)) LOGW("Indirect call through a null function pointer");
        return ppc_null_func;
    }
    const uint32_t off = guest - g_ppc_code_base;
    if (off < g_ppc_code_size && g_ppc_func_table[off / 4]) return g_ppc_func_table[off / 4];
    // fall back to the containing function's entry when a branch lands mid-function
    LOGE("No recompiled function at %08X", guest);
    return [](PPCContext& ctx, uint8_t*) { ppc_unresolved_call(ctx, uint32_t(ctx.ctr.u32)); };
}

void ppc_trap(PPCContext& ctx, uint32_t addr) {
    if (report_once((uint64_t(1) << 32) | addr)) LOGW("Guest trap at %08X (lr %08llX)", addr, ctx.lr);
}

void ppc_syscall(PPCContext& ctx, uint32_t addr) {
    if (report_once((uint64_t(2) << 32) | addr)) LOGW("Guest syscall at %08X ignored", addr);
}

void ppc_unimplemented(PPCContext& ctx, uint32_t addr, const char* name) {
    if (report_once((uint64_t(3) << 32) | addr)) LOGE("Unimplemented instruction %s at %08X", name, addr);
}

void ppc_invalid(PPCContext& ctx, uint32_t addr, uint32_t word) {
    if (report_once((uint64_t(4) << 32) | addr)) LOGE("Invalid instruction %08X at %08X", word, addr);
}

uint64_t ppc_mftb() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // Xenon timebase runs at 49.875 MHz
    return uint64_t(double(now.QuadPart) * (49875000.0 / double(freq.QuadPart)));
}

uint64_t ppc_mfspr(PPCContext& ctx, int spr) {
    switch (spr) {
        case 287: return 0x00710800;  // PVR (Xenon)
        case 1023: return ctx.thread_id % 6;  // PIR: hardware thread
        default:
            if (report_once((uint64_t(5) << 32) | spr)) LOGW("mfspr %d", spr);
            return 0;
    }
}

void ppc_mtspr(PPCContext& ctx, int spr, uint64_t v) {
    if (report_once((uint64_t(6) << 32) | spr)) LOGW("mtspr %d = %llX", spr, v);
}

void PPCContext::set_fpscr(uint32_t value, uint32_t fm) {
    uint32_t mask = 0;
    for (int i = 0; i < 8; i++)
        if (fm & (1 << i)) mask |= 0xFu << (i * 4);
    fpscr = (fpscr & ~mask) | (value & mask);
    // rounding mode (RN, bits 30-31 in IBM numbering == low 2 bits)
    static const unsigned modes[4] = {_RC_NEAR, _RC_CHOP, _RC_UP, _RC_DOWN};
    unsigned cur;
    _controlfp_s(&cur, modes[fpscr & 3], _MCW_RC);
}

// --- half floats ------------------------------------------------------------------------------
uint16_t ppc_float_to_half(float f) {
    return uint16_t(_mm_extract_epi16(_mm_cvtps_ph(_mm_set_ss(f), _MM_FROUND_TO_NEAREST_INT), 0));
}
float ppc_half_to_float(uint16_t h) {
    return _mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128(h)));
}

// --- vpkd3d128 / vupkd3d128 -------------------------------------------------------------------
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
// true the first time an unhandled pack (key 0..7) or unpack (key 0x100 | type) type is seen
static bool unhandled_d3d_type(int key) {
    static std::atomic<uint32_t> seen{0};
    const uint32_t mask = 1u << ((key & 7) + ((key >> 8) & 1) * 8);
    return !(seen.fetch_or(mask) & mask);
}

PPCVRegister vupkd3d128(const PPCVRegister& b, int type) {
    PPCVRegister r = {};
    const uint32_t w2 = G32(b, 2), w3 = G32(b, 3);
    switch (type) {
        case 0:  // D3DCOLOR: ARGB in w -> RGBA floats in [1, 2)
            G32(r, 0) = 0x3F800000 | ((w3 >> 16) & 0xFF);
            G32(r, 1) = 0x3F800000 | ((w3 >> 8) & 0xFF);
            G32(r, 2) = 0x3F800000 | (w3 & 0xFF);
            G32(r, 3) = 0x3F800000 | (w3 >> 24);
            break;
        case 1:  // NORMSHORT2 -> 3 + s * 2^-22
            G32(r, 0) = 0x40400000 + int32_t(int16_t(w3 >> 16));
            G32(r, 1) = 0x40400000 + int32_t(int16_t(w3 & 0xFFFF));
            G32(r, 2) = 0;
            G32(r, 3) = 0x3F800000;
            break;
        case 2: {  // NORMPACKED32 (2:10:10:10)
            auto s10 = [](uint32_t v) { return int32_t(v << 22) >> 22; };
            G32(r, 0) = 0x40400000 + s10(w3);
            G32(r, 1) = 0x40400000 + s10(w3 >> 10);
            G32(r, 2) = 0x40400000 + s10(w3 >> 20);
            G32(r, 3) = 0x3F800000 + (w3 >> 30);
            break;
        }
        case 3:  // FLOAT16_2
            GF32(r, 0) = ppc_half_to_float(uint16_t(w3 >> 16));
            GF32(r, 1) = ppc_half_to_float(uint16_t(w3));
            GF32(r, 2) = 0.0f;
            GF32(r, 3) = 1.0f;
            break;
        case 4:  // NORMSHORT4
            G32(r, 0) = 0x40400000 + int32_t(int16_t(w2 >> 16));
            G32(r, 1) = 0x40400000 + int32_t(int16_t(w2 & 0xFFFF));
            G32(r, 2) = 0x40400000 + int32_t(int16_t(w3 >> 16));
            G32(r, 3) = 0x40400000 + int32_t(int16_t(w3 & 0xFFFF));
            break;
        case 5:  // FLOAT16_4
            GF32(r, 0) = ppc_half_to_float(uint16_t(w2 >> 16));
            GF32(r, 1) = ppc_half_to_float(uint16_t(w2));
            GF32(r, 2) = ppc_half_to_float(uint16_t(w3 >> 16));
            GF32(r, 3) = ppc_half_to_float(uint16_t(w3));
            break;
        case 6: {  // NORMPACKED64 (4:20:20:20): x bits 0-19, y 20-39, z 40-59, w 60-63 of the 64-bit z:w pair
            const uint64_t v = (uint64_t(w2) << 32) | w3;
            auto s20 = [](uint64_t x) { return int32_t(uint32_t(x & 0xFFFFF) << 12) >> 12; };
            G32(r, 0) = 0x40400000 + s20(v);
            G32(r, 1) = 0x40400000 + s20(v >> 20);
            G32(r, 2) = 0x40400000 + s20(v >> 40);
            G32(r, 3) = 0x3F800000 + uint32_t(v >> 60);
            for (int i = 0; i < 3; i++)  // -2^19 has no positive counterpart: the hardware returns a NaN
                if (G32(r, i) == 0x40380000) G32(r, i) = 0x7FC00000;
            break;
        }
        default:
            if (unhandled_d3d_type(0x100 | type)) LOGW("vupkd3d128: unhandled type %d", type);
            r = b;
            break;
    }
    return r;
}

PPCVRegister vpkd3d128(const PPCVRegister& d, const PPCVRegister& b, int type, int shift, int pack) {
    uint32_t packed[2] = {0, 0};
    int words = 1;
    auto clamp_bits = [](float f, float lo, float hi) { return f2u(std::clamp(f, lo, hi)); };
    const float s_lo = u2f(0x40400000 - 0x8000), s_hi = u2f(0x40400000 + 0x7FFF);
    switch (type) {
        case 0: {
            const float lo = 1.0f, hi = u2f(0x3F8000FF);
            const uint32_t R = clamp_bits(GF32(b, 0), lo, hi) & 0xFF, G = clamp_bits(GF32(b, 1), lo, hi) & 0xFF;
            const uint32_t B = clamp_bits(GF32(b, 2), lo, hi) & 0xFF, A = clamp_bits(GF32(b, 3), lo, hi) & 0xFF;
            packed[0] = (A << 24) | (R << 16) | (G << 8) | B;
            break;
        }
        case 1: {
            const uint32_t x = (clamp_bits(GF32(b, 0), s_lo, s_hi) - 0x40400000) & 0xFFFF;
            const uint32_t y = (clamp_bits(GF32(b, 1), s_lo, s_hi) - 0x40400000) & 0xFFFF;
            packed[0] = (x << 16) | y;
            break;
        }
        case 2: {
            const float lo = u2f(0x40400000 - 0x1FF), hi = u2f(0x40400000 + 0x1FF);
            const uint32_t x = (clamp_bits(GF32(b, 0), lo, hi) - 0x40400000) & 0x3FF;
            const uint32_t y = (clamp_bits(GF32(b, 1), lo, hi) - 0x40400000) & 0x3FF;
            const uint32_t z = (clamp_bits(GF32(b, 2), lo, hi) - 0x40400000) & 0x3FF;
            const uint32_t w = (clamp_bits(GF32(b, 3), 1.0f, u2f(0x3F800003)) - 0x3F800000) & 0x3;
            packed[0] = x | (y << 10) | (z << 20) | (w << 30);
            break;
        }
        case 3:
            packed[0] = (uint32_t(ppc_float_to_half(GF32(b, 0))) << 16) | ppc_float_to_half(GF32(b, 1));
            break;
        case 4: {
            words = 2;
            uint32_t c[4];
            for (int i = 0; i < 4; i++) c[i] = (clamp_bits(GF32(b, i), s_lo, s_hi) - 0x40400000) & 0xFFFF;
            packed[0] = (c[0] << 16) | c[1];
            packed[1] = (c[2] << 16) | c[3];
            break;
        }
        case 5:
            words = 2;
            packed[0] = (uint32_t(ppc_float_to_half(GF32(b, 0))) << 16) | ppc_float_to_half(GF32(b, 1));
            packed[1] = (uint32_t(ppc_float_to_half(GF32(b, 2))) << 16) | ppc_float_to_half(GF32(b, 3));
            break;
        case 6: {  // NORMPACKED64 (4:20:20:20), saturated; w is taken relative to 3.0 like Xenia's packer
            words = 2;
            const float lo = u2f(0x40380001), hi = u2f(0x4047FFFF);
            const uint64_t x = clamp_bits(GF32(b, 0), lo, hi) & 0xFFFFF, y = clamp_bits(GF32(b, 1), lo, hi) & 0xFFFFF;
            const uint64_t z = clamp_bits(GF32(b, 2), lo, hi) & 0xFFFFF;
            const uint64_t w = clamp_bits(GF32(b, 3), 3.0f, u2f(0x4040000F)) & 0xF;
            const uint64_t v = x | (y << 20) | (z << 40) | (w << 60);
            packed[0] = uint32_t(v >> 32);
            packed[1] = uint32_t(v);
            break;
        }
        default:
            if (unhandled_d3d_type(type)) LOGW("vpkd3d128: unhandled type %d", type);
            return d;
    }
    // the packed result occupies guest element 3 (32-bit) or elements 2..3 (64-bit)
    uint32_t src[4] = {0, 0, words == 2 ? packed[0] : 0, words == 2 ? packed[1] : packed[0]};
    PPCVRegister r = d;
    switch (pack) {
        case 2:
            if (shift == 3) {
                G32(r, 0) = src[3];
            } else {
                G32(r, 2 - shift) = src[2];
                G32(r, 3 - shift) = src[3];
            }
            break;
        case 3:
            if (shift == 0) {
                G32(r, 2) = src[2];
                G32(r, 3) = src[3];
            } else {
                G32(r, shift == 3 ? 3 : 3 - shift) = src[2];
            }
            break;
        default:  // 32-bit
            G32(r, 3 - shift) = src[3];
            break;
    }
    return r;
}
