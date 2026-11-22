// Xenos shader microcode -> HLSL (Shader Model 5) translator.
#pragma once
#include <cstdint>
#include <string>

namespace gpu::shader {

enum class Stage { Vertex, Pixel };

// Shared layout of the per-draw system constant buffer (register b1) used by translated shaders.
// Keep in sync with kSystemCbuffer in shader.cpp.
struct alignas(16) SystemConstants {
    uint32_t bools[8];        // 256 bool constants
    uint32_t loops[32];       // loop constants
    float ndc_scale[4];       // VS: guest -> host clip space
    float ndc_offset[4];
    int32_t base_index;       // VS: added to the vertex index
    int32_t param_gen;        // PS: register receiving ps_param_gen, or -1
    uint32_t alpha_func;      // PS: alpha test compare function (7 = always)
    float alpha_ref;
    uint32_t vte_flags;       // bit 0: W not reciprocal, bit 1: XY divided by W, bit 2: Z divided by W
    uint32_t color_exp_bias;  // unused for now
    float pos_scale;          // PS: guest pixels per host pixel (1 / render scale)
    uint32_t pad0;
    uint32_t vfetch[96][4];   // x: buffer byte offset, y: endian, z: size in bytes
    uint32_t tex_info[32][4]; // x: swizzle | signs << 12, y: exp adjust (int), z: lod bias (float bits)
    float tex_size[32][4];    // width, height, depth of each bound texture (for unnormalised coordinates)
};

struct Translated {
    bool ok = false;
    std::string hlsl;
    std::string error;
    uint32_t vfetch_used[3] = {};  // bit mask over the 96 vertex fetch constants
    // Per vertex fetch constant: stride and furthest byte read within one vertex when every fetch is indexed by
    // the vertex index (r0.x); vfetch_any marks constants fetched some other way (upload the whole buffer).
    uint16_t vfetch_stride[96] = {};
    uint16_t vfetch_end[96] = {};
    uint32_t vfetch_any[3] = {};
    uint32_t tex_used = 0;         // bit mask over the 32 texture fetch constants
    uint8_t tex_dim[32] = {};      // FetchOpDimension per used slot (0 1D, 1 2D, 2 3D/stacked, 3 cube)
    int8_t tex_sampler[32];        // sampler register for each used slot
    uint32_t sampler_count = 0;
    uint32_t color_exports = 0;    // pixel shader: oC# written
    bool writes_depth = false;
    bool complex_flow = false;
};

Translated translate(const uint32_t* dwords /* host byte order */, uint32_t count, Stage stage);

}  // namespace gpu::shader
