// Xenos GPU front end: ring buffer / PM4 command processor, vblank interrupts and swap tracking.
#pragma once
#include <cstdint>

namespace gpu {

struct Stats {
    uint64_t packets = 0;
    uint64_t draws = 0;
    uint64_t swaps = 0;
    uint64_t vblanks = 0;
    uint32_t last_swap_width = 0, last_swap_height = 0;
    uint32_t last_frontbuffer = 0;
    bool ring_initialized = false;
};

void init();
void shutdown();
Stats stats();

// register file (shared with the future renderer)
uint32_t reg(uint32_t index);

// called by VdSwap
void on_swap(uint32_t frontbuffer_phys, uint32_t width, uint32_t height);
// first payload dword of the NOP packet VdSwap leaves in the ring: marker, front buffer address, 6 fetch dwords
extern const uint32_t kSwapMarker;
// set from VdSetGraphicsInterruptCallback
void set_interrupt_callback(uint32_t callback, uint32_t user_data);
void init_ring_buffer(uint32_t phys, uint32_t size_log2);
void enable_rptr_writeback(uint32_t phys, uint32_t block_log2);

}  // namespace gpu
