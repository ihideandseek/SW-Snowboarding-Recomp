// Xenon CPU state and guest-memory access primitives used by the generated code.
#pragma once

#include <cstdint>
#include <cstring>
#include <cmath>
#include <intrin.h>
#include <immintrin.h>

#ifndef PPC_FORCEINLINE
#define PPC_FORCEINLINE __forceinline
#endif

union PPCRegister {
    int8_t s8;
    uint8_t u8;
    int16_t s16;
    uint16_t u16;
    int32_t s32;
    uint32_t u32;
    int64_t s64;
    uint64_t u64;
    float f32;
    double f64;
};

// Vector registers are stored with host byte order = reversed guest byte order.
// Guest element i (big-endian numbering) of a 4 x 32-bit vector lives in host lane 3 - i.
union alignas(16) PPCVRegister {
    __m128 f;
    __m128i i;
    int8_t s8[16];
    uint8_t u8[16];
    int16_t s16[8];
    uint16_t u16[8];
    int32_t s32[4];
    uint32_t u32[4];
    float f32[4];
};

struct PPCXERRegister {
    uint8_t so;
    uint8_t ov;
    uint8_t ca;
    uint8_t pad;
    PPC_FORCEINLINE uint32_t get() const { return (uint32_t(so) << 31) | (uint32_t(ov) << 30) | (uint32_t(ca) << 29); }
    PPC_FORCEINLINE void set(uint32_t v) { so = (v >> 31) & 1; ov = (v >> 30) & 1; ca = (v >> 29) & 1; }
};

struct PPCCRField {
    uint8_t lt;
    uint8_t gt;
    uint8_t eq;
    uint8_t so;

    template <typename T>
    PPC_FORCEINLINE void compare(T a, T b, const PPCXERRegister& xer) {
        lt = a < b;
        gt = a > b;
        eq = a == b;
        so = xer.so;
    }
    PPC_FORCEINLINE void compare(double a, double b) {
        const bool un = std::isnan(a) || std::isnan(b);
        lt = !un && a < b;
        gt = !un && a > b;
        eq = !un && a == b;
        so = un;
    }
    PPC_FORCEINLINE uint32_t get_bits() const { return (uint32_t(lt) << 3) | (uint32_t(gt) << 2) | (uint32_t(eq) << 1) | so; }
    PPC_FORCEINLINE void set_bits(uint32_t v) { lt = (v >> 3) & 1; gt = (v >> 2) & 1; eq = (v >> 1) & 1; so = v & 1; }
    // AltiVec record form: CR6 = all-true | 0 | all-false | 0
    PPC_FORCEINLINE void set_vcmp(const PPCVRegister& r) {
        const int m = _mm_movemask_epi8(r.i);
        lt = m == 0xFFFF;
        gt = 0;
        eq = m == 0;
        so = 0;
    }
};

struct alignas(64) PPCContext {
    PPCRegister r[32];
    PPCRegister ctr;
    uint64_t lr;
    PPCXERRegister xer;
    PPCCRField cr[8];
    uint32_t fpscr;
    uint32_t vscr;
    uint32_t vrsave;
    uint64_t msr;
    PPCRegister reserved;  // lwarx/ldarx reservation value
    PPCRegister f[32];
    PPCVRegister v[128];

    // runtime bookkeeping (not architectural)
    uint32_t thread_id;
    void* host_thread;

    PPC_FORCEINLINE uint32_t getcr() const {
        uint32_t v = 0;
        for (int i = 0; i < 8; i++) v |= cr[i].get_bits() << ((7 - i) * 4);
        return v;
    }
    PPC_FORCEINLINE void setcr(uint32_t v, uint32_t crm) {
        for (int i = 0; i < 8; i++)
            if (crm & (0x80 >> i)) cr[i].set_bits((v >> ((7 - i) * 4)) & 0xF);
    }
    void set_fpscr(uint32_t value, uint32_t fm);
};

struct PPCFuncMapping;
typedef void PPCFunc(PPCContext& __restrict ctx, uint8_t* base);
struct PPCFuncMapping {
    uint32_t guest;
    PPCFunc* host;
};

#define PPC_FUNC(x) void x(PPCContext& __restrict ctx, uint8_t* base)
#define PPC_EXTERN_FUNC(x) extern PPC_FUNC(x)
#define PPC_FUNC_IMPL(x) PPC_FUNC(x)
#define PPC_WEAK_FUNC(x) PPC_FUNC(x)
#define PPC_FUNC_PROLOGUE() __assume(((size_t)base & 0x1F) == 0)

// --- runtime services the generated code calls into -----------------------------------------
PPCFunc* ppc_lookup_function(uint32_t guest);
[[noreturn]] void ppc_unresolved_call(PPCContext& ctx, uint32_t guest);
void ppc_trap(PPCContext& ctx, uint32_t addr);
void ppc_syscall(PPCContext& ctx, uint32_t addr);
void ppc_unimplemented(PPCContext& ctx, uint32_t addr, const char* name);
void ppc_invalid(PPCContext& ctx, uint32_t addr, uint32_t word);
uint64_t ppc_mftb();
uint64_t ppc_mfspr(PPCContext& ctx, int spr);
void ppc_mtspr(PPCContext& ctx, int spr, uint64_t v);

extern PPCFunc** g_ppc_func_table;   // indexed by (guest - PPCCodeBase) / 4
extern uint32_t g_ppc_code_base;
extern uint32_t g_ppc_code_size;

PPC_FORCEINLINE void ppc_call_indirect(PPCContext& ctx, uint8_t* base, uint32_t target) {
    const uint32_t off = target - g_ppc_code_base;
    PPCFunc* fn = (off < g_ppc_code_size) ? g_ppc_func_table[off >> 2] : nullptr;
    if (!fn) fn = ppc_lookup_function(target);
    fn(ctx, base);
}

#define PPC_CALL_INDIRECT_FUNC(x) ppc_call_indirect(ctx, base, (uint32_t)(x))
#define PPC_TRAP(a) ppc_trap(ctx, a)
#define PPC_SYSCALL(a) ppc_syscall(ctx, a)
#define PPC_UNIMPLEMENTED(a, n) ppc_unimplemented(ctx, a, n)
#define PPC_INVALID(a, w) ppc_invalid(ctx, a, w)
#define PPC_MFTB(spr) ppc_mftb()
#define PPC_MFSPR(spr) ppc_mfspr(ctx, spr)
#define PPC_MTSPR(spr, v) ppc_mtspr(ctx, spr, v)
#define PPC_MEMORY_BARRIER() _mm_mfence()

// --- big-endian guest memory ----------------------------------------------------------------
#define PPC_LOAD_U8(x) (*(volatile uint8_t*)(base + (uint32_t)(x)))
#define PPC_LOAD_U16(x) _byteswap_ushort(*(volatile uint16_t*)(base + (uint32_t)(x)))
#define PPC_LOAD_U32(x) _byteswap_ulong(*(volatile uint32_t*)(base + (uint32_t)(x)))
#define PPC_LOAD_U64(x) _byteswap_uint64(*(volatile uint64_t*)(base + (uint32_t)(x)))
#define PPC_STORE_U8(x, v) (*(volatile uint8_t*)(base + (uint32_t)(x)) = (uint8_t)(v))
#define PPC_STORE_U16(x, v) (*(volatile uint16_t*)(base + (uint32_t)(x)) = _byteswap_ushort((uint16_t)(v)))
#define PPC_STORE_U32(x, v) (*(volatile uint32_t*)(base + (uint32_t)(x)) = _byteswap_ulong((uint32_t)(v)))
#define PPC_STORE_U64(x, v) (*(volatile uint64_t*)(base + (uint32_t)(x)) = _byteswap_uint64((uint64_t)(v)))

// --- scalar helpers -------------------------------------------------------------------------
PPC_FORCEINLINE double ppc_u2f(uint32_t v) {
    float f;
    memcpy(&f, &v, 4);
    return (double)f;
}
PPC_FORCEINLINE uint32_t ppc_f2u(float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}
PPC_FORCEINLINE int32_t ppc_divw(int32_t a, int32_t b) {
    if (b == 0 || (a == INT32_MIN && b == -1)) return 0;
    return a / b;
}
PPC_FORCEINLINE int64_t ppc_divd(int64_t a, int64_t b) {
    if (b == 0 || (a == INT64_MIN && b == -1)) return 0;
    return a / b;
}
PPC_FORCEINLINE uint64_t ppc_cntlzw(uint32_t v) {
    unsigned long i;
    return _BitScanReverse(&i, v) ? 31 - i : 32;
}
PPC_FORCEINLINE uint64_t ppc_cntlzd(uint64_t v) {
    unsigned long i;
    return _BitScanReverse64(&i, v) ? 63 - i : 64;
}
PPC_FORCEINLINE int64_t ppc_fctiwz(double d) {
    if (std::isnan(d)) return (int64_t)INT32_MIN;
    if (d >= 2147483647.0) return INT32_MAX;
    if (d <= -2147483648.0) return INT32_MIN;
    return (int32_t)d;
}
PPC_FORCEINLINE int64_t ppc_fctiw(double d) {
    if (std::isnan(d)) return (int64_t)INT32_MIN;
    if (d >= 2147483647.0) return INT32_MAX;
    if (d <= -2147483648.0) return INT32_MIN;
    return (int32_t)std::nearbyint(d);
}
PPC_FORCEINLINE int64_t ppc_fctidz(double d) {
    if (std::isnan(d)) return INT64_MIN;
    if (d >= 9223372036854775807.0) return INT64_MAX;
    if (d <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)d;
}
PPC_FORCEINLINE int64_t ppc_fctid(double d) {
    if (std::isnan(d)) return INT64_MIN;
    if (d >= 9223372036854775807.0) return INT64_MAX;
    if (d <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)std::nearbyint(d);
}
