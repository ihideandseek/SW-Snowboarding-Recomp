// sws: guest-memory helpers shared by the cheat menu and the test/diagnostic code. Guest data is big-endian.
#pragma once
#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#endif
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/runtime.h>

inline uint8_t* SwsBase() { auto* rt = rex::Runtime::instance(); return rt ? rt->virtual_membase() : nullptr; }
inline uint32_t Rd32(uint8_t* base, uint32_t a) { uint32_t v; std::memcpy(&v, base + a, 4); return _byteswap_ulong(v); }
inline void Wr32(uint8_t* base, uint32_t a, uint32_t v) { v = _byteswap_ulong(v); std::memcpy(base + a, &v, 4); }
inline uint16_t Rd16(uint8_t* base, uint32_t a) { uint16_t v; std::memcpy(&v, base + a, 2); return _byteswap_ushort(v); }
inline void Wr16(uint8_t* base, uint32_t a, uint16_t v) { v = _byteswap_ushort(v); std::memcpy(base + a, &v, 2); }
inline float RdF(uint8_t* base, uint32_t a) { uint32_t v = Rd32(base, a); float f; std::memcpy(&f, &v, 4); return f; }
inline void WrF(uint8_t* base, uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); Wr32(base, a, v); }
// True if guest [a, a+n) is committed readable host memory (speculative pointers must pass this before a read).
inline bool Readable(uint8_t* base, uint32_t a, uint32_t n) {
  if (!base || a < 0x00010000u || uint64_t(a) + n >= 0xFFFF0000ull) return false;
  for (uint64_t p = a & ~0xFFFull; p < uint64_t(a) + n; p += 0x1000) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(base + p, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
  }
  return true;
}
// Seconds since the process started (same clock for the pad script, the XMA sampler and the status lines).
double SwsNow();
// Button remapping (sws_cheats.cpp, CONTROLS tab): rewrites what the game reads from the pad.
void SwsRemapPad(uint16_t& buttons, uint8_t& lt, uint8_t& rt);
