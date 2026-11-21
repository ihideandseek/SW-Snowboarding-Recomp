// Direct3D 11 back end for the Xenos command stream: translates draws, emulates EDRAM render targets with host
// render targets, performs resolves back into guest memory, and exposes the front buffer to the presenter.
#pragma once
#include <cstdint>
#include <mutex>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;

namespace gpu::render {

// Called once by the window code after it created the device. The renderer runs on the GPU command thread and
// takes device_lock() around every use of the immediate context; the presenter must do the same.
bool init(ID3D11Device* device, ID3D11DeviceContext* context);
std::mutex& device_lock();
bool ready();

// Command processor hooks (GPU thread).
void load_shader(bool pixel, const uint32_t* words /* host byte order */, uint32_t dword_count);
struct IndexInfo {
    bool indexed;
    uint32_t base;  // physical address
    uint32_t count;
    bool is32;
    uint32_t endian;
};
void draw(const uint32_t* regs, uint32_t prim_type, uint32_t vertex_count, const IndexInfo& indices);
void swap(uint32_t frontbuffer_phys, const uint32_t* fetch /* 6 dwords, host order */);

// Presenter (UI thread, under device_lock()). Returns the latest front buffer or nullptr.
ID3D11ShaderResourceView* frontbuffer(uint32_t* width, uint32_t* height);

struct Stats {
    uint64_t draws_submitted, draws_skipped, resolves, shaders, shader_failures, textures, mipped_textures;
};
Stats stats();

}  // namespace gpu::render
