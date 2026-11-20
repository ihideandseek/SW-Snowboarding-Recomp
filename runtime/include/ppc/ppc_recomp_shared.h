// Helpers shared by every generated translation unit (AltiVec / VMX128 semantics).
#pragma once

#include "ppc/ppc_context.h"
#include <algorithm>
#include <climits>

#pragma warning(disable : 4102)  // unreferenced label
#pragma warning(disable : 4146)  // unary minus on unsigned
#pragma warning(disable : 4244 4267)

// guest-numbered element accessors (big-endian element order)
#define G8(x, i) ((x).u8[15 - (i)])
#define G16(x, i) ((x).u16[7 - (i)])
#define G32(x, i) ((x).u32[3 - (i)])
#define GS8(x, i) ((x).s8[15 - (i)])
#define GS16(x, i) ((x).s16[7 - (i)])
#define GS32(x, i) ((x).s32[3 - (i)])
#define GF32(x, i) ((x).f32[3 - (i)])

PPC_FORCEINLINE PPCVRegister vf(__m128 v) {
    PPCVRegister r;
    r.f = v;
    return r;
}
PPC_FORCEINLINE PPCVRegister vi(__m128i v) {
    PPCVRegister r;
    r.i = v;
    return r;
}

// --- loads / stores -------------------------------------------------------------------------
PPC_FORCEINLINE __m128i ppc_byte_reverse(__m128i v) {
    return _mm_shuffle_epi8(v, _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0));
}
PPC_FORCEINLINE PPCVRegister vload(uint8_t* base, uint32_t ea) {
    return vi(ppc_byte_reverse(_mm_load_si128((const __m128i*)(base + ea))));
}
PPC_FORCEINLINE void vstore(uint8_t* base, uint32_t ea, const PPCVRegister& v) {
    _mm_store_si128((__m128i*)(base + ea), ppc_byte_reverse(v.i));
}
inline PPCVRegister vload_left(uint8_t* base, uint32_t ea) {
    PPCVRegister r;
    const uint32_t sh = ea & 15;
    const uint8_t* p = base + (ea & ~15u);
    for (uint32_t i = 0; i < 16; i++) G8(r, i) = (i + sh < 16) ? p[i + sh] : 0;
    return r;
}
inline PPCVRegister vload_right(uint8_t* base, uint32_t ea) {
    PPCVRegister r;
    const uint32_t sh = ea & 15;
    const uint8_t* p = base + (ea & ~15u);
    for (uint32_t i = 0; i < 16; i++) G8(r, i) = (sh && i >= 16 - sh) ? p[i - (16 - sh)] : 0;
    return r;
}
inline void vstore_left(uint8_t* base, uint32_t ea, const PPCVRegister& v) {
    const uint32_t sh = ea & 15;
    for (uint32_t i = 0; i < 16 - sh; i++) base[ea + i] = G8(v, i);
}
inline void vstore_right(uint8_t* base, uint32_t ea, const PPCVRegister& v) {
    const uint32_t sh = ea & 15;
    uint8_t* p = base + (ea & ~15u);
    for (uint32_t i = 0; i < sh; i++) p[i] = G8(v, 16 - sh + i);
}
PPC_FORCEINLINE void vstore_word(uint8_t* base, uint32_t ea, const PPCVRegister& v) {
    PPC_STORE_U32(ea & ~3u, G32(v, (ea >> 2) & 3));
}
PPC_FORCEINLINE void vstore_half(uint8_t* base, uint32_t ea, const PPCVRegister& v) {
    PPC_STORE_U16(ea & ~1u, G16(v, (ea >> 1) & 7));
}
PPC_FORCEINLINE void vstore_byte(uint8_t* base, uint32_t ea, const PPCVRegister& v) {
    PPC_STORE_U8(ea, G8(v, ea & 15));
}
inline PPCVRegister vlvsl(uint32_t ea) {
    PPCVRegister r;
    for (uint32_t i = 0; i < 16; i++) G8(r, i) = uint8_t((ea & 15) + i);
    return r;
}
inline PPCVRegister vlvsr(uint32_t ea) {
    PPCVRegister r;
    for (uint32_t i = 0; i < 16; i++) G8(r, i) = uint8_t(16 - (ea & 15) + i);
    return r;
}

// --- permutes -------------------------------------------------------------------------------
inline PPCVRegister vperm(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 16; i++) {
        const int idx = G8(c, i) & 31;
        G8(r, i) = idx < 16 ? G8(a, idx) : G8(b, idx - 16);
    }
    return r;
}
PPC_FORCEINLINE PPCVRegister vsplth(const PPCVRegister& b, int host_lane) {
    return vi(_mm_set1_epi16((short)b.u16[host_lane]));
}
PPC_FORCEINLINE PPCVRegister vspltb(const PPCVRegister& b, int host_lane) {
    return vi(_mm_set1_epi8((char)b.u8[host_lane]));
}

// --- conversions ----------------------------------------------------------------------------
inline PPCVRegister vcfsx(const PPCVRegister& b, int imm) {
    return vf(_mm_mul_ps(_mm_cvtepi32_ps(b.i), _mm_set1_ps(ldexpf(1.0f, -imm))));
}
inline PPCVRegister vcfux(const PPCVRegister& b, int imm) {
    PPCVRegister r;
    const float s = ldexpf(1.0f, -imm);
    for (int i = 0; i < 4; i++) r.f32[i] = float(b.u32[i]) * s;
    return r;
}
inline PPCVRegister vctsxs(const PPCVRegister& b, int imm) {
    PPCVRegister r;
    const double s = ldexp(1.0, imm);
    for (int i = 0; i < 4; i++) {
        const double v = double(b.f32[i]) * s;
        r.s32[i] = std::isnan(v) ? 0 : v >= 2147483647.0 ? INT32_MAX : v <= -2147483648.0 ? INT32_MIN : int32_t(v);
    }
    return r;
}
inline PPCVRegister vctuxs(const PPCVRegister& b, int imm) {
    PPCVRegister r;
    const double s = ldexp(1.0, imm);
    for (int i = 0; i < 4; i++) {
        const double v = double(b.f32[i]) * s;
        r.u32[i] = std::isnan(v) || v <= 0.0 ? 0u : v >= 4294967295.0 ? UINT32_MAX : uint32_t(v);
    }
    return r;
}
inline PPCVRegister vexptefp(const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) r.f32[i] = exp2f(b.f32[i]);
    return r;
}
inline PPCVRegister vlogefp(const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) r.f32[i] = log2f(b.f32[i]);
    return r;
}

// --- integer lane ops -----------------------------------------------------------------------
#define PPC_VLOOP(N, body)                  \
    PPCVRegister r;                         \
    for (int i = 0; i < N; i++) { body; }   \
    return r;

inline PPCVRegister vadduws(const PPCVRegister& a, const PPCVRegister& b) {
    PPC_VLOOP(4, { uint64_t s = uint64_t(a.u32[i]) + b.u32[i]; r.u32[i] = s > UINT32_MAX ? UINT32_MAX : uint32_t(s); })
}
inline PPCVRegister vaddsws(const PPCVRegister& a, const PPCVRegister& b) {
    PPC_VLOOP(4, { int64_t s = int64_t(a.s32[i]) + b.s32[i]; r.s32[i] = int32_t(std::clamp<int64_t>(s, INT32_MIN, INT32_MAX)); })
}
inline PPCVRegister vsubuws(const PPCVRegister& a, const PPCVRegister& b) {
    PPC_VLOOP(4, { r.u32[i] = a.u32[i] > b.u32[i] ? a.u32[i] - b.u32[i] : 0; })
}
inline PPCVRegister vsubsws(const PPCVRegister& a, const PPCVRegister& b) {
    PPC_VLOOP(4, { int64_t s = int64_t(a.s32[i]) - b.s32[i]; r.s32[i] = int32_t(std::clamp<int64_t>(s, INT32_MIN, INT32_MAX)); })
}
inline PPCVRegister vaddcuw(const PPCVRegister& a, const PPCVRegister& b) {
    PPC_VLOOP(4, { r.u32[i] = (uint64_t(a.u32[i]) + b.u32[i]) >> 32; })
}
inline PPCVRegister vsubcuw(const PPCVRegister& a, const PPCVRegister& b) {
    PPC_VLOOP(4, { r.u32[i] = a.u32[i] >= b.u32[i]; })
}
inline PPCVRegister vavgsb(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(16, { r.s8[i] = int8_t((int(a.s8[i]) + b.s8[i] + 1) >> 1); }) }
inline PPCVRegister vavgsh(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(8, { r.s16[i] = int16_t((int(a.s16[i]) + b.s16[i] + 1) >> 1); }) }
inline PPCVRegister vavguw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.u32[i] = uint32_t((uint64_t(a.u32[i]) + b.u32[i] + 1) >> 1); }) }
inline PPCVRegister vavgsw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.s32[i] = int32_t((int64_t(a.s32[i]) + b.s32[i] + 1) >> 1); }) }

inline PPCVRegister vslb(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(16, { r.u8[i] = uint8_t(a.u8[i] << (b.u8[i] & 7)); }) }
inline PPCVRegister vslh(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(8, { r.u16[i] = uint16_t(a.u16[i] << (b.u16[i] & 15)); }) }
inline PPCVRegister vslw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.u32[i] = a.u32[i] << (b.u32[i] & 31); }) }
inline PPCVRegister vsrb(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(16, { r.u8[i] = uint8_t(a.u8[i] >> (b.u8[i] & 7)); }) }
inline PPCVRegister vsrh(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(8, { r.u16[i] = uint16_t(a.u16[i] >> (b.u16[i] & 15)); }) }
inline PPCVRegister vsrw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.u32[i] = a.u32[i] >> (b.u32[i] & 31); }) }
inline PPCVRegister vsrab(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(16, { r.s8[i] = int8_t(a.s8[i] >> (b.u8[i] & 7)); }) }
inline PPCVRegister vsrah(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(8, { r.s16[i] = int16_t(a.s16[i] >> (b.u16[i] & 15)); }) }
inline PPCVRegister vsraw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.s32[i] = a.s32[i] >> (b.u32[i] & 31); }) }
inline PPCVRegister vrlb(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(16, { r.u8[i] = _rotl8(a.u8[i], b.u8[i] & 7); }) }
inline PPCVRegister vrlh(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(8, { r.u16[i] = _rotl16(a.u16[i], b.u16[i] & 15); }) }
inline PPCVRegister vrlw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.u32[i] = _rotl(a.u32[i], b.u32[i] & 31); }) }

// whole-register shifts; guest "left" = towards guest byte 0 = host high bytes
inline PPCVRegister vsl(const PPCVRegister& a, const PPCVRegister& b) {
    const int sh = G8(b, 15) & 7;
    uint64_t lo, hi;
    memcpy(&lo, a.u8, 8);
    memcpy(&hi, a.u8 + 8, 8);
    if (sh) {
        hi = (hi << sh) | (lo >> (64 - sh));
        lo <<= sh;
    }
    PPCVRegister r;
    memcpy(r.u8, &lo, 8);
    memcpy(r.u8 + 8, &hi, 8);
    return r;
}
inline PPCVRegister vsr(const PPCVRegister& a, const PPCVRegister& b) {
    const int sh = G8(b, 15) & 7;
    uint64_t lo, hi;
    memcpy(&lo, a.u8, 8);
    memcpy(&hi, a.u8 + 8, 8);
    if (sh) {
        lo = (lo >> sh) | (hi << (64 - sh));
        hi >>= sh;
    }
    PPCVRegister r;
    memcpy(r.u8, &lo, 8);
    memcpy(r.u8 + 8, &hi, 8);
    return r;
}
inline PPCVRegister vslo(const PPCVRegister& a, const PPCVRegister& b) {
    const int sh = (G8(b, 15) >> 3) & 15;
    PPCVRegister r;
    for (int i = 0; i < 16; i++) G8(r, i) = (i + sh < 16) ? G8(a, i + sh) : 0;
    return r;
}
inline PPCVRegister vsro(const PPCVRegister& a, const PPCVRegister& b) {
    const int sh = (G8(b, 15) >> 3) & 15;
    PPCVRegister r;
    for (int i = 0; i < 16; i++) G8(r, i) = (i >= sh) ? G8(a, i - sh) : 0;
    return r;
}

// --- compares -------------------------------------------------------------------------------
inline PPCVRegister vcmpbfp(const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        const float x = a.f32[i];
        const float y = b.f32[i];
        r.u32[i] = (!(x <= y) ? 0x80000000u : 0u) | (!(x >= -y) ? 0x40000000u : 0u);
    }
    return r;
}
inline PPCVRegister vcmpgtub(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(16, { r.u8[i] = a.u8[i] > b.u8[i] ? 0xFF : 0; }) }
inline PPCVRegister vcmpgtuh(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(8, { r.u16[i] = a.u16[i] > b.u16[i] ? 0xFFFF : 0; }) }
inline PPCVRegister vcmpgtuw(const PPCVRegister& a, const PPCVRegister& b) { PPC_VLOOP(4, { r.u32[i] = a.u32[i] > b.u32[i] ? 0xFFFFFFFFu : 0; }) }

// --- packs ----------------------------------------------------------------------------------
PPC_FORCEINLINE __m128i vpk_u16_mod(__m128i lo, __m128i hi) {
    const __m128i m = _mm_set1_epi16(0xFF);
    return _mm_packus_epi16(_mm_and_si128(lo, m), _mm_and_si128(hi, m));
}
PPC_FORCEINLINE __m128i vpk_u32_mod(__m128i lo, __m128i hi) {
    const __m128i m = _mm_set1_epi32(0xFFFF);
    return _mm_packus_epi32(_mm_and_si128(lo, m), _mm_and_si128(hi, m));
}
PPC_FORCEINLINE __m128i vpk_u16_us(__m128i lo, __m128i hi) {
    const __m128i m = _mm_set1_epi16(0xFF);
    return _mm_packus_epi16(_mm_min_epu16(lo, m), _mm_min_epu16(hi, m));
}
PPC_FORCEINLINE __m128i vpk_u32_us(__m128i lo, __m128i hi) {
    const __m128i m = _mm_set1_epi32(0xFFFF);
    return _mm_packus_epi32(_mm_min_epu32(lo, m), _mm_min_epu32(hi, m));
}
inline PPCVRegister vpkpx(const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 8; i++) {
        const uint32_t s = i < 4 ? G32(a, i) : G32(b, i - 4);
        G16(r, i) = uint16_t(((s >> 9) & 0x8000) | ((s >> 9) & 0x7C00) | ((s >> 6) & 0x3E0) | ((s >> 3) & 0x1F));
    }
    return r;
}
inline PPCVRegister vupkpx(const PPCVRegister& b, int first) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        const uint16_t s = G16(b, first + i);
        const uint32_t a = (s & 0x8000) ? 0xFF : 0;
        G32(r, i) = (a << 24) | (uint32_t((s >> 10) & 0x1F) << 16) | (uint32_t((s >> 5) & 0x1F) << 8) | (s & 0x1F);
    }
    return r;
}
inline PPCVRegister vupkhpx(const PPCVRegister& b) { return vupkpx(b, 0); }
inline PPCVRegister vupklpx(const PPCVRegister& b) { return vupkpx(b, 4); }

// --- multiply / sum (guest even/odd element numbering) --------------------------------------
inline PPCVRegister vmuleub(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 8; i++) G16(r, i) = uint16_t(G8(a, 2 * i) * G8(b, 2 * i)); return r; }
inline PPCVRegister vmuloub(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 8; i++) G16(r, i) = uint16_t(G8(a, 2 * i + 1) * G8(b, 2 * i + 1)); return r; }
inline PPCVRegister vmulesb(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 8; i++) GS16(r, i) = int16_t(GS8(a, 2 * i) * GS8(b, 2 * i)); return r; }
inline PPCVRegister vmulosb(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 8; i++) GS16(r, i) = int16_t(GS8(a, 2 * i + 1) * GS8(b, 2 * i + 1)); return r; }
inline PPCVRegister vmuleuh(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 4; i++) G32(r, i) = uint32_t(G16(a, 2 * i)) * G16(b, 2 * i); return r; }
inline PPCVRegister vmulouh(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 4; i++) G32(r, i) = uint32_t(G16(a, 2 * i + 1)) * G16(b, 2 * i + 1); return r; }
inline PPCVRegister vmulesh(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 4; i++) GS32(r, i) = int32_t(GS16(a, 2 * i)) * GS16(b, 2 * i); return r; }
inline PPCVRegister vmulosh(const PPCVRegister& a, const PPCVRegister& b) { PPCVRegister r; for (int i = 0; i < 4; i++) GS32(r, i) = int32_t(GS16(a, 2 * i + 1)) * GS16(b, 2 * i + 1); return r; }

inline int32_t ppc_sat32(int64_t v) { return int32_t(std::clamp<int64_t>(v, INT32_MIN, INT32_MAX)); }
inline int16_t ppc_sat16(int32_t v) { return int16_t(std::clamp<int32_t>(v, INT16_MIN, INT16_MAX)); }

inline PPCVRegister vsum4ubs(PPCContext&, const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        uint64_t s = G32(b, i);
        for (int j = 0; j < 4; j++) s += G8(a, 4 * i + j);
        G32(r, i) = s > UINT32_MAX ? UINT32_MAX : uint32_t(s);
    }
    return r;
}
inline PPCVRegister vsum4sbs(PPCContext&, const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        int64_t s = GS32(b, i);
        for (int j = 0; j < 4; j++) s += GS8(a, 4 * i + j);
        GS32(r, i) = ppc_sat32(s);
    }
    return r;
}
inline PPCVRegister vsum4shs(PPCContext&, const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) GS32(r, i) = ppc_sat32(int64_t(GS32(b, i)) + GS16(a, 2 * i) + GS16(a, 2 * i + 1));
    return r;
}
inline PPCVRegister vsum2sws(PPCContext&, const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r = {};
    GS32(r, 1) = ppc_sat32(int64_t(GS32(a, 0)) + GS32(a, 1) + GS32(b, 1));
    GS32(r, 3) = ppc_sat32(int64_t(GS32(a, 2)) + GS32(a, 3) + GS32(b, 3));
    return r;
}
inline PPCVRegister vsumsws(PPCContext&, const PPCVRegister& a, const PPCVRegister& b) {
    PPCVRegister r = {};
    GS32(r, 3) = ppc_sat32(int64_t(GS32(a, 0)) + GS32(a, 1) + GS32(a, 2) + GS32(a, 3) + GS32(b, 3));
    return r;
}
inline PPCVRegister vmhaddshs(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPC_VLOOP(8, { r.s16[i] = ppc_sat16(((int32_t(a.s16[i]) * b.s16[i]) >> 15) + c.s16[i]); })
}
inline PPCVRegister vmhraddshs(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPC_VLOOP(8, { r.s16[i] = ppc_sat16(((int32_t(a.s16[i]) * b.s16[i] + 0x4000) >> 15) + c.s16[i]); })
}
inline PPCVRegister vmladduhm(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPC_VLOOP(8, { r.u16[i] = uint16_t(a.u16[i] * b.u16[i] + c.u16[i]); })
}
inline PPCVRegister vmsumubm(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        uint32_t s = G32(c, i);
        for (int j = 0; j < 4; j++) s += uint32_t(G8(a, 4 * i + j)) * G8(b, 4 * i + j);
        G32(r, i) = s;
    }
    return r;
}
inline PPCVRegister vmsummbm(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        int32_t s = GS32(c, i);
        for (int j = 0; j < 4; j++) s += int32_t(GS8(a, 4 * i + j)) * G8(b, 4 * i + j);
        GS32(r, i) = s;
    }
    return r;
}
inline PPCVRegister vmsumuhm(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) G32(r, i) = G32(c, i) + uint32_t(G16(a, 2 * i)) * G16(b, 2 * i) + uint32_t(G16(a, 2 * i + 1)) * G16(b, 2 * i + 1);
    return r;
}
inline PPCVRegister vmsumuhs(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) {
        uint64_t s = uint64_t(G32(c, i)) + uint32_t(G16(a, 2 * i)) * G16(b, 2 * i) + uint32_t(G16(a, 2 * i + 1)) * G16(b, 2 * i + 1);
        G32(r, i) = s > UINT32_MAX ? UINT32_MAX : uint32_t(s);
    }
    return r;
}
inline PPCVRegister vmsumshm(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++) GS32(r, i) = GS32(c, i) + int32_t(GS16(a, 2 * i)) * GS16(b, 2 * i) + int32_t(GS16(a, 2 * i + 1)) * GS16(b, 2 * i + 1);
    return r;
}
inline PPCVRegister vmsumshs(const PPCVRegister& a, const PPCVRegister& b, const PPCVRegister& c) {
    PPCVRegister r;
    for (int i = 0; i < 4; i++)
        GS32(r, i) = ppc_sat32(int64_t(GS32(c, i)) + int32_t(GS16(a, 2 * i)) * GS16(b, 2 * i) + int32_t(GS16(a, 2 * i + 1)) * GS16(b, 2 * i + 1));
    return r;
}

// --- Xbox 360 D3D pack / unpack (VMX128) ---------------------------------------------------
uint16_t ppc_float_to_half(float f);
float ppc_half_to_float(uint16_t h);
PPCVRegister vpkd3d128(const PPCVRegister& d, const PPCVRegister& b, int type, int shift, int pack);
PPCVRegister vupkd3d128(const PPCVRegister& b, int type);
