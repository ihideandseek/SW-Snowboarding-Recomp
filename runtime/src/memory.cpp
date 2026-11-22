#include "memory.h"
#include "log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <vector>

namespace mem {

uint8_t* g_base = nullptr;

namespace {

constexpr uint64_t kGuestSpace = 0x100000000ull;
constexpr uint32_t kPhysicalSize = 0x20000000;  // 512 MB
constexpr uint32_t kVirtualLo = 0x40000000, kVirtualHi = 0x7F000000;
constexpr uint32_t kHeapLo = 0x70000000, kHeapHi = 0x7F000000;  // system heap lives at the top of virtual

// On the console the 4 KB-page view is offset from physical memory: virtual 0xE0000000+x is physical x+0x1000.
// Titles depend on it (D3D converts E0 pointers to GPU addresses with the +0x1000 and reads them back through
// the 0xC0000000 view), so the E0 view maps the section starting at offset 0x1000. Its last 4 KB page has no
// physical memory behind it.
constexpr uint32_t kE0Offset = 0x1000;

HANDLE g_physical_section = nullptr;
std::mutex g_lock;

// Simple first-fit range allocator over [lo, hi).
struct RangeAllocator {
    uint32_t lo, hi;
    std::map<uint32_t, uint32_t> used;  // start -> size
    uint32_t alloc(uint32_t size, uint32_t align, uint32_t preferred = 0) {
        size = (size + align - 1) & ~(align - 1);
        if (preferred && preferred >= lo && preferred + size <= hi && fits(preferred, size)) {
            used[preferred] = size;
            return preferred;
        }
        uint32_t cur = (lo + align - 1) & ~(align - 1);
        for (auto& [s, sz] : used) {
            if (cur + size <= s) break;
            cur = std::max<uint32_t>(cur, (s + sz + align - 1) & ~(align - 1));
        }
        if (uint64_t(cur) + size > hi) return 0;
        used[cur] = size;
        return cur;
    }
    bool fits(uint32_t a, uint32_t size) const {
        auto it = used.upper_bound(a);
        if (it != used.end() && it->first < a + size) return false;
        if (it != used.begin()) {
            --it;
            if (it->first + it->second > a) return false;
        }
        return true;
    }
    uint32_t free(uint32_t a) {
        auto it = used.find(a);
        if (it == used.end()) return 0;
        uint32_t s = it->second;
        used.erase(it);
        return s;
    }
    uint32_t size_of(uint32_t a) const {
        auto it = used.upper_bound(a);
        if (it == used.begin()) return 0;
        --it;
        return (a < it->first + it->second) ? it->second : 0;
    }
    bool find(uint32_t a, uint32_t* base, uint32_t* size) const {
        auto it = used.upper_bound(a);
        if (it == used.begin()) return false;
        --it;
        if (a >= it->first + it->second) return false;
        *base = it->first;
        *size = it->second;
        return true;
    }
};

RangeAllocator g_virtual{kVirtualLo, kHeapLo};
RangeAllocator g_heap{kHeapLo, kHeapHi};
RangeAllocator g_physical{0x00010000, kPhysicalSize - 0x01000000};  // top 16 MB reserved for system

bool commit(uint32_t addr, uint32_t size) {
    return VirtualAlloc(g_base + addr, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

}  // namespace

bool init() {
    // Reserve 4 GB + slack so that every 32-bit guest address (plus a 16-byte vector) is valid.
    auto* placeholder = (uint8_t*)VirtualAlloc2(nullptr, nullptr, kGuestSpace + 0x10000, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                                PAGE_NOACCESS, nullptr, 0);
    if (!placeholder) {
        LOGE("Failed to reserve guest address space (%lu)", GetLastError());
        return false;
    }
    g_base = placeholder;
    // split the placeholder: [0, A0000000) normal, then three 512 MB physical views
    auto split = [&](uint64_t off, uint64_t size) {
        return VirtualFree(g_base + off, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != 0;
    };
    if (!split(0, 0xA0000000) || !split(0xA0000000, kPhysicalSize) || !split(0xC0000000, kPhysicalSize) ||
        !split(0xE0000000, kPhysicalSize - kE0Offset) || !split(0x100000000ull - kE0Offset, kE0Offset)) {
        LOGE("Failed to split guest placeholder (%lu)", GetLastError());
        return false;
    }
    g_physical_section = CreateFileMapping2(INVALID_HANDLE_VALUE, nullptr, FILE_MAP_READ | FILE_MAP_WRITE, PAGE_READWRITE,
                                            SEC_COMMIT, kPhysicalSize, nullptr, nullptr, 0);
    if (!g_physical_section) {
        LOGE("Failed to create physical memory section (%lu)", GetLastError());
        return false;
    }
    struct View { uint64_t guest; uint64_t offset; };
    for (const View v : {View{0xA0000000ull, 0}, View{0xC0000000ull, 0}, View{0xE0000000ull, kE0Offset}}) {
        if (!MapViewOfFile3(g_physical_section, nullptr, g_base + v.guest, v.offset, kPhysicalSize - v.offset,
                            MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)) {
            LOGE("Failed to map physical view at %08llX (%lu)", v.guest, GetLastError());
            return false;
        }
    }
    // the top page of the E0 range has no physical backing; give it private memory so stray accesses don't fault
    if (!VirtualAlloc2(nullptr, g_base + 0x100000000ull - kE0Offset, kE0Offset, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER,
                       PAGE_READWRITE, nullptr, 0)) {
        LOGE("Failed to commit top guest page (%lu)", GetLastError());
        return false;
    }
    // the low 2.5 GB is ordinary reserved memory; commit lazily per allocation
    if (!VirtualAlloc2(nullptr, g_base, 0xA0000000, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) {
        LOGE("Failed to reserve low guest range (%lu)", GetLastError());
        return false;
    }
    // GPU register aperture + image range + low null page guard are committed up front
    commit(0x7FC00000, 0x400000);  // GPU (0x7FC80000) and audio/XMA (0x7FEA0000) MMIO apertures
    commit(0x80000000, 0x10000000);
    LOGI("Guest memory at %p", g_base);
    return true;
}

void shutdown() {}

uint32_t virtual_alloc(uint32_t size, uint32_t preferred) {
    std::lock_guard lk(g_lock);
    uint32_t a = g_virtual.alloc(size, 0x10000, preferred & ~0xFFFFu);
    if (a && !commit(a, (size + 0xFFFF) & ~0xFFFFu)) {
        g_virtual.free(a);
        return 0;
    }
    if (a) memset(g_base + a, 0, size);
    return a;
}

bool virtual_free(uint32_t addr) {
    std::lock_guard lk(g_lock);
    uint32_t base, size;
    if (!g_virtual.find(addr, &base, &size)) return false;
    g_virtual.free(base);
    VirtualFree(g_base + base, size, MEM_DECOMMIT);
    return true;
}

uint32_t virtual_size(uint32_t addr) {
    std::lock_guard lk(g_lock);
    return g_virtual.size_of(addr);
}

uint32_t physical_alloc(uint32_t size, uint32_t alignment, uint32_t page_size) {
    std::lock_guard lk(g_lock);
    if (alignment < page_size) alignment = page_size;
    if (alignment < 0x1000) alignment = 0x1000;
    const uint32_t p = g_physical.alloc(size, alignment);  // physical offset, always >= 0x10000
    if (!p) return 0;
    memset(g_base + 0xA0000000 + p, 0, size);
    // choose the view that matches the requested page size, like the real kernel
    if (page_size >= 0x1000000) return 0xC0000000 + p;
    if (page_size >= 0x10000) return 0xA0000000 + p;
    return 0xE0000000 + p - kE0Offset;
}

// guest address in one of the physical views -> offset in physical memory
static uint32_t phys_offset(uint32_t addr) {
    if (addr >= 0xE0000000) return (addr - 0xE0000000 + kE0Offset) & (kPhysicalSize - 1);
    if (addr >= 0xA0000000) return (addr - 0xA0000000) & (kPhysicalSize - 1);
    return addr & (kPhysicalSize - 1);
}

bool physical_free(uint32_t addr) {
    std::lock_guard lk(g_lock);
    return g_physical.free(phys_offset(addr)) != 0;
}

uint32_t physical_size(uint32_t addr) {
    std::lock_guard lk(g_lock);
    return g_physical.size_of(phys_offset(addr));
}

uint32_t to_physical(uint32_t addr) {
    if (addr >= 0xA0000000) return phys_offset(addr);
    return addr & 0x1FFFFFFF;
}

uint32_t gpu_to_guest(uint32_t physical) {
    return 0xA0000000 + (physical & (kPhysicalSize - 1));  // every view aliases the same memory
}

uint32_t heap_alloc(uint32_t size, uint32_t align) {
    std::lock_guard lk(g_lock);
    if (align < 16) align = 16;
    uint32_t a = g_heap.alloc(size ? size : 16, align);
    if (!a) {
        LOGE("System heap exhausted (%u bytes)", size);
        return 0;
    }
    commit(a & ~0xFFFu, ((a + size + 0xFFF) & ~0xFFFu) - (a & ~0xFFFu));
    memset(g_base + a, 0, size);
    return a;
}

void heap_free(uint32_t addr) {
    std::lock_guard lk(g_lock);
    g_heap.free(addr);
}

uint32_t heap_size(uint32_t addr) {
    std::lock_guard lk(g_lock);
    return g_heap.size_of(addr);
}

bool query(uint32_t addr, uint32_t* region_base, uint32_t* region_size, bool* committed) {
    std::lock_guard lk(g_lock);
    if (g_virtual.find(addr, region_base, region_size) || g_heap.find(addr, region_base, region_size)) {
        *committed = true;
        return true;
    }
    if (addr >= 0xA0000000) {
        uint32_t b, s;
        if (g_physical.find(phys_offset(addr), &b, &s)) {
            *region_base = addr >= 0xE0000000 ? 0xE0000000 + b - kE0Offset : (addr & 0xE0000000) + b;
            *region_size = s;
            *committed = true;
            return true;
        }
    }
    *region_base = addr & ~0xFFFFu;
    *region_size = 0x10000;
    *committed = false;
    return true;
}

}  // namespace mem
