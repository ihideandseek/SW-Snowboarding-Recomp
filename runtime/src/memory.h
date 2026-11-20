// Guest address space: a 4 GB reservation that mirrors the Xbox 360 memory map.
//   0x40000000-0x7EFFFFFF  virtual (64 KB pages)        NtAllocateVirtualMemory
//   0x7FC80000-0x7FCFFFFF  GPU registers (plain memory, polled by the GPU thread)
//   0x80000000-0x8FFFFFFF  executable image
//   0xA0000000-0xBFFFFFFF  physical, 64 KB pages        } all three views alias the same
//   0xC0000000-0xDFFFFFFF  physical, 16 MB pages        } 512 MB of physical memory
//   0xE0000000-0xFFFFFFFF  physical, 4 KB pages         }  (E0000000+x aliases physical x+0x1000)
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <map>

namespace mem {

extern uint8_t* g_base;

bool init();
void shutdown();

inline uint8_t* host(uint32_t guest) { return g_base + guest; }
template <class T> inline T* ptr(uint32_t guest) { return reinterpret_cast<T*>(g_base + guest); }
inline uint32_t guest(const void* p) { return uint32_t(static_cast<const uint8_t*>(p) - g_base); }

inline uint8_t r8(uint32_t a) { return g_base[a]; }
inline uint16_t r16(uint32_t a) { uint16_t v; memcpy(&v, g_base + a, 2); return _byteswap_ushort(v); }
inline uint32_t r32(uint32_t a) { uint32_t v; memcpy(&v, g_base + a, 4); return _byteswap_ulong(v); }
inline uint64_t r64(uint32_t a) { uint64_t v; memcpy(&v, g_base + a, 8); return _byteswap_uint64(v); }
inline void w8(uint32_t a, uint8_t v) { g_base[a] = v; }
inline void w16(uint32_t a, uint16_t v) { v = _byteswap_ushort(v); memcpy(g_base + a, &v, 2); }
inline void w32(uint32_t a, uint32_t v) { v = _byteswap_ulong(v); memcpy(g_base + a, &v, 4); }
inline void w64(uint32_t a, uint64_t v) { v = _byteswap_uint64(v); memcpy(g_base + a, &v, 8); }

// Allocators (thread safe). Return 0 on failure.
uint32_t virtual_alloc(uint32_t size, uint32_t preferred = 0);
bool virtual_free(uint32_t addr);
uint32_t virtual_size(uint32_t addr);
uint32_t physical_alloc(uint32_t size, uint32_t alignment, uint32_t page_size);
bool physical_free(uint32_t addr);
uint32_t physical_size(uint32_t addr);
uint32_t to_physical(uint32_t addr);  // MmGetPhysicalAddress
// GPU physical address -> a guest virtual address that aliases it. The 4 KB-page view at 0xE0000000 is offset
// by 0x1000 from physical memory, as on real hardware (virtual E0000000+x == physical x+0x1000); titles rely on
// that when they compute GPU addresses themselves.
uint32_t gpu_to_guest(uint32_t physical);
// small system allocations (pool, kernel objects, thread stacks) from a dedicated heap
uint32_t heap_alloc(uint32_t size, uint32_t align = 16);
void heap_free(uint32_t addr);
uint32_t heap_size(uint32_t addr);

// query for NtQueryVirtualMemory
bool query(uint32_t addr, uint32_t* region_base, uint32_t* region_size, bool* committed);

}  // namespace mem

// Big-endian value stored in guest memory.
template <class T>
struct be {
    T raw;
    static T swap(T v) {
        if constexpr (sizeof(T) == 1) return v;
        else if constexpr (sizeof(T) == 2) { uint16_t x; memcpy(&x, &v, 2); x = _byteswap_ushort(x); memcpy(&v, &x, 2); return v; }
        else if constexpr (sizeof(T) == 4) { uint32_t x; memcpy(&x, &v, 4); x = _byteswap_ulong(x); memcpy(&v, &x, 4); return v; }
        else { uint64_t x; memcpy(&x, &v, 8); x = _byteswap_uint64(x); memcpy(&v, &x, 8); return v; }
    }
    operator T() const { return swap(raw); }
    be& operator=(T v) { raw = swap(v); return *this; }
    T get() const { return swap(raw); }
};
