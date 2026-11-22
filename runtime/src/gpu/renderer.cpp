// Direct3D 11 back end for the Xenos command stream.
//
// EDRAM is emulated with host render targets keyed by (EDRAM base tile, pitch, format). Resolves read the host
// render target back and write the result into guest memory in the guest texture layout (tiled, endian-swapped),
// so the CPU, later texture fetches and the front buffer all see the data where the console would put it.
// Textures are untiled and uploaded on use and re-validated by content hash once per frame (and after resolves
// that overlap them).
#include "renderer.h"

#include "../config.h"
#include "../log.h"
#include "../memory.h"
#include "shader.h"
#include "xenos.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace gpu::render {
namespace {

using namespace gpu::xe;

constexpr uint32_t kTranslatorVersion = 2;  // bump when shader.cpp output changes
constexpr uint32_t kRtHeight = 2048;
// Render scale: EDRAM render targets, resolve targets and the front buffer are kept at this percentage of the
// guest size. Guest coordinates (viewports, scissors, resolve rectangles) are converted with hs().
uint32_t g_scale_pct = 100;
inline int32_t hs(int32_t v) { return int32_t(int64_t(v) * g_scale_pct / 100); }
inline uint32_t hs(uint32_t v) { return std::max<uint32_t>(uint32_t(uint64_t(v) * g_scale_pct / 100), 1u); }

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
std::mutex g_lock;
bool g_ready = false;
Stats g_stats{};
// SWSBR_NO_MIPS=1 uploads only the base level of each texture (for comparing against the old behaviour)
const bool g_mips_enabled = !GetEnvironmentVariableW(L"SWSBR_NO_MIPS", nullptr, 0);
uint64_t g_skip[8] = {};  // 0 mode, 1 shader, 2 pitch, 3 no target, 4 primitive, 5 gs, 6 index ring
std::unordered_map<uint64_t, int> g_logged;  // signatures already logged once
bool log_once(uint64_t sig) { return g_logged.emplace(sig, 1).second; }
// coarse profiling (milliseconds accumulated between periodic log lines)
double g_prof[6] = {};  // 0 draw total, 1 texture memory path, 2 resolve, 3 swap, 4 shader compile, 5 vertex upload
uint64_t g_prof_count[6] = {};
uint32_t g_rtarget_creates = 0;
struct ProfScope {
    int slot;
    LARGE_INTEGER t0;
    explicit ProfScope(int s) : slot(s) { QueryPerformanceCounter(&t0); }
    ~ProfScope() {
        LARGE_INTEGER t1, f;
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&f);
        g_prof[slot] += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
        g_prof_count[slot]++;
    }
};
uint64_t g_frame = 1;
bool g_dump_shaders = GetEnvironmentVariableW(L"SWSBR_DUMP_SHADERS", nullptr, 0) != 0;
bool g_verbose = GetEnvironmentVariableW(L"SWSBR_RLOG", nullptr, 0) != 0;  // per-texture / per-target logging
std::filesystem::path g_cache_dir;

template <class T>
void release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

uint64_t hash64(const void* data, size_t n, uint64_t seed = 0) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed ^ (0x9E3779B97F4A7C15ull * (n + 1));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t k;
        memcpy(&k, p + i, 8);
        k *= 0x87C37B91114253D5ull;
        k = _rotl64(k, 31);
        k *= 0x4CF5AD432745937Full;
        h ^= k;
        h = _rotl64(h, 27) * 5 + 0x52DCE729;
    }
    uint64_t t = 0;
    for (size_t j = 0; i < n; i++, j++) t |= uint64_t(p[i]) << (j * 8);
    h ^= t * 0x87C37B91114253D5ull;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    return h;
}

inline uint8_t* gmem(uint32_t phys) { return mem::host(mem::gpu_to_guest(phys)); }

uint32_t gpu_swap32(uint32_t v, uint32_t e) {
    switch (e & 3) {
        case 1: return ((v & 0x00FF00FF) << 8) | ((v >> 8) & 0x00FF00FF);
        case 2: return _byteswap_ulong(v);
        case 3: return (v << 16) | (v >> 16);
        default: return v;
    }
}

float half_to_float(uint16_t h) {
    const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
    uint32_t f;
    if (e == 0) {
        if (!m) f = s << 31;
        else {
            int ee = -1;
            uint32_t mm = m;
            do { ee++; mm <<= 1; } while (!(mm & 0x400));
            f = (s << 31) | (uint32_t(127 - 15 - ee) << 23) | ((mm & 0x3FF) << 13);
        }
    } else if (e == 31) f = (s << 31) | 0x7F800000 | (m << 13);
    else f = (s << 31) | ((e + 112) << 23) | (m << 13);
    float r;
    memcpy(&r, &f, 4);
    return r;
}
uint16_t float_to_half(float v) {
    uint32_t f;
    memcpy(&f, &v, 4);
    const uint32_t s = (f >> 16) & 0x8000;
    int32_t e = int32_t((f >> 23) & 0xFF) - 112;
    uint32_t m = f & 0x7FFFFF;
    if (((f >> 23) & 0xFF) == 0xFF) return uint16_t(s | 0x7C00 | (m ? 0x200 : 0));
    if (e <= 0) {
        if (e < -10) return uint16_t(s);
        m |= 0x800000;
        return uint16_t(s | (m >> (14 - e)));
    }
    if (e >= 31) return uint16_t(s | 0x7C00);
    return uint16_t(s | (e << 10) | (m >> 13));
}
float f24_to_f32(uint32_t v) {
    v &= 0xFFFFFF;
    if (!v) return 0.0f;
    uint32_t mant = v & 0xFFFFF, exp = v >> 20;
    if (!exp) {
        // denormal
        unsigned long msb;
        _BitScanReverse(&msb, mant);
        const uint32_t shift = 20 - msb;
        mant = (mant << shift) & 0xFFFFF;
        exp = 1 - shift;
        const int32_t e32 = int32_t(exp) + 112;
        const uint32_t f = (uint32_t(e32) << 23) | (mant << 3);
        float r;
        memcpy(&r, &f, 4);
        return r;
    }
    const uint32_t f = ((exp + 112) << 23) | (mant << 3);
    float r;
    memcpy(&r, &f, 4);
    return r;
}
uint32_t f32_to_f24(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 2.0f) return 0xFFFFFF;
    uint32_t f;
    memcpy(&f, &v, 4);
    int32_t e = int32_t(f >> 23) - 112;
    uint32_t m = (f & 0x7FFFFF);
    if (e <= 0) {
        m |= 0x800000;
        const int32_t sh = 1 - e + 3;
        if (sh > 24) return 0;
        return (m >> sh) & 0xFFFFF;
    }
    uint32_t r = (uint32_t(e) << 20) | ((m + 4) >> 3);
    return std::min<uint32_t>(r, 0xFFFFFF);
}

// ---- shaders -------------------------------------------------------------------------------------------
struct Shader {
    shader::Translated info;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    bool failed = false;
    uint64_t hash = 0;
    std::vector<char> code;  // DXBC, kept for debug stream output
};
std::unordered_map<uint64_t, Shader*> g_shaders;
Shader* g_cur_vs = nullptr;
Shader* g_cur_ps = nullptr;

bool compile(Shader& s, bool pixel) {
    const std::filesystem::path bin = g_cache_dir / (std::to_string(s.hash) + (pixel ? ".ps3" : ".vs3"));
    std::vector<char> code;
    {
        std::ifstream f(bin, std::ios::binary);
        if (f) code.assign(std::istreambuf_iterator<char>(f), {});
    }
    if (code.empty()) {
        ID3DBlob *blob = nullptr, *err = nullptr;
        const HRESULT hr = D3DCompile(s.info.hlsl.data(), s.info.hlsl.size(), pixel ? "xenos_ps" : "xenos_vs", nullptr,
                                      nullptr, "main", pixel ? "ps_5_0" : "vs_5_0",
                                      D3DCOMPILE_OPTIMIZATION_LEVEL1 | D3DCOMPILE_IEEE_STRICTNESS, 0, &blob, &err);
        if (FAILED(hr)) {
            LOGE("Shader %016llX (%s) failed to compile: %s", s.hash, pixel ? "pixel" : "vertex",
                 err ? (const char*)err->GetBufferPointer() : "?");
            std::ofstream(g_cache_dir / ("failed_" + std::to_string(s.hash) + ".hlsl")) << s.info.hlsl;
            release(err);
            return false;
        }
        release(err);
        code.assign((char*)blob->GetBufferPointer(), (char*)blob->GetBufferPointer() + blob->GetBufferSize());
        blob->Release();
        std::ofstream(bin, std::ios::binary).write(code.data(), code.size());
    }
    s.code = code;
    HRESULT hr = pixel ? g_dev->CreatePixelShader(code.data(), code.size(), nullptr, &s.ps)
                       : g_dev->CreateVertexShader(code.data(), code.size(), nullptr, &s.vs);
    return SUCCEEDED(hr);
}

// ---- render targets ----------------------------------------------------------------------------------
struct RenderTarget {
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;  // raw (non-sRGB) view used by GPU resolves
    DXGI_FORMAT view_format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0, height = 0;
    bool depth = false;
    uint32_t guest_format = 0;
};
std::unordered_map<uint64_t, RenderTarget*> g_rts;

DXGI_FORMAT color_rt_format(uint32_t f, DXGI_FORMAT* typeless) {
    switch (ColorRTFormat(f)) {
        case ColorRTFormat::k8888: *typeless = DXGI_FORMAT_R8G8B8A8_TYPELESS; return DXGI_FORMAT_R8G8B8A8_UNORM;
        case ColorRTFormat::k8888_GAMMA: *typeless = DXGI_FORMAT_R8G8B8A8_TYPELESS; return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case ColorRTFormat::k2_10_10_10:
        case ColorRTFormat::k2_10_10_10_AS_10_10_10_10:
            *typeless = DXGI_FORMAT_R10G10B10A2_TYPELESS;
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case ColorRTFormat::k16_16_FLOAT:
        case ColorRTFormat::k16_16:
            *typeless = DXGI_FORMAT_R16G16_TYPELESS;
            return DXGI_FORMAT_R16G16_FLOAT;
        case ColorRTFormat::k32_FLOAT: *typeless = DXGI_FORMAT_R32_TYPELESS; return DXGI_FORMAT_R32_FLOAT;
        case ColorRTFormat::k32_32_FLOAT: *typeless = DXGI_FORMAT_R32G32_TYPELESS; return DXGI_FORMAT_R32G32_FLOAT;
        default: *typeless = DXGI_FORMAT_R16G16B16A16_TYPELESS; return DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
}

RenderTarget* get_rt(uint32_t base_tile, uint32_t pitch, uint32_t format, bool depth) {
    const uint64_t key = uint64_t(base_tile) | (uint64_t(pitch) << 12) | (uint64_t(format) << 28) | (uint64_t(depth) << 40);
    auto it = g_rts.find(key);
    if (it != g_rts.end()) return it->second;
    auto* rt = new RenderTarget;
    rt->width = hs(std::max<uint32_t>(pitch, 1));
    rt->height = hs(kRtHeight);
    rt->depth = depth;
    rt->guest_format = format;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = rt->width;
    td.Height = rt->height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    HRESULT hr;
    if (depth) {
        const bool f24 = format == uint32_t(DepthRTFormat::D24FS8);
        td.Format = f24 ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R24G8_TYPELESS;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        hr = g_dev->CreateTexture2D(&td, nullptr, &rt->tex);
        if (SUCCEEDED(hr)) {
            D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
            dd.Format = rt->view_format = f24 ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D24_UNORM_S8_UINT;
            dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            hr = g_dev->CreateDepthStencilView(rt->tex, &dd, &rt->dsv);
            D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
            sv.Format = f24 ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            g_dev->CreateShaderResourceView(rt->tex, &sv, &rt->srv);
        }
        if (SUCCEEDED(hr)) g_ctx->ClearDepthStencilView(rt->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    } else {
        DXGI_FORMAT typeless;
        rt->view_format = color_rt_format(format, &typeless);
        td.Format = typeless;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        hr = g_dev->CreateTexture2D(&td, nullptr, &rt->tex);
        if (SUCCEEDED(hr)) {
            D3D11_RENDER_TARGET_VIEW_DESC rd = {};
            rd.Format = rt->view_format;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            hr = g_dev->CreateRenderTargetView(rt->tex, &rd, &rt->rtv);
            D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
            sv.Format = rt->view_format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM : rt->view_format;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            g_dev->CreateShaderResourceView(rt->tex, &sv, &rt->srv);
        }
        if (SUCCEEDED(hr)) {
            const float z[4] = {};
            g_ctx->ClearRenderTargetView(rt->rtv, z);
        }
    }
    if (FAILED(hr)) {
        LOGE("Failed to create %s render target %ux%u format %u (%08X)", depth ? "depth" : "color", rt->width,
             rt->height, format, hr);
        release(rt->tex);
    } else if (g_verbose) {
        LOGI("EDRAM %s target: base tile %u, pitch %u, format %u", depth ? "depth" : "color", base_tile, pitch, format);
    }
    g_rts[key] = rt;
    return rt;
}

// ---- textures ------------------------------------------------------------------------------------------
struct HostFormat {
    DXGI_FORMAT fmt;
    uint32_t host_bpb;  // bytes per host block (direct copies keep the guest size)
    int conv;           // 0 direct copy
};
enum Conv { kDirect = 0, k565, k1555, k4444, k24_8, k24_8F, k10_11_11, k11_11_10, k655, kZero };

HostFormat host_format(TextureFormat f, bool is_signed) {
    switch (f) {
        case TextureFormat::k8_8_8_8: case TextureFormat::k8_8_8_8_A: case TextureFormat::k8_8_8_8_AS_16_16_16_16:
        case TextureFormat::k8_8_8_8_GAMMA_EDRAM:
            return {is_signed ? DXGI_FORMAT_R8G8B8A8_SNORM : DXGI_FORMAT_R8G8B8A8_UNORM, 4, kDirect};
        case TextureFormat::k2_10_10_10: case TextureFormat::k2_10_10_10_AS_16_16_16_16:
            return {DXGI_FORMAT_R10G10B10A2_UNORM, 4, kDirect};
        case TextureFormat::kDXT1: case TextureFormat::kDXT1_AS_16_16_16_16: return {DXGI_FORMAT_BC1_UNORM, 8, kDirect};
        case TextureFormat::kDXT2_3: case TextureFormat::kDXT2_3_AS_16_16_16_16: return {DXGI_FORMAT_BC2_UNORM, 16, kDirect};
        case TextureFormat::kDXT4_5: case TextureFormat::kDXT4_5_AS_16_16_16_16: return {DXGI_FORMAT_BC3_UNORM, 16, kDirect};
        case TextureFormat::kDXN: return {is_signed ? DXGI_FORMAT_BC5_SNORM : DXGI_FORMAT_BC5_UNORM, 16, kDirect};
        case TextureFormat::kDXT5A: return {is_signed ? DXGI_FORMAT_BC4_SNORM : DXGI_FORMAT_BC4_UNORM, 8, kDirect};
        case TextureFormat::k8: case TextureFormat::k8_A: case TextureFormat::k8_B:
            return {is_signed ? DXGI_FORMAT_R8_SNORM : DXGI_FORMAT_R8_UNORM, 1, kDirect};
        case TextureFormat::k8_8: return {is_signed ? DXGI_FORMAT_R8G8_SNORM : DXGI_FORMAT_R8G8_UNORM, 2, kDirect};
        case TextureFormat::k16: return {is_signed ? DXGI_FORMAT_R16_SNORM : DXGI_FORMAT_R16_UNORM, 2, kDirect};
        case TextureFormat::k16_16: return {is_signed ? DXGI_FORMAT_R16G16_SNORM : DXGI_FORMAT_R16G16_UNORM, 4, kDirect};
        case TextureFormat::k16_16_16_16:
            return {is_signed ? DXGI_FORMAT_R16G16B16A16_SNORM : DXGI_FORMAT_R16G16B16A16_UNORM, 8, kDirect};
        case TextureFormat::k16_FLOAT: return {DXGI_FORMAT_R16_FLOAT, 2, kDirect};
        case TextureFormat::k16_16_FLOAT: return {DXGI_FORMAT_R16G16_FLOAT, 4, kDirect};
        case TextureFormat::k16_16_16_16_FLOAT: return {DXGI_FORMAT_R16G16B16A16_FLOAT, 8, kDirect};
        case TextureFormat::k32_FLOAT: return {DXGI_FORMAT_R32_FLOAT, 4, kDirect};
        case TextureFormat::k32_32_FLOAT: return {DXGI_FORMAT_R32G32_FLOAT, 8, kDirect};
        case TextureFormat::k32_32_32_32_FLOAT: return {DXGI_FORMAT_R32G32B32A32_FLOAT, 16, kDirect};
        case TextureFormat::k5_6_5: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, k565};
        case TextureFormat::k6_5_5: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, k655};
        case TextureFormat::k1_5_5_5: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, k1555};
        case TextureFormat::k4_4_4_4: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, k4444};
        case TextureFormat::k24_8: return {DXGI_FORMAT_R32_FLOAT, 4, k24_8};
        case TextureFormat::k24_8_FLOAT: return {DXGI_FORMAT_R32_FLOAT, 4, k24_8F};
        case TextureFormat::k10_11_11: case TextureFormat::k10_11_11_AS_16_16_16_16:
            return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, k10_11_11};
        case TextureFormat::k11_11_10: case TextureFormat::k11_11_10_AS_16_16_16_16:
            return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, k11_11_10};
        default: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4, kZero};
    }
}

struct Texture {
    ID3D11Resource* res = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    uint64_t content_hash = 0;
    uint64_t checked_frame = 0;
    size_t checked_resolves = 0;
    uint32_t addr = 0, size = 0;
    uint32_t mip_addr = 0, mip_size = 0;
    uint32_t width = 1, height = 1, depth = 1;
};
std::unordered_map<uint64_t, Texture*> g_textures;
struct Range {
    uint32_t start, end;
};
std::vector<Range> g_resolved_ranges;  // resolves in the current frame
ID3D11ShaderResourceView* g_dummy[4] = {};

uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

// ---- debug capture (SWSBR_CAPTURE=<frame number>): every resolve of that frame is written as a BMP ----
uint64_t g_capture_frame = [] {
    wchar_t buf[32];
    return GetEnvironmentVariableW(L"SWSBR_CAPTURE", buf, 32) ? uint64_t(_wtoi64(buf)) : 0ull;
}();
uint32_t g_capture_seq = 0;
void write_bmp(const std::filesystem::path& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgb) {
    std::ofstream f(path, std::ios::binary);
    const uint32_t row = (w * 3 + 3) & ~3u, size = 54 + row * h;
    uint8_t hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &size, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    const int32_t nh = -int32_t(h);
    memcpy(hdr + 22, &nh, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    f.write(reinterpret_cast<char*>(hdr), 54);
    std::vector<uint8_t> line(row);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            line[x * 3 + 0] = rgb[(y * w + x) * 3 + 2];
            line[x * 3 + 1] = rgb[(y * w + x) * 3 + 1];
            line[x * 3 + 2] = rgb[(y * w + x) * 3 + 0];
        }
        f.write(reinterpret_cast<char*>(line.data()), row);
    }
}

struct Layout {
    uint32_t blocks_w, blocks_h, bpb, pitch_blocks, row_bytes, slice_bytes;
    bool tiled;
};
Layout texture_layout(const TextureFetch& t) {
    const FormatInfo fi = format_info(t.format);
    Layout l{};
    l.bpb = fi.bytes_per_block;
    l.blocks_w = (t.width + fi.block_w - 1) / fi.block_w;
    l.blocks_h = (t.height + fi.block_h - 1) / fi.block_h;
    l.tiled = t.tiled;
    uint32_t pitch_texels = t.pitch ? t.pitch : t.width;
    l.pitch_blocks = std::max<uint32_t>((pitch_texels + fi.block_w - 1) / fi.block_w, l.blocks_w);
    if (l.tiled) {
        l.pitch_blocks = align_up(l.pitch_blocks, 32);
        l.row_bytes = l.pitch_blocks * l.bpb;
        l.slice_bytes = align_up(l.pitch_blocks * align_up(l.blocks_h, 32) * l.bpb, 4096);
    } else {
        l.row_bytes = align_up(l.pitch_blocks * l.bpb, 256);
        l.slice_bytes = align_up(l.row_bytes * l.blocks_h, 4096);
    }
    return l;
}

uint32_t log2_ceil(uint32_t v) { return v <= 1 ? 0 : 32 - uint32_t(std::countl_zero(v - 1)); }
uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// Strides of a stored mip level (level >= 1, or 0 for a packed tail stored in the mip region): mips take their
// pitch and height from the base size rounded up to a power of two, aligned to 32x32-block tiles.
Layout mip_layout(const TextureFetch& t, const FormatInfo& fi, uint32_t level) {
    Layout l{};
    l.bpb = fi.bytes_per_block;
    l.tiled = t.tiled;
    const uint32_t pitch_tex = std::max<uint32_t>((1u << log2_ceil(t.width)) >> level, 1);
    const uint32_t rows_tex = std::max<uint32_t>((1u << log2_ceil(t.height)) >> level, 1);
    l.pitch_blocks = align_up(ceil_div(pitch_tex, fi.block_w), 32);
    l.row_bytes = l.pitch_blocks * l.bpb;
    if (!t.tiled) l.row_bytes = align_up(l.row_bytes, 256);
    l.slice_bytes = align_up(l.row_bytes * align_up(ceil_div(rows_tex, fi.block_h), 32), 4096);
    return l;
}

// First mip level stored in the packed tail (32x32 tile holding every level whose shorter side is <= 16 texels).
uint32_t packed_mip_level(uint32_t w, uint32_t h) {
    const uint32_t s = log2_ceil(std::min(w, h));
    return s > 4 ? s - 4 : 0;
}

// Block offset of a level inside the packed tail (from Xenia's texture_util, 2D only).
bool packed_mip_offset(uint32_t w, uint32_t h, const FormatInfo& fi, uint32_t mip, uint32_t& xb, uint32_t& yb) {
    const uint32_t lw = log2_ceil(w), lh = log2_ceil(h), ls = std::min(lw, lh);
    xb = yb = 0;
    if (ls > 4 + mip) return false;
    const uint32_t base = ls > 4 ? ls - 4 : 0, pm = mip - base;
    if (pm < 3) {
        if (lw > lh) yb = 16 >> pm;
        else xb = 16 >> pm;
    } else if (lw > lh) {
        xb = (1u << (lw - base)) >> (pm - 2);
    } else {
        yb = (1u << (lh - base)) >> (pm - 2);
    }
    xb /= fi.block_w;
    yb /= fi.block_h;
    return true;
}

// Converts one level (one slice/face) from guest layout into tightly packed host rows. (ox, oy) is the level's
// block offset inside a packed mip tail; out_w/out_h are the host level's size in blocks (data beyond the guest
// extent l.blocks_w/h stays zero); limit is the number of readable bytes at `swapped`.
void untile(const uint8_t* swapped, const Layout& l, uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
            uint32_t limit, const HostFormat& hf, std::vector<uint8_t>& out) {
    const uint32_t hbpb = hf.conv == kDirect ? l.bpb : hf.host_bpb;
    out.assign(size_t(out_w) * out_h * hbpb, 0);
    const uint32_t bpb_log2 = log2_floor(l.bpb);
    const uint32_t ey = std::min(l.blocks_h, out_h), ex = std::min(l.blocks_w, out_w);
    for (uint32_t y = 0; y < ey; y++) {
        uint8_t* dst = out.data() + size_t(y) * out_w * hbpb;
        for (uint32_t x = 0; x < ex; x++) {
            const uint32_t gx = x + ox, gy = y + oy;
            const uint32_t off = l.tiled ? uint32_t(tiled_offset_2d(int32_t(gx), int32_t(gy), l.pitch_blocks, bpb_log2))
                                         : gy * l.row_bytes + gx * l.bpb;
            if (off + l.bpb > limit) continue;
            const uint8_t* s = swapped + off;
            uint8_t* d = dst + size_t(x) * hbpb;
            if (hf.conv == kDirect) {
                memcpy(d, s, l.bpb);
                continue;
            }
            uint32_t v = 0;
            memcpy(&v, s, std::min<uint32_t>(l.bpb, 4));
            auto put = [&](uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
                d[0] = uint8_t(r), d[1] = uint8_t(g), d[2] = uint8_t(b), d[3] = uint8_t(a);
            };
            auto ex = [&](uint32_t off_bits, uint32_t bits) {
                const uint32_t m = (1u << bits) - 1;
                return ((v >> off_bits) & m) * 255 / m;
            };
            switch (hf.conv) {
                case k565: put(ex(0, 5), ex(5, 6), ex(11, 5), 255); break;
                case k655: put(ex(0, 6), ex(6, 5), ex(11, 5), 255); break;
                case k1555: put(ex(0, 5), ex(5, 5), ex(10, 5), ex(15, 1)); break;
                case k4444: put(ex(0, 4), ex(4, 4), ex(8, 4), ex(12, 4)); break;
                case k10_11_11: put(ex(0, 11), ex(11, 11), ex(22, 10), 255); break;
                case k11_11_10: put(ex(0, 10), ex(10, 11), ex(21, 11), 255); break;
                case k24_8: {
                    const float f = float(v >> 8) / 16777215.0f;
                    memcpy(d, &f, 4);
                    break;
                }
                case k24_8F: {
                    const float f = f24_to_f32(v >> 8);
                    memcpy(d, &f, 4);
                    break;
                }
                default: put(0, 0, 0, 0); break;
            }
        }
    }
}
void untile(const uint8_t* swapped, const Layout& l, const HostFormat& hf, std::vector<uint8_t>& out) {
    untile(swapped, l, 0, 0, l.blocks_w, l.blocks_h, l.slice_bytes, hf, out);
}

ID3D11ShaderResourceView* make_dummy(uint32_t dim) {
    const uint32_t px[6] = {0, 0, 0, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA sd[6];
    for (auto& s : sd) s = {px, 4, 4};
    ID3D11ShaderResourceView* srv = nullptr;
    if (dim == 2) {
        D3D11_TEXTURE3D_DESC td = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ID3D11Texture3D* t = nullptr;
        if (SUCCEEDED(g_dev->CreateTexture3D(&td, sd, &t))) g_dev->CreateShaderResourceView(t, nullptr, &srv), t->Release();
    } else {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = td.Height = 1;
        td.MipLevels = 1;
        td.ArraySize = dim == 3 ? 6 : 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = dim == 3 ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
        ID3D11Texture2D* t = nullptr;
        if (SUCCEEDED(g_dev->CreateTexture2D(&td, sd, &t))) g_dev->CreateShaderResourceView(t, nullptr, &srv), t->Release();
    }
    return srv;
}

struct ResolveTarget;
ID3D11ShaderResourceView* resolved_texture(const TextureFetch& t, uint32_t pitch_blocks, Texture& cache);

bool overlaps_resolve(const Texture& t) {
    for (size_t i = t.checked_resolves; i < g_resolved_ranges.size(); i++) {
        const Range& r = g_resolved_ranges[i];
        if (r.start < t.addr + t.size && t.addr < r.end) return true;
        if (t.mip_size && r.start < t.mip_addr + t.mip_size && t.mip_addr < r.end) return true;
    }
    return false;
}

// decl_dim: shader declaration (0/1 2D, 2 3D, 3 cube)
ID3D11ShaderResourceView* get_texture(const TextureFetch& t, uint32_t decl_dim, bool is_signed, uint32_t* out_w,
                                      uint32_t* out_h, uint32_t* out_d) {
    if (t.type != 2 || !t.base_address) return g_dummy[decl_dim];
    const bool cube = decl_dim == 3;
    if (decl_dim == 2) return g_dummy[2];  // 3D / stacked textures are not supported yet
    const Layout l = texture_layout(t);
    const FormatInfo fi = format_info(t.format);
    const uint32_t faces = cube ? 6 : 1;
    const uint32_t size = l.slice_bytes * faces;
    if (size > 64u << 20) return g_dummy[decl_dim];
    // Mip chain: level 0 at base_address, levels 1..max at mip_address; levels from packed_level on share one
    // stored tail level.
    uint32_t max_level = 0;
    if (t.mip_address && g_mips_enabled)
        max_level = std::min(t.mip_max_level, log2_floor(std::max(t.width, t.height)));
    const uint32_t packed_level = t.packed_mips ? packed_mip_level(t.width, t.height) : 32;
    // byte offset of stored level s in the mip region (s is 0 only for a tail that starts at level 0)
    auto mip_offset = [&](uint32_t s) {
        uint32_t o = 0;
        for (uint32_t k = 1; k < s; k++) o += mip_layout(t, fi, k).slice_bytes * faces;
        return o;
    };
    uint32_t mip_size = 0;
    if (max_level) {
        const uint32_t last_stored = std::min(max_level, packed_level);
        mip_size = mip_offset(last_stored) + mip_layout(t, fi, last_stored).slice_bytes * faces;
        if (mip_size > 64u << 20) max_level = 0, mip_size = 0;
    }
    const uint32_t kparts[] = {t.base_address, uint32_t(t.format) | (uint32_t(t.endian) << 8) | (t.tiled << 10) |
                                                   (decl_dim << 11) | (uint32_t(is_signed) << 13),
                               t.width, t.height, l.pitch_blocks, t.mip_address | max_level | (t.packed_mips << 4)};
    const uint64_t key = hash64(kparts, sizeof(kparts));
    Texture*& tex = g_textures[key];
    if (!tex) {
        tex = new Texture;
        if (g_verbose) LOGI("Texture %08X %ux%u fmt %u tiled %u endian %u pitch %u dim %u swz %03X sign %u%u%u%u clamp %u%u filt %u%u%u",
             t.base_address, t.width, t.height, uint32_t(t.format), t.tiled, uint32_t(t.endian), t.pitch, decl_dim,
             t.swizzle, t.sign[0], t.sign[1], t.sign[2], t.sign[3], uint32_t(t.clamp[0]), uint32_t(t.clamp[1]),
             uint32_t(t.mag_filter), uint32_t(t.min_filter), uint32_t(t.mip_filter));
    }
    *out_w = t.width;
    *out_h = t.height;
    *out_d = 1;
    tex->addr = t.base_address;
    tex->size = size;
    tex->mip_addr = t.mip_address;
    tex->mip_size = mip_size;
    if (!cube && t.tiled) {
        if (ID3D11ShaderResourceView* r = resolved_texture(t, l.pitch_blocks, *tex)) return r;
    }
    const bool need_check = tex->checked_frame != g_frame || overlaps_resolve(*tex) || !tex->srv;
    if (!need_check) return tex->srv;
    ProfScope prof(1);
    tex->checked_frame = g_frame;
    tex->checked_resolves = g_resolved_ranges.size();
    const uint8_t* src = gmem(t.base_address);
    const uint8_t* msrc = mip_size ? gmem(t.mip_address) : nullptr;
    uint64_t h = hash64(src, size);
    if (msrc) h ^= hash64(msrc, mip_size) * 0x9E3779B97F4A7C15ull;
    if (tex->srv && h == tex->content_hash) return tex->srv;
    tex->content_hash = h;
    // swap
    const uint32_t e = uint32_t(t.endian);
    auto swap_region = [e](const uint8_t* from, uint32_t bytes) {
        std::vector<uint8_t> v(bytes);
        const uint32_t* s32 = reinterpret_cast<const uint32_t*>(from);
        uint32_t* d32 = reinterpret_cast<uint32_t*>(v.data());
        for (uint32_t i = 0; i < bytes / 4; i++) d32[i] = gpu_swap32(s32[i], e);
        return v;
    };
    const std::vector<uint8_t> swapped = swap_region(src, size);
    const std::vector<uint8_t> mswapped = msrc ? swap_region(msrc, mip_size) : std::vector<uint8_t>();
    const HostFormat hf = host_format(t.format, is_signed);
    const bool bc = fi.block_w == 4;
    const uint32_t hbpb = hf.conv == kDirect ? l.bpb : hf.host_bpb;
    const uint32_t host_w = bc ? l.blocks_w * 4 : t.width, host_h = bc ? l.blocks_h * 4 : t.height;
    const uint32_t nlev = max_level + 1;
    // untile every level of every face; subresource index = face * nlev + level
    std::vector<std::vector<uint8_t>> data(size_t(faces) * nlev);
    std::vector<D3D11_SUBRESOURCE_DATA> sd(data.size());
    for (uint32_t lev = 0; lev < nlev; lev++) {
        const uint32_t ow = ceil_div(std::max(host_w >> lev, 1u), fi.block_w);
        const uint32_t oh = ceil_div(std::max(host_h >> lev, 1u), fi.block_h);
        const bool in_tail = lev >= packed_level;
        uint32_t ox = 0, oy = 0;
        if (in_tail) packed_mip_offset(t.width, t.height, fi, lev, ox, oy);
        Layout ll;
        const uint8_t* region;
        uint32_t region_bytes, off;
        if (lev == 0) {
            ll = l, region = swapped.data(), region_bytes = size, off = 0;
        } else {
            const uint32_t stored = std::min(lev, packed_level);
            ll = mip_layout(t, fi, stored);
            region = mswapped.data(), region_bytes = mip_size, off = mip_offset(stored);
        }
        ll.blocks_w = ceil_div(std::max(t.width >> lev, 1u), fi.block_w);
        ll.blocks_h = ceil_div(std::max(t.height >> lev, 1u), fi.block_h);
        for (uint32_t f = 0; f < faces; f++) {
            const uint32_t fo = off + f * ll.slice_bytes;
            const uint32_t limit = fo < region_bytes ? region_bytes - fo : 0;
            std::vector<uint8_t>& out = data[size_t(f) * nlev + lev];
            untile(region + (limit ? fo : 0), ll, ox, oy, ow, oh, limit, hf, out);
            sd[size_t(f) * nlev + lev] = {out.data(), ow * hbpb, 0};
        }
    }
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = host_w;
    td.Height = host_h;
    td.MipLevels = nlev;
    td.ArraySize = faces;
    td.Format = hf.fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
    ID3D11Texture2D* t2 = nullptr;
    release(tex->srv);
    release(tex->res);
    if (FAILED(g_dev->CreateTexture2D(&td, sd.data(), &t2))) {
        LOGW("Texture %08X %ux%u format %u levels %u could not be created", t.base_address, t.width, t.height,
             uint32_t(t.format), nlev);
        return g_dummy[decl_dim];
    }
    tex->res = t2;
    g_dev->CreateShaderResourceView(t2, nullptr, &tex->srv);
    g_stats.textures++;
    if (nlev > 1) g_stats.mipped_textures++;
    return tex->srv ? tex->srv : g_dummy[decl_dim];
}

// ---- samplers ------------------------------------------------------------------------------------------
std::unordered_map<uint32_t, ID3D11SamplerState*> g_samplers;
ID3D11SamplerState* get_sampler(const TextureFetch& t) {
    const uint32_t aniso = std::clamp(cfg::get().anisotropy, 1, 16);
    uint32_t key = uint32_t(t.clamp[0]) | (uint32_t(t.clamp[1]) << 3) | (uint32_t(t.clamp[2]) << 6) |
                         (uint32_t(t.mag_filter) << 9) | (uint32_t(t.min_filter) << 11) | (uint32_t(t.mip_filter) << 13) |
                         (t.border_color << 15) | (aniso << 17);
    // levels the fetch allows: a base-map mip filter or a missing mip chain samples level 0 only; without a base
    // level the chain starts at 1
    const bool base_only = t.mip_filter == TextureFilter::BaseMap || !t.mip_address || !g_mips_enabled;
    const uint32_t min_lod = base_only ? 0 : std::min<uint32_t>(std::max<uint32_t>(t.mip_min_level, t.base_address ? 0 : 1), 15);
    key |= (min_lod << 22) | (uint32_t(base_only) << 26);
    auto it = g_samplers.find(key);
    if (it != g_samplers.end()) return it->second;
    auto addr = [](ClampMode m) {
        switch (m) {
            case ClampMode::Repeat: return D3D11_TEXTURE_ADDRESS_WRAP;
            case ClampMode::MirroredRepeat: return D3D11_TEXTURE_ADDRESS_MIRROR;
            case ClampMode::ClampToEdge: case ClampMode::ClampToHalfway: return D3D11_TEXTURE_ADDRESS_CLAMP;
            case ClampMode::MirrorClampToEdge: case ClampMode::MirrorClampToHalfway: return D3D11_TEXTURE_ADDRESS_MIRROR_ONCE;
            default: return D3D11_TEXTURE_ADDRESS_BORDER;
        }
    };
    D3D11_SAMPLER_DESC sd = {};
    const bool mag_lin = t.mag_filter == TextureFilter::Linear, min_lin = t.min_filter == TextureFilter::Linear;
    const bool mip_lin = t.mip_filter == TextureFilter::Linear;
    if (aniso > 1 && min_lin && mag_lin) {
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
    } else {
        int f = (min_lin ? 0x10 : 0) | (mag_lin ? 0x4 : 0) | (mip_lin ? 0x1 : 0);
        sd.Filter = D3D11_FILTER(f);
    }
    sd.AddressU = addr(t.clamp[0]);
    sd.AddressV = addr(t.clamp[1]);
    sd.AddressW = addr(t.clamp[2]);
    sd.MaxAnisotropy = aniso;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    const float bc = t.border_color == 1 ? 1.0f : 0.0f;
    sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = bc;
    sd.BorderColor[3] = t.border_color == 1 ? 1.0f : 0.0f;
    sd.MinLOD = float(min_lod);
    sd.MaxLOD = base_only ? 0.0f : D3D11_FLOAT32_MAX;
    ID3D11SamplerState* s = nullptr;
    g_dev->CreateSamplerState(&sd, &s);
    g_samplers[key] = s;
    return s;
}

// ---- dynamic buffers -------------------------------------------------------------------------------------
uint64_t g_ring_bytes = 0;
double g_ring_ms = 0;
struct Ring {
    ID3D11Buffer* buf = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    uint32_t size = 0, pos = 0;
    bool no_overwrite = true;
    // Returns the offset of the written data, or ~0u.
    uint32_t write(const void* data, uint32_t n, uint32_t align = 16) {
        n = std::max<uint32_t>(n, 4);
        if (n > size) return ~0u;
        uint32_t off = align_up(pos, align);
        D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
        if (!no_overwrite || off + n > size) {
            mode = D3D11_MAP_WRITE_DISCARD;
            off = 0;
        }
        D3D11_MAPPED_SUBRESOURCE m;
        LARGE_INTEGER t0, t1, fq;
        QueryPerformanceCounter(&t0);
        if (FAILED(g_ctx->Map(buf, 0, mode, 0, &m))) return ~0u;
        memcpy(static_cast<uint8_t*>(m.pData) + off, data, n);
        g_ctx->Unmap(buf, 0);
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&fq);
        g_ring_ms += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(fq.QuadPart);
        g_ring_bytes += n;
        pos = off + n;
        return off;
    }
};
Ring g_vring, g_iring;
ID3D11Buffer* g_cb_float[2] = {};
ID3D11Buffer* g_cb_sys[2] = {};
ID3D11GeometryShader* g_rect_gs = nullptr;

const char* kRectGs = R"(
struct V { float4 pos : SV_Position; float4 t[16] : TEXCOORD0; };
[maxvertexcount(4)]
void main(triangle V v[3], inout TriangleStream<V> s) {
  float2 p0 = v[0].pos.xy / v[0].pos.w, p1 = v[1].pos.xy / v[1].pos.w, p2 = v[2].pos.xy / v[2].pos.w;
  float d01 = dot(p1 - p0, p1 - p0), d02 = dot(p2 - p0, p2 - p0), d12 = dot(p2 - p1, p2 - p1);
  uint c, a, b;
  if (d12 >= d01 && d12 >= d02) { c = 0; a = 1; b = 2; }
  else if (d02 >= d01) { c = 1; a = 0; b = 2; }
  else { c = 2; a = 0; b = 1; }
  V d;
  d.pos = v[a].pos + v[b].pos - v[c].pos;
  [unroll] for (int i = 0; i < 16; i++) d.t[i] = v[a].t[i] + v[b].t[i] - v[c].t[i];
  s.Append(v[c]); s.Append(v[a]); s.Append(v[b]); s.Append(d);
}
)";

template <class T>
void upload_cb(ID3D11Buffer* b, const T* data, size_t n) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, data, n);
        g_ctx->Unmap(b, 0);
    }
}

// ---- pipeline state caches -----------------------------------------------------------------------------
std::unordered_map<uint64_t, ID3D11BlendState*> g_blend_states;
std::unordered_map<uint64_t, ID3D11DepthStencilState*> g_ds_states;
std::unordered_map<uint64_t, ID3D11RasterizerState*> g_rs_states;

D3D11_BLEND blend_factor(uint32_t f) {
    switch (f) {
        case 0: return D3D11_BLEND_ZERO;
        case 1: return D3D11_BLEND_ONE;
        case 4: return D3D11_BLEND_SRC_COLOR;
        case 5: return D3D11_BLEND_INV_SRC_COLOR;
        case 6: return D3D11_BLEND_SRC_ALPHA;
        case 7: return D3D11_BLEND_INV_SRC_ALPHA;
        case 8: return D3D11_BLEND_DEST_COLOR;
        case 9: return D3D11_BLEND_INV_DEST_COLOR;
        case 10: return D3D11_BLEND_DEST_ALPHA;
        case 11: return D3D11_BLEND_INV_DEST_ALPHA;
        case 12: case 14: return D3D11_BLEND_BLEND_FACTOR;
        case 13: case 15: return D3D11_BLEND_INV_BLEND_FACTOR;
        case 16: return D3D11_BLEND_SRC_ALPHA_SAT;
        default: return D3D11_BLEND_ONE;
    }
}
D3D11_BLEND alpha_factor(uint32_t f) {
    D3D11_BLEND b = blend_factor(f);
    switch (b) {
        case D3D11_BLEND_SRC_COLOR: return D3D11_BLEND_SRC_ALPHA;
        case D3D11_BLEND_INV_SRC_COLOR: return D3D11_BLEND_INV_SRC_ALPHA;
        case D3D11_BLEND_DEST_COLOR: return D3D11_BLEND_DEST_ALPHA;
        case D3D11_BLEND_INV_DEST_COLOR: return D3D11_BLEND_INV_DEST_ALPHA;
        default: return b;
    }
}
D3D11_BLEND_OP blend_op(uint32_t o) {
    switch (o) {
        case 1: return D3D11_BLEND_OP_SUBTRACT;
        case 2: return D3D11_BLEND_OP_MIN;
        case 3: return D3D11_BLEND_OP_MAX;
        case 4: return D3D11_BLEND_OP_REV_SUBTRACT;
        default: return D3D11_BLEND_OP_ADD;
    }
}

// Debug: SWSBR_DEBUG_PS=<hex hash>:<n> replaces that pixel shader with one that writes interpolant n as an opaque
// colour, to check what the vertex shader passes on.
ID3D11PixelShader* debug_ps_override(Shader* psh) {
    static uint64_t hash = 0;
    static ID3D11PixelShader* ps = nullptr;
    static bool init = false;
    if (!init) {
        init = true;
        char buf[64];
        if (GetEnvironmentVariableA("SWSBR_DEBUG_PS", buf, sizeof(buf))) {
            unsigned n = 0;
            hash = strtoull(buf, nullptr, 16);
            if (const char* c = strchr(buf, ':')) n = std::min(atoi(c + 1), 15);
            char src[512];
            snprintf(src, sizeof(src),
                     "struct XePSIn { float4 pos : SV_Position; float4 t[16] : TEXCOORD0; bool face : SV_IsFrontFace; };\n"
                     "float4 main(XePSIn i) : SV_Target0 { return float4(i.t[%u].rgb, 1.0); }\n", n);
            ID3DBlob *blob = nullptr, *err = nullptr;
            if (SUCCEEDED(D3DCompile(src, strlen(src), "debug_ps", nullptr, nullptr, "main", "ps_5_0", 0, 0, &blob, &err))) {
                g_dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps);
                blob->Release();
                LOGI("Debug: pixel shader %016llX shows interpolant %u", hash, n);
            }
            if (err) err->Release();
        }
    }
    return (ps && psh->hash == hash) ? ps : psh->ps;
}

ID3D11BlendState* get_blend(const uint32_t* regs, uint32_t rt_mask) {
    static const uint32_t ctl_regs[4] = {RB_BLENDCONTROL0, RB_BLENDCONTROL1, 0x220A, 0x220B};
    const uint32_t write_mask = regs[RB_COLOR_MASK];
    uint64_t key = uint64_t(write_mask & 0xFFFF) | (uint64_t(rt_mask) << 16);
    for (int i = 0; i < 4; i++) key = key * 0x100000001B3ull ^ regs[ctl_regs[i]];
    auto it = g_blend_states.find(key);
    if (it != g_blend_states.end()) return it->second;
    D3D11_BLEND_DESC bd = {};
    bd.IndependentBlendEnable = TRUE;
    for (int i = 0; i < 4; i++) {
        const uint32_t c = regs[ctl_regs[i]];
        auto& r = bd.RenderTarget[i];
        const uint32_t cs = c & 0x1F, cop = (c >> 5) & 7, cd = (c >> 8) & 0x1F;
        const uint32_t as = (c >> 16) & 0x1F, aop = (c >> 21) & 7, ad = (c >> 24) & 0x1F;
        r.BlendEnable = !(cs == 1 && cd == 0 && cop == 0 && as == 1 && ad == 0 && aop == 0);
        r.SrcBlend = blend_factor(cs);
        r.DestBlend = blend_factor(cd);
        r.BlendOp = blend_op(cop);
        r.SrcBlendAlpha = alpha_factor(as);
        r.DestBlendAlpha = alpha_factor(ad);
        r.BlendOpAlpha = blend_op(aop);
        r.RenderTargetWriteMask = (rt_mask & (1u << i)) ? UINT8((write_mask >> (i * 4)) & 0xF) : 0;
    }
    ID3D11BlendState* s = nullptr;
    g_dev->CreateBlendState(&bd, &s);
    g_blend_states[key] = s;
    return s;
}

ID3D11DepthStencilState* get_depth_state(const uint32_t* regs, bool has_depth) {
    const uint32_t dc = has_depth ? regs[RB_DEPTHCONTROL] : 0;
    const uint32_t ref = regs[RB_STENCILREFMASK];
    const uint64_t key = uint64_t(dc) | (uint64_t(ref & 0xFFFF00) << 32);
    auto it = g_ds_states.find(key);
    if (it != g_ds_states.end()) return it->second;
    D3D11_DEPTH_STENCIL_DESC d = {};
    d.DepthEnable = (dc >> 1) & 1;
    d.DepthWriteMask = ((dc >> 2) & 1) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = D3D11_COMPARISON_FUNC(((dc >> 4) & 7) + 1);
    d.StencilEnable = dc & 1;
    d.StencilReadMask = UINT8((ref >> 8) & 0xFF);
    d.StencilWriteMask = UINT8((ref >> 16) & 0xFF);
    d.FrontFace.StencilFunc = D3D11_COMPARISON_FUNC(((dc >> 8) & 7) + 1);
    d.FrontFace.StencilFailOp = D3D11_STENCIL_OP(((dc >> 11) & 7) + 1);
    d.FrontFace.StencilPassOp = D3D11_STENCIL_OP(((dc >> 14) & 7) + 1);
    d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP(((dc >> 17) & 7) + 1);
    if ((dc >> 7) & 1) {
        d.BackFace.StencilFunc = D3D11_COMPARISON_FUNC(((dc >> 20) & 7) + 1);
        d.BackFace.StencilFailOp = D3D11_STENCIL_OP(((dc >> 23) & 7) + 1);
        d.BackFace.StencilPassOp = D3D11_STENCIL_OP(((dc >> 26) & 7) + 1);
        d.BackFace.StencilDepthFailOp = D3D11_STENCIL_OP(((dc >> 29) & 7) + 1);
    } else {
        d.BackFace = d.FrontFace;
    }
    ID3D11DepthStencilState* s = nullptr;
    g_dev->CreateDepthStencilState(&d, &s);
    g_ds_states[key] = s;
    return s;
}

ID3D11RasterizerState* get_raster(const uint32_t* regs, bool rect) {
    const uint32_t m = regs[PA_SU_SC_MODE_CNTL];
    const uint32_t clip = regs[PA_CL_CLIP_CNTL];
    const bool clip_disable = (clip >> 16) & 1;
    const uint64_t key = uint64_t(rect ? 0 : (m & 7)) | (uint64_t(clip_disable) << 3);
    auto it = g_rs_states.find(key);
    if (it != g_rs_states.end()) return it->second;
    D3D11_RASTERIZER_DESC d = {};
    d.FillMode = D3D11_FILL_SOLID;
    const bool cf = !rect && (m & 1), cb = !rect && ((m >> 1) & 1);
    d.CullMode = cf && cb ? D3D11_CULL_NONE : cf ? D3D11_CULL_FRONT : cb ? D3D11_CULL_BACK : D3D11_CULL_NONE;
    d.FrontCounterClockwise = ((m >> 2) & 1) == 0;
    d.DepthClipEnable = !clip_disable;
    d.ScissorEnable = TRUE;
    ID3D11RasterizerState* s = nullptr;
    g_dev->CreateRasterizerState(&d, &s);
    g_rs_states[key] = s;
    return s;
}

inline int32_t sext(uint32_t v, int bits) { return int32_t(v << (32 - bits)) >> (32 - bits); }

// EDRAM is emulated in sample space: a surface with N-sample MSAA is a host target with one texel per sample, so
// views of the same EDRAM with different MSAA modes (D3D clears 1x surfaces as 4x ones) share the host target.
// 2x MSAA doubles the height, 4x doubles both dimensions.
struct Surface {
    uint32_t pitch_px, msaa, sxl, syl, pitch;  // pitch in samples
};
Surface surface_info(const uint32_t* regs) {
    const uint32_t si = regs[RB_SURFACE_INFO];
    Surface s;
    s.pitch_px = si & 0x3FFF;
    s.msaa = (si >> 16) & 3;
    s.sxl = s.msaa >= 2 ? 1 : 0;
    s.syl = s.msaa >= 1 ? 1 : 0;
    s.pitch = s.pitch_px << s.sxl;
    return s;
}

struct Scissor {
    int32_t x0, y0, x1, y1;
};
Scissor scissor(const uint32_t* regs) {
    const uint32_t tl = regs[PA_SC_WINDOW_SCISSOR_TL], br = regs[PA_SC_WINDOW_SCISSOR_BR];
    Scissor s{int32_t(tl & 0x3FFF), int32_t((tl >> 16) & 0x3FFF), int32_t(br & 0x3FFF), int32_t((br >> 16) & 0x3FFF)};
    if (!(tl >> 31)) {
        const uint32_t wo = regs[PA_SC_WINDOW_OFFSET];
        const int32_t ox = sext(wo & 0x7FFF, 15), oy = sext((wo >> 16) & 0x7FFF, 15);
        s.x0 += ox, s.x1 += ox, s.y0 += oy, s.y1 += oy;
    }
    const uint32_t stl = regs[PA_SC_SCREEN_SCISSOR_TL], sbr = regs[PA_SC_SCREEN_SCISSOR_BR];
    s.x0 = std::max(s.x0, sext(stl & 0x7FFF, 15));
    s.y0 = std::max(s.y0, sext((stl >> 16) & 0x7FFF, 15));
    s.x1 = std::min(s.x1, sext(sbr & 0x7FFF, 15));
    s.y1 = std::min(s.y1, sext((sbr >> 16) & 0x7FFF, 15));
    s.x0 = std::max(s.x0, 0), s.y0 = std::max(s.y0, 0);
    return s;
}

// ---- GPU resolves ----------------------------------------------------------------------------------------
// A resolve normally lands in a host texture (a "resolve target") that stands for the guest memory it covers.
// Texture fetches and the front buffer use it directly, so resolved data never round-trips through the CPU.
// Predicated tiling resolves each tile to a base pointer that D3D offsets by whole 32x32 macro tiles; such a
// resolve is placed inside the target that already covers that memory.
struct ResolveTarget {
    uint32_t base = 0, end = 0;
    uint32_t pitch = 0;               // pixels, aligned to 32 (guest layout)
    uint32_t width = 0, height = 0;   // guest size
    uint32_t hw = 0, hh = 0;          // host texture size (render scale)
    uint32_t fmt_class = 0, bpp = 4;
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    uint64_t generation = 0;
};
std::vector<ResolveTarget*> g_resolve_targets;
uint64_t g_resolve_generation = 0;
bool g_cpu_resolve = GetEnvironmentVariableW(L"SWSBR_CPU_RESOLVE", nullptr, 0) != 0;
ID3D11VertexShader* g_blit_vs = nullptr;
ID3D11PixelShader* g_blit_ps = nullptr;
ID3D11Buffer* g_blit_cb = nullptr;
ID3D11RasterizerState* g_blit_rs = nullptr;
ID3D11DepthStencilState* g_blit_ds = nullptr;
ID3D11BlendState* g_blit_bs = nullptr;

struct BlitConstants {
    int32_t src_origin[2], dst_origin[2];
    int32_t sxl, syl, mode, swap;
    float scale;
    int32_t swizzle, pad[2];
};

const char* kBlitShader = R"(
Texture2D<float4> src_color : register(t0);
Texture2D<float> src_depth : register(t1);
cbuffer C : register(b0) {
  int2 src_origin; int2 dst_origin;
  int sxl; int syl; int mode; int swap_rb;
  float scale; int swizzle; int2 pad;
};
float4 vs(uint id : SV_VertexID) : SV_Position {
  float2 p = float2((id << 1) & 2, id & 2);
  return float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
uint f24(float f) {
  if (!(f > 0.0)) return 0;
  if (f >= 2.0) return 0xFFFFFF;
  uint u = asuint(f);
  int e = int(u >> 23) - 112;
  uint m = u & 0x7FFFFF;
  if (e <= 0) { m |= 0x800000; int sh = 4 - e; return sh > 24 ? 0 : ((m >> sh) & 0xFFFFF); }
  return min((uint(e) << 20) | ((m + 4) >> 3), 0xFFFFFFu);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
  int2 p = int2(pos.xy) - dst_origin;
  int2 s = src_origin + int2(p.x << sxl, p.y << syl);
  if (mode == 0) {
    float4 c = 0.0;
    int nx = 1 << sxl, ny = 1 << syl;
    for (int j = 0; j < ny; j++)
      for (int i = 0; i < nx; i++) c += src_color.Load(int3(s + int2(i, j), 0));
    c /= float(nx * ny);
    if (swap_rb) c = c.bgra;
    c *= scale;
    if (swizzle >= 0) {
      float k[6] = {c.x, c.y, c.z, c.w, 0.0, 1.0};
      c = float4(k[min(swizzle & 7, 5)], k[min((swizzle >> 3) & 7, 5)], k[min((swizzle >> 6) & 7, 5)], k[min((swizzle >> 9) & 7, 5)]);
    }
    return c;
  }
  float d = src_depth.Load(int3(s, 0));
  if (mode == 1) return float4(d, 0.0, 0.0, 0.0);
  uint v = mode == 2 ? uint(saturate(d) * 16777215.0 + 0.5) : f24(d);
  return float4(0.0, float(v & 0xFF), float((v >> 8) & 0xFF), float(v >> 16)) / 255.0;
}
)";

// Resolve destination formats that have a GPU path. Returns DXGI_FORMAT_UNKNOWN otherwise.
DXGI_FORMAT resolve_host_format(TextureFormat f, uint32_t* bpp) {
    *bpp = 4;
    switch (f) {
        case TextureFormat::k8_8_8_8: case TextureFormat::k8_8_8_8_A: case TextureFormat::k8_8_8_8_AS_16_16_16_16:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::k2_10_10_10: case TextureFormat::k2_10_10_10_AS_16_16_16_16:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case TextureFormat::k16_16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
        case TextureFormat::k16_16: return DXGI_FORMAT_R16G16_UNORM;
        case TextureFormat::k32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case TextureFormat::k24_8: case TextureFormat::k24_8_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case TextureFormat::k16_16_16_16_FLOAT: *bpp = 8; return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case TextureFormat::k16_16_16_16: *bpp = 8; return DXGI_FORMAT_R16G16B16A16_UNORM;
        case TextureFormat::k32_32_FLOAT: *bpp = 8; return DXGI_FORMAT_R32G32_FLOAT;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

// Texture formats that read a resolve target written with the given destination format.
uint32_t format_class(TextureFormat f) {
    switch (f) {
        case TextureFormat::k8_8_8_8_A: case TextureFormat::k8_8_8_8_AS_16_16_16_16:
        case TextureFormat::k8_8_8_8_GAMMA_EDRAM:
            return uint32_t(TextureFormat::k8_8_8_8);
        case TextureFormat::k2_10_10_10_AS_16_16_16_16: return uint32_t(TextureFormat::k2_10_10_10);
        default: return uint32_t(f);
    }
}

// Most recently written target with this layout that covers `addr` (at a whole macro-tile offset).
ResolveTarget* find_resolve_target(uint32_t addr, uint32_t pitch, uint32_t fclass, int32_t* dx, int32_t* dy,
                                   bool allow_beyond = false) {
    ResolveTarget* best = nullptr;
    for (ResolveTarget* t : g_resolve_targets) {
        const uint32_t limit = allow_beyond ? t->base + pitch * 4096 * t->bpp : t->end;
        if (t->pitch != pitch || t->fmt_class != fclass || addr < t->base || addr >= limit) continue;
        const uint32_t tile_bytes = 32 * 32 * t->bpp;
        const uint32_t delta = addr - t->base;
        if (delta % tile_bytes) continue;
        if (best && best->generation >= t->generation) continue;
        const uint32_t idx = delta / tile_bytes, tiles_per_row = std::max<uint32_t>(pitch / 32, 1);
        *dx = int32_t((idx % tiles_per_row) * 32);
        *dy = int32_t((idx / tiles_per_row) * 32);
        best = t;
    }
    return best;
}

void destroy_resolve_target(ResolveTarget* t) {
    release(t->srv);
    release(t->rtv);
    release(t->tex);
    delete t;
}

// Enlarges a resolve target to at least `height` rows, keeping its contents (tiled resolves fill a texture
// one tile at a time, and the first tile's copy does not say how tall the whole texture is).
void grow_resolve_target(ResolveTarget* t, uint32_t height) {
    if (height <= t->height || height > 8192) return;
    D3D11_TEXTURE2D_DESC td;
    t->tex->GetDesc(&td);
    td.Height = hs(height);
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &tex))) return;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    g_dev->CreateRenderTargetView(tex, nullptr, &rtv);
    g_dev->CreateShaderResourceView(tex, nullptr, &srv);
    const float z[4] = {};
    g_ctx->ClearRenderTargetView(rtv, z);
    const D3D11_BOX box = {0, 0, 0, t->hw, t->hh, 1};
    g_ctx->CopySubresourceRegion(tex, 0, 0, 0, 0, t->tex, 0, &box);
    release(t->srv);
    release(t->rtv);
    release(t->tex);
    t->tex = tex;
    t->rtv = rtv;
    t->srv = srv;
    t->height = height;
    t->hh = td.Height;
    t->end = std::max(t->end, t->base + t->pitch * align_up(height, 32) * t->bpp);
}

ResolveTarget* create_resolve_target(uint32_t base, uint32_t pitch, uint32_t width, uint32_t height, uint32_t fclass,
                                     DXGI_FORMAT fmt, uint32_t bpp) {
    const uint32_t end = base + pitch * align_up(std::max<uint32_t>(height, 1), 32) * bpp;
    // Games reuse memory with different layouts within a frame (e.g. a quarter-size buffer and a full-size one
    // at the same address), so overlapping targets coexist and lookups match on layout. The oldest targets are
    // evicted once there are many.
    if (g_resolve_targets.size() >= 64) {
        auto oldest = std::min_element(g_resolve_targets.begin(), g_resolve_targets.end(),
                                       [](const ResolveTarget* a, const ResolveTarget* b) { return a->generation < b->generation; });
        destroy_resolve_target(*oldest);
        g_resolve_targets.erase(oldest);
    }
    g_rtarget_creates++;
    auto* t = new ResolveTarget;
    t->base = base;
    t->end = end;
    t->pitch = pitch;
    t->width = width;
    t->height = height;
    t->hw = hs(width);
    t->hh = hs(height);
    t->fmt_class = fclass;
    t->bpp = bpp;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = t->hw;
    td.Height = t->hh;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &t->tex))) {
        delete t;
        return nullptr;
    }
    g_dev->CreateRenderTargetView(t->tex, nullptr, &t->rtv);
    g_dev->CreateShaderResourceView(t->tex, nullptr, &t->srv);
    const float z[4] = {};
    g_ctx->ClearRenderTargetView(t->rtv, z);
    g_resolve_targets.push_back(t);
    return t;
}

// A texture whose memory was produced by a GPU resolve samples the resolve target (or an exact-size copy of it).
ID3D11ShaderResourceView* resolved_texture(const TextureFetch& t, uint32_t pitch_blocks, Texture& cache) {
    int32_t dx, dy;
    ResolveTarget* rt = find_resolve_target(t.base_address, pitch_blocks, format_class(t.format), &dx, &dy);
    if (g_verbose && log_once(0x6600000000000000ull ^ (uint64_t(t.base_address) << 16) ^ (uint64_t(t.width) << 4) ^ t.height ^
                              (rt ? uint64_t(rt->height) << 40 : 1)))
        LOGI("Texture %08X %ux%u fmt %u: resolve target %s %ux%u at +%d,+%d", t.base_address, t.width, t.height,
             uint32_t(t.format), rt ? "found" : "none", rt ? rt->width : 0, rt ? rt->height : 0, rt ? dx : 0, rt ? dy : 0);
    if (!rt || dx || dy) return nullptr;
    if (t.width == rt->width && t.height == rt->height) return rt->srv;
    if (t.width > rt->width) return nullptr;
    if (t.height > rt->height) grow_resolve_target(rt, t.height);
    if (t.width == rt->width && t.height == rt->height) return rt->srv;
    // sub-rectangle: keep a copy of the exact size, refreshed when the target changes
    if (!cache.res || cache.width != t.width || cache.height != t.height || cache.content_hash != rt->generation) {
        D3D11_TEXTURE2D_DESC td;
        rt->tex->GetDesc(&td);
        if (!cache.res || cache.width != t.width || cache.height != t.height) {
            release(cache.srv);
            release(cache.res);
            td.Width = hs(t.width);
            td.Height = hs(t.height);
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ID3D11Texture2D* tex = nullptr;
            if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &tex))) return nullptr;
            cache.res = tex;
            g_dev->CreateShaderResourceView(tex, nullptr, &cache.srv);
            cache.width = t.width;
            cache.height = t.height;
        }
        const D3D11_BOX box = {0, 0, 0, hs(t.width), hs(t.height), 1};
        g_ctx->CopySubresourceRegion(cache.res, 0, 0, 0, 0, rt->tex, 0, &box);
        cache.content_hash = rt->generation;
        cache.checked_frame = 0;  // the memory path must re-validate if the target goes away
    }
    return cache.srv;
}

// Runs the blit/resolve pixel shader into `rtv` over the destination rectangle.
void run_blit(ID3D11RenderTargetView* rtv, uint32_t target_w, uint32_t target_h, ID3D11ShaderResourceView* color,
              ID3D11ShaderResourceView* depth, const BlitConstants& c, const D3D11_RECT& rect) {
    upload_cb(g_blit_cb, &c, sizeof(c));
    ID3D11ShaderResourceView* none[2] = {};
    g_ctx->PSSetShaderResources(0, 2, none);
    g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const D3D11_VIEWPORT vp = {0, 0, float(target_w), float(target_h), 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetScissorRects(1, &rect);
    g_ctx->RSSetState(g_blit_rs);
    g_ctx->OMSetDepthStencilState(g_blit_ds, 0);
    const float bf[4] = {};
    g_ctx->OMSetBlendState(g_blit_bs, bf, 0xFFFFFFFF);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_blit_vs, nullptr, 0);
    g_ctx->GSSetShader(nullptr, nullptr, 0);
    g_ctx->PSSetShader(g_blit_ps, nullptr, 0);
    g_ctx->PSSetConstantBuffers(0, 1, &g_blit_cb);
    ID3D11ShaderResourceView* srvs[2] = {color, depth};
    g_ctx->PSSetShaderResources(0, 2, srvs);
    g_ctx->Draw(3, 0);
    g_ctx->PSSetShaderResources(0, 2, none);
    ID3D11RenderTargetView* no_rtv = nullptr;
    g_ctx->OMSetRenderTargets(1, &no_rtv, nullptr);
}

// ---- resolve ---------------------------------------------------------------------------------------------
ID3D11Texture2D* g_staging = nullptr;
DXGI_FORMAT g_staging_format = DXGI_FORMAT_UNKNOWN;
uint32_t g_staging_w = 0, g_staging_h = 0;

void read_pixel_float(const uint8_t* p, DXGI_FORMAT f, float out[4]) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            for (int i = 0; i < 4; i++) out[i] = p[i] / 255.0f;
            break;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
            uint32_t v;
            memcpy(&v, p, 4);
            out[0] = (v & 0x3FF) / 1023.0f, out[1] = ((v >> 10) & 0x3FF) / 1023.0f, out[2] = ((v >> 20) & 0x3FF) / 1023.0f;
            out[3] = (v >> 30) / 3.0f;
            break;
        }
        case DXGI_FORMAT_R16G16_TYPELESS: {
            uint16_t h[2];
            memcpy(h, p, 4);
            out[0] = half_to_float(h[0]), out[1] = half_to_float(h[1]), out[2] = 0, out[3] = 1;
            break;
        }
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
            uint16_t h[4];
            memcpy(h, p, 8);
            for (int i = 0; i < 4; i++) out[i] = half_to_float(h[i]);
            break;
        }
        case DXGI_FORMAT_R32_TYPELESS:
            memcpy(out, p, 4), out[1] = out[2] = 0, out[3] = 1;
            break;
        case DXGI_FORMAT_R32G32_TYPELESS:
            memcpy(out, p, 8), out[2] = 0, out[3] = 1;
            break;
        default:
            out[0] = out[1] = out[2] = out[3] = 0;
            break;
    }
}

uint32_t unorm(float v, uint32_t bits) {
    const float m = float((1u << bits) - 1);
    return uint32_t(std::clamp(v, 0.0f, 1.0f) * m + 0.5f);
}

// Encodes one pixel into the guest texture format. Returns the byte count (0 = unsupported).
uint32_t encode_pixel(TextureFormat f, const float c[4], uint8_t* out) {
    uint32_t v;
    switch (f) {
        case TextureFormat::k8_8_8_8: case TextureFormat::k8_8_8_8_A: case TextureFormat::k8_8_8_8_AS_16_16_16_16:
            v = unorm(c[0], 8) | (unorm(c[1], 8) << 8) | (unorm(c[2], 8) << 16) | (unorm(c[3], 8) << 24);
            memcpy(out, &v, 4);
            return 4;
        case TextureFormat::k2_10_10_10: case TextureFormat::k2_10_10_10_AS_16_16_16_16:
            v = unorm(c[0], 10) | (unorm(c[1], 10) << 10) | (unorm(c[2], 10) << 20) | (unorm(c[3], 2) << 30);
            memcpy(out, &v, 4);
            return 4;
        case TextureFormat::k5_6_5:
            v = unorm(c[0], 5) | (unorm(c[1], 6) << 5) | (unorm(c[2], 5) << 11);
            memcpy(out, &v, 2);
            return 2;
        case TextureFormat::k8:
            out[0] = uint8_t(unorm(c[0], 8));
            return 1;
        case TextureFormat::k8_8:
            out[0] = uint8_t(unorm(c[0], 8)), out[1] = uint8_t(unorm(c[1], 8));
            return 2;
        case TextureFormat::k16_16_FLOAT: {
            const uint16_t h[2] = {float_to_half(c[0]), float_to_half(c[1])};
            memcpy(out, h, 4);
            return 4;
        }
        case TextureFormat::k16_16_16_16_FLOAT: {
            const uint16_t h[4] = {float_to_half(c[0]), float_to_half(c[1]), float_to_half(c[2]), float_to_half(c[3])};
            memcpy(out, h, 8);
            return 8;
        }
        case TextureFormat::k16_16:
            v = unorm(c[0], 16) | (unorm(c[1], 16) << 16);
            memcpy(out, &v, 4);
            return 4;
        case TextureFormat::k32_FLOAT:
            memcpy(out, c, 4);
            return 4;
        case TextureFormat::k32_32_FLOAT:
            memcpy(out, c, 8);
            return 8;
        default:
            return 0;
    }
}

void store_swapped(uint8_t* dst, const uint8_t* src, uint32_t n, uint32_t endian128) {
    // Endian128: 0 none, 1 8in16, 2 8in32, 3 16in32, 4 8in64, 5 8in128
    uint8_t tmp[16];
    memcpy(tmp, src, n);
    if (endian128 == 4 && n == 8) {
        uint64_t q;
        memcpy(&q, tmp, 8);
        q = _byteswap_uint64(q);
        memcpy(dst, &q, 8);
        return;
    }
    if (endian128 >= 1 && endian128 <= 3) {
        for (uint32_t i = 0; i + 4 <= n; i += 4) {
            uint32_t w;
            memcpy(&w, tmp + i, 4);
            w = gpu_swap32(w, endian128);
            memcpy(tmp + i, &w, 4);
        }
        if (n == 2 && endian128 == 1) std::swap(tmp[0], tmp[1]);
    }
    memcpy(dst, tmp, n);
}

// rectangle in samples
void clear_targets(const uint32_t* regs, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    const uint32_t cc = regs[RB_COPY_CONTROL];
    const uint32_t pitch = surface_info(regs).pitch;
    const uint32_t src = cc & 7;
    if (((cc >> 8) & 1) && src < 4) {
        static const uint32_t info_regs[4] = {RB_COLOR_INFO, RB_COLOR1_INFO, RB_COLOR2_INFO, RB_COLOR3_INFO};
        const uint32_t info = regs[info_regs[src]];
        RenderTarget* rt = get_rt(info & 0xFFF, pitch, (info >> 16) & 0xF, false);
        if (rt && rt->rtv) {
            const uint32_t v = regs[RB_COLOR_CLEAR], lo = regs[RB_COLOR_CLEAR_LO];
            float c[4];
            const uint32_t fmt = (info >> 16) & 0xF;
            if (fmt == 0 || fmt == 1) {
                for (int i = 0; i < 4; i++) c[i] = ((v >> (i * 8)) & 0xFF) / 255.0f;
            } else if (fmt == 2 || fmt == 10) {
                c[0] = (v & 0x3FF) / 1023.0f, c[1] = ((v >> 10) & 0x3FF) / 1023.0f, c[2] = ((v >> 20) & 0x3FF) / 1023.0f;
                c[3] = (v >> 30) / 3.0f;
            } else if (fmt == 14) {
                memcpy(c, &v, 4), c[1] = c[2] = 0, c[3] = 1;
            } else {
                c[0] = half_to_float(uint16_t(lo)), c[1] = half_to_float(uint16_t(lo >> 16));
                c[2] = half_to_float(uint16_t(v)), c[3] = half_to_float(uint16_t(v >> 16));
            }
            ID3D11DeviceContext1* c1 = nullptr;
            if (SUCCEEDED(g_ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&c1))) {
                const D3D11_RECT r = {hs(x0), hs(y0), hs(x1), hs(y1)};
                c1->ClearView(rt->rtv, c, &r, 1);
                c1->Release();
            } else {
                g_ctx->ClearRenderTargetView(rt->rtv, c);
            }
        }
    }
    if ((cc >> 9) & 1) {
        const uint32_t di = regs[RB_DEPTH_INFO];
        RenderTarget* rt = get_rt(di & 0xFFF, pitch, (di >> 16) & 1, true);
        if (rt && rt->dsv) {
            const uint32_t v = regs[RB_DEPTH_CLEAR];
            const float d = ((di >> 16) & 1) ? f24_to_f32(v >> 8) : float(v >> 8) / 16777215.0f;
            g_ctx->ClearDepthStencilView(rt->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, std::clamp(d, 0.0f, 1.0f),
                                         UINT8(v & 0xFF));
        }
    }
}

void resolve(const uint32_t* regs) {
    ProfScope prof(2);
    g_stats.resolves++;
    const uint32_t cc = regs[RB_COPY_CONTROL];
    const uint32_t src_sel = cc & 7;
    const uint32_t copy_cmd = (cc >> 20) & 3;
    const uint32_t surface = regs[RB_SURFACE_INFO];
    const Surface sf = surface_info(regs);
    const uint32_t pitch = sf.pitch_px;
    // rectangle from the three vertices in vertex fetch constant 0
    const VertexFetch vf = decode_vertex_fetch(regs[SHADER_CONSTANT_FETCH_00_0], regs[SHADER_CONSTANT_FETCH_00_0 + 1]);
    if (vf.type != 3 || vf.size < 24) return;
    const float half = (regs[PA_SU_VTX_CNTL] & 1) ? 0.0f : 0.5f;
    int32_t fx[6];
    for (int i = 0; i < 6; i++) {
        uint32_t raw;
        memcpy(&raw, gmem(vf.address + i * 4), 4);
        const float v = as_float(gpu_swap32(raw, vf.endian)) + half;
        fx[i] = int32_t(std::floor(v * 256.0f + 0.5f));
    }
    int32_t x0 = (std::min({fx[0], fx[2], fx[4]}) + 127) >> 8, y0 = (std::min({fx[1], fx[3], fx[5]}) + 127) >> 8;
    int32_t x1 = (std::max({fx[0], fx[2], fx[4]}) + 127) >> 8, y1 = (std::max({fx[1], fx[3], fx[5]}) + 127) >> 8;
    if ((regs[PA_SU_SC_MODE_CNTL] >> 16) & 1) {
        const uint32_t wo = regs[PA_SC_WINDOW_OFFSET];
        const int32_t ox = sext(wo & 0x7FFF, 15), oy = sext((wo >> 16) & 0x7FFF, 15);
        x0 += ox, x1 += ox, y0 += oy, y1 += oy;
    }
    const Scissor sc = scissor(regs);
    x0 = std::clamp(x0, sc.x0, std::max(sc.x0, sc.x1));
    x1 = std::clamp(x1, sc.x0, std::max(sc.x0, sc.x1));
    y0 = std::clamp(y0, sc.y0, std::max(sc.y0, sc.y1));
    y1 = std::clamp(y1, sc.y0, std::max(sc.y0, sc.y1));
    x0 &= ~7, y0 &= ~7;
    x1 = (x1 + 7) & ~7, y1 = (y1 + 7) & ~7;
    x1 = std::min<int32_t>(x1, int32_t(pitch & ~7u));
    y1 = std::min<int32_t>(y1, int32_t(kRtHeight >> sf.syl));
    if (x0 >= x1 || y0 >= y1) {
        clear_targets(regs, 0, 0, 0, 0);
        return;
    }
    const int32_t sx0 = x0 << sf.sxl, sy0 = y0 << sf.syl, sx1 = x1 << sf.sxl, sy1 = y1 << sf.syl;
    const uint32_t dest_base = regs[RB_COPY_DEST_BASE];
    const uint32_t dest_pitch_reg = regs[RB_COPY_DEST_PITCH];
    const uint32_t dest_info = regs[RB_COPY_DEST_INFO];
    const uint32_t dest_pitch = dest_pitch_reg & 0x3FFF;
    const uint32_t dest_endian = dest_info & 7;
    const TextureFormat dest_fmt = TextureFormat((dest_info >> 7) & 0x3F);
    const bool dest_swap = (dest_info >> 24) & 1;
    const int32_t exp_bias = sext((dest_info >> 16) & 0x3F, 6);

    {
        const uint64_t sig = hash64(&dest_base, 4, uint64_t(dest_info) << 32 | cc) ^ (uint64_t(x1 - x0) << 48 | uint64_t(y1 - y0) << 32);
        if (g_verbose && log_once(sig))
            LOGI("Resolve: src %u (pitch %u, msaa %u) rect %d,%d-%d,%d -> %08X pitch %u fmt %u endian %u cmd %u clear %u%u",
                 src_sel, pitch, (surface >> 16) & 3, x0, y0, x1, y1, dest_base, dest_pitch, uint32_t(dest_fmt), dest_endian,
                 copy_cmd, (cc >> 8) & 1, (cc >> 9) & 1);
    }
    bool gpu_done = false;
    if ((copy_cmd == 0 || copy_cmd == 1) && dest_base && dest_pitch && !g_cpu_resolve &&
        !(g_capture_frame && g_frame == g_capture_frame)) {
        const bool depth = src_sel >= 4;
        RenderTarget* rt;
        if (depth) {
            const uint32_t di = regs[RB_DEPTH_INFO];
            rt = get_rt(di & 0xFFF, sf.pitch, (di >> 16) & 1, true);
        } else {
            static const uint32_t info_regs[4] = {RB_COLOR_INFO, RB_COLOR1_INFO, RB_COLOR2_INFO, RB_COLOR3_INFO};
            const uint32_t info = regs[info_regs[src_sel]];
            rt = get_rt(info & 0xFFF, sf.pitch, (info >> 16) & 0xF, false);
        }
        // depth resolves keep float depth for k24_8 textures; a raw copy into k8_8_8_8 packs the 24-bit value
        int mode = 0;
        TextureFormat tf = dest_fmt;
        if (depth) {
            // D3D resolves depth with a k_8_8_8_8 destination but samples it as k_24_8(_FLOAT): keep float depth,
            // tagged with the depth format, so depth texture fetches find it
            const bool f24 = (regs[RB_DEPTH_INFO] >> 16) & 1;
            mode = 1;
            tf = f24 ? TextureFormat::k24_8_FLOAT : TextureFormat::k24_8;
        }
        uint32_t bpp;
        const DXGI_FORMAT hf = resolve_host_format(tf, &bpp);
        if (rt && rt->srv && hf != DXGI_FORMAT_UNKNOWN && g_blit_ps) {
            const uint32_t pitch_aligned = align_up(dest_pitch, 32);
            const uint32_t fclass = format_class(tf);
            int32_t dx = 0, dy = 0;
            ResolveTarget* t = find_resolve_target(dest_base, pitch_aligned, fclass, &dx, &dy);
            if (t && dy + y1 > int32_t(t->height)) grow_resolve_target(t, uint32_t(dy + y1));
            const bool created = !t;
            if (!t) {
                uint32_t h = (dest_pitch_reg >> 16) & 0x3FFF;
                if (!h) h = uint32_t(y1);
                t = create_resolve_target(dest_base, pitch_aligned, dest_pitch, h, fclass, hf, bpp);
            }
            if (g_verbose && t && log_once(0x7700000000000000ull ^ (uint64_t(dest_base) << 20) ^ (uint64_t(t->base) << 1) ^ uint64_t(dy) ^ (uint64_t(created) << 63)))
                LOGI("GPU resolve %08X rect %d,%d-%d,%d -> target %08X %ux%u at +%d,+%d%s (dest height reg %u)", dest_base,
                     x0, y0, x1, y1, t->base, t->width, t->height, dx, dy, created ? " (new)" : "",
                     (dest_pitch_reg >> 16) & 0x3FFF);
            if (t) {
                BlitConstants c = {};
                c.src_origin[0] = hs(sx0), c.src_origin[1] = hs(sy0);
                c.dst_origin[0] = hs(dx + x0), c.dst_origin[1] = hs(dy + y0);
                c.sxl = depth ? 0 : int32_t(sf.sxl);
                c.syl = depth ? 0 : int32_t(sf.syl);
                c.mode = mode;
                c.swap = dest_swap;
                c.scale = copy_cmd == 1 && exp_bias ? std::ldexp(1.0f, exp_bias) : 1.0f;
                c.swizzle = -1;
                const D3D11_RECT r = {std::max(0, hs(dx + x0)), std::max(0, hs(dy + y0)),
                                      std::min(int32_t(t->hw), hs(dx + x1)), std::min(int32_t(t->hh), hs(dy + y1))};
                if (r.left < r.right && r.top < r.bottom) {
                    if (depth && (sf.sxl || sf.syl)) {
                        // depth is point sampled: step over samples by scaling the destination origin
                        c.sxl = int32_t(sf.sxl), c.syl = int32_t(sf.syl);
                    }
                    run_blit(t->rtv, t->hw, t->hh, depth ? nullptr : rt->srv, depth ? rt->srv : nullptr, c, r);
                }
                t->generation = ++g_resolve_generation;
                gpu_done = true;
            }
        }
    }
    if (!gpu_done && (copy_cmd == 0 || copy_cmd == 1) && dest_base && dest_pitch) {
        RenderTarget* rt = nullptr;
        bool depth = src_sel >= 4;
        if (depth) {
            const uint32_t di = regs[RB_DEPTH_INFO];
            rt = get_rt(di & 0xFFF, sf.pitch, (di >> 16) & 1, true);
        } else {
            static const uint32_t info_regs[4] = {RB_COLOR_INFO, RB_COLOR1_INFO, RB_COLOR2_INFO, RB_COLOR3_INFO};
            const uint32_t info = regs[info_regs[src_sel]];
            rt = get_rt(info & 0xFFF, sf.pitch, (info >> 16) & 0xF, false);
        }
        if (rt && rt->tex) {
            const uint32_t w = uint32_t(x1 - x0), h = uint32_t(y1 - y0);
            const uint32_t sw = uint32_t(hs(sx1) - hs(sx0)), sh = uint32_t(hs(sy1) - hs(sy0));
            D3D11_TEXTURE2D_DESC td;
            rt->tex->GetDesc(&td);
            if (!g_staging || g_staging_format != td.Format || g_staging_w < sw || g_staging_h < sh) {
                release(g_staging);
                D3D11_TEXTURE2D_DESC sd = td;
                sd.Width = std::max(sw, g_staging_format == td.Format ? g_staging_w : 0u);
                sd.Height = std::max(sh, g_staging_format == td.Format ? g_staging_h : 0u);
                sd.BindFlags = 0;
                sd.Usage = D3D11_USAGE_STAGING;
                sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                g_dev->CreateTexture2D(&sd, nullptr, &g_staging);
                g_staging_format = td.Format;
                g_staging_w = sd.Width;
                g_staging_h = sd.Height;
            }
            if (g_staging) {
                const D3D11_BOX box = {uint32_t(hs(sx0)), uint32_t(hs(sy0)), 0, uint32_t(hs(sx1)), uint32_t(hs(sy1)), 1};
                // host offset (inside the box) of guest sample s along one axis
                const auto hx = [&](int32_t s) { return uint32_t(hs(sx0 + s) - hs(sx0)); };
                const auto hy = [&](int32_t s) { return uint32_t(hs(sy0 + s) - hs(sy0)); };
                g_ctx->CopySubresourceRegion(g_staging, 0, 0, 0, 0, rt->tex, 0, &box);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(g_ctx->Map(g_staging, 0, D3D11_MAP_READ, 0, &m))) {
                    const uint32_t pitch_aligned = align_up(dest_pitch, 32);
                    uint8_t* dest = gmem(dest_base);
                    uint32_t bpp = 4;
                    uint8_t px[16];
                    const float scale = exp_bias ? std::ldexp(1.0f, exp_bias) : 1.0f;
                    const float dummy[4] = {};
                    bpp = depth ? 4 : std::max<uint32_t>(encode_pixel(dest_fmt, dummy, px), 1u);
                    const uint32_t bpp_log2 = log2_floor(bpp);
                    uint32_t max_off = 0;
                    const bool capture = g_capture_frame && g_frame == g_capture_frame;
                    std::vector<uint8_t> cap;
                    if (capture) cap.assign(size_t(w) * h * 3, 0);
                    const uint32_t nsx = 1u << sf.sxl, nsy = 1u << sf.syl;
                    const float inv_samples = 1.0f / float(nsx * nsy);
                    for (uint32_t yy = 0; yy < h; yy++) {
                        const uint8_t* base = static_cast<const uint8_t*>(m.pData);
                        const uint8_t* row = base + size_t(hy(int32_t(yy << sf.syl))) * m.RowPitch;
                        for (uint32_t xx = 0; xx < w; xx++) {
                            uint32_t n;
                            if (depth) {
                                uint32_t v;
                                if (td.Format == DXGI_FORMAT_R24G8_TYPELESS) {
                                    uint32_t raw;
                                    memcpy(&raw, row + hx(int32_t(xx << sf.sxl)) * 4, 4);
                                    v = ((raw & 0xFFFFFF) << 8) | (raw >> 24);
                                } else {
                                    float d;
                                    uint32_t st;
                                    memcpy(&d, row + hx(int32_t(xx << sf.sxl)) * 8, 4);
                                    memcpy(&st, row + hx(int32_t(xx << sf.sxl)) * 8 + 4, 4);
                                    v = (f32_to_f24(d) << 8) | (st & 0xFF);
                                }
                                memcpy(px, &v, 4);
                                n = 4;
                                if (capture) {
                                    const uint8_t g = uint8_t((v >> 24) & 0xFF);
                                    uint8_t* cp = &cap[(size_t(yy) * w + xx) * 3];
                                    cp[0] = cp[1] = cp[2] = g;
                                }
                            } else {
                                float c[4];
                                const uint32_t src_bpp = td.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? 8
                                                         : td.Format == DXGI_FORMAT_R32G32_TYPELESS      ? 8
                                                                                                         : 4;
                                c[0] = c[1] = c[2] = c[3] = 0.0f;
                                for (uint32_t j = 0; j < nsy; j++)
                                    for (uint32_t i = 0; i < nsx; i++) {
                                        float sc4[4];
                                        read_pixel_float(base + size_t(hy(int32_t((yy << sf.syl) + j))) * m.RowPitch +
                                                             hx(int32_t((xx << sf.sxl) + i)) * src_bpp,
                                                         td.Format, sc4);
                                        for (int k = 0; k < 4; k++) c[k] += sc4[k];
                                    }
                                for (float& v : c) v *= inv_samples;
                                if (capture) {
                                    uint8_t* cp = &cap[(size_t(yy) * w + xx) * 3];
                                    for (int k = 0; k < 3; k++) cp[k] = uint8_t(unorm(c[k], 8));
                                }
                                if (dest_swap) std::swap(c[0], c[2]);
                                if (copy_cmd == 1 && scale != 1.0f)
                                    for (float& v : c) v *= scale;
                                n = encode_pixel(dest_fmt, c, px);
                                if (!n) continue;
                            }
                            const int32_t dx = x0 + int32_t(xx), dy = y0 + int32_t(yy);
                            const uint32_t off = uint32_t(tiled_offset_2d(dx, dy, pitch_aligned, bpp_log2));
                            store_swapped(dest + off, px, n, dest_endian);
                            max_off = std::max(max_off, off + n);
                        }
                    }
                    g_ctx->Unmap(g_staging, 0);
                    g_resolved_ranges.push_back({dest_base, dest_base + max_off});
                    if (capture) {
                        char name[96];
                        snprintf(name, sizeof(name), "cap_%03u_src%u_%08X_fmt%u_%ux%u.bmp", g_capture_seq++, src_sel,
                                 dest_base, uint32_t(dest_fmt), w, h);
                        write_bmp(g_cache_dir.parent_path() / "capture" / name, w, h, cap);
                    }
                }
            }
        }
    }
    clear_targets(regs, sx0, sy0, sx1, sy1);
}

// Debug: writes a 1/4-scale BMP of a colour render target (top 720 rows).
void capture_rt(RenderTarget* rt, const char* label) {
    if (!rt || !rt->tex || rt->depth) return;
    D3D11_TEXTURE2D_DESC td;
    rt->tex->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Height = std::min<uint32_t>(td.Height, 720);
    sd.BindFlags = 0;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* st = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&sd, nullptr, &st))) return;
    const D3D11_BOX box = {0, 0, 0, sd.Width, sd.Height, 1};
    g_ctx->CopySubresourceRegion(st, 0, 0, 0, 0, rt->tex, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        const uint32_t w = sd.Width / 4, h = sd.Height / 4;
        std::vector<uint8_t> rgb(size_t(w) * h * 3);
        const uint32_t bpp = td.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS || td.Format == DXGI_FORMAT_R32G32_TYPELESS ? 8 : 4;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                float c[4];
                read_pixel_float(static_cast<const uint8_t*>(m.pData) + size_t(y * 4) * m.RowPitch + x * 4 * bpp, td.Format, c);
                for (int k = 0; k < 3; k++) rgb[(size_t(y) * w + x) * 3 + k] = uint8_t(unorm(c[k], 8));
            }
        g_ctx->Unmap(st, 0);
        char name[96];
        snprintf(name, sizeof(name), "cap_%03u_%s.bmp", g_capture_seq++, label);
        write_bmp(g_cache_dir.parent_path() / "capture" / name, w, h, rgb);
    }
    st->Release();
}

// ---- primitive conversion ------------------------------------------------------------------------------
std::vector<uint32_t> g_indices;

// Returns false if the primitive type is not supported.
bool build_indices(uint32_t prim, uint32_t count, const IndexInfo& ii, uint32_t reset_index, bool reset_enabled,
                   D3D11_PRIMITIVE_TOPOLOGY* topo, bool* use_gs, bool* need_ib) {
    std::vector<uint32_t> src;
    if (ii.indexed) {
        src.resize(count);
        const uint8_t* p = gmem(ii.base);
        for (uint32_t i = 0; i < count; i++) {
            uint32_t v;
            if (ii.is32) {
                memcpy(&v, p + i * 4, 4);
                v = gpu_swap32(v, ii.endian);
            } else {
                uint16_t h;
                memcpy(&h, p + i * 2, 2);
                if (ii.endian == 1 || ii.endian == 2) h = _byteswap_ushort(h);
                v = h;
            }
            if (reset_enabled && v == reset_index) v = 0xFFFFFFFFu;
            src[i] = v;
        }
    }
    auto idx = [&](uint32_t i) { return ii.indexed ? src[i] : i; };
    *use_gs = false;
    *need_ib = true;
    g_indices.clear();
    switch (PrimitiveType(prim)) {
        case PrimitiveType::PointList: *topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;
        case PrimitiveType::LineList: *topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
        case PrimitiveType::LineStrip: *topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
        case PrimitiveType::TriangleList: *topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
        case PrimitiveType::TriangleStrip: *topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
        case PrimitiveType::RectangleList:
            *topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            *use_gs = true;
            break;
        case PrimitiveType::TriangleFan:
        case PrimitiveType::Polygon:
            *topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            for (uint32_t i = 1; i + 1 < count; i++) g_indices.insert(g_indices.end(), {idx(0), idx(i), idx(i + 1)});
            return true;
        case PrimitiveType::QuadList:
            *topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            for (uint32_t i = 0; i + 3 < count; i += 4)
                g_indices.insert(g_indices.end(), {idx(i), idx(i + 1), idx(i + 2), idx(i), idx(i + 2), idx(i + 3)});
            return true;
        case PrimitiveType::LineLoop:
            *topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
            for (uint32_t i = 0; i < count; i++) g_indices.push_back(idx(i));
            if (count) g_indices.push_back(idx(0));
            return true;
        default:
            return false;
    }
    if (ii.indexed) g_indices = std::move(src);
    else *need_ib = false;
    return true;
}

ID3D11ShaderResourceView* g_front_srv = nullptr;
ID3D11RenderTargetView* g_front_rtv = nullptr;
ID3D11Texture2D* g_front_tex = nullptr;
uint32_t g_front_w = 0, g_front_h = 0;

}  // namespace

std::mutex& device_lock() { return g_lock; }
bool ready() { return g_ready; }

bool init(ID3D11Device* device, ID3D11DeviceContext* context) {
    g_dev = device;
    g_ctx = context;
    ID3D11Multithread* mt = nullptr;
    if (SUCCEEDED(g_ctx->QueryInterface(__uuidof(ID3D11Multithread), (void**)&mt))) {
        mt->SetMultithreadProtected(TRUE);
        mt->Release();
    }
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_cache_dir = std::filesystem::path(exe).parent_path() / "shader_cache";
    {
        // SWSBR_RENDER_SCALE (percent) overrides the launcher setting
        char buf[16];
        int pct = cfg::get().render_scale;
        if (GetEnvironmentVariableA("SWSBR_RENDER_SCALE", buf, sizeof(buf))) pct = atoi(buf);
        g_scale_pct = uint32_t(std::clamp(pct, 50, 400));
        LOGI("Renderer: render scale %u%%", g_scale_pct);
    }
    std::error_code ec;
    std::filesystem::create_directories(g_cache_dir, ec);
    if (g_capture_frame) std::filesystem::create_directories(g_cache_dir.parent_path() / "capture", ec);

    D3D11_FEATURE_DATA_D3D11_OPTIONS opts = {};
    g_dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &opts, sizeof(opts));
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 32u << 20;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (FAILED(g_dev->CreateBuffer(&bd, nullptr, &g_vring.buf))) return false;
    g_vring.size = bd.ByteWidth;
    g_vring.no_overwrite = opts.MapNoOverwriteOnDynamicBufferSRV;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = DXGI_FORMAT_R32_TYPELESS;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    sv.BufferEx.NumElements = bd.ByteWidth / 4;
    sv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    g_dev->CreateShaderResourceView(g_vring.buf, &sv, &g_vring.srv);
    bd.ByteWidth = 8u << 20;
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    bd.MiscFlags = 0;
    if (FAILED(g_dev->CreateBuffer(&bd, nullptr, &g_iring.buf))) return false;
    g_iring.size = bd.ByteWidth;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    for (int i = 0; i < 2; i++) {
        bd.ByteWidth = 4096;
        g_dev->CreateBuffer(&bd, nullptr, &g_cb_float[i]);
        bd.ByteWidth = align_up(sizeof(shader::SystemConstants), 16);
        g_dev->CreateBuffer(&bd, nullptr, &g_cb_sys[i]);
    }
    ID3DBlob *gs = nullptr, *err = nullptr;
    if (SUCCEEDED(D3DCompile(kRectGs, strlen(kRectGs), "rect_gs", nullptr, nullptr, "main", "gs_5_0", 0, 0, &gs, &err))) {
        g_dev->CreateGeometryShader(gs->GetBufferPointer(), gs->GetBufferSize(), nullptr, &g_rect_gs);
        gs->Release();
    } else {
        LOGE("Rectangle list geometry shader failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
    }
    release(err);
    for (uint32_t d = 0; d < 4; d++) g_dummy[d] = make_dummy(d);
    {
        ID3DBlob *vsb = nullptr, *psb = nullptr, *e = nullptr;
        if (SUCCEEDED(D3DCompile(kBlitShader, strlen(kBlitShader), "blit", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &e)) &&
            SUCCEEDED(D3DCompile(kBlitShader, strlen(kBlitShader), "blit", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &e))) {
            g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_blit_vs);
            g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_blit_ps);
        } else {
            LOGE("Resolve shader failed: %s", e ? (const char*)e->GetBufferPointer() : "?");
        }
        release(vsb);
        release(psb);
        release(e);
        D3D11_BUFFER_DESC cb = {};
        cb.ByteWidth = align_up(sizeof(BlitConstants), 16);
        cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        g_dev->CreateBuffer(&cb, nullptr, &g_blit_cb);
        D3D11_RASTERIZER_DESC rs = {};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        rs.ScissorEnable = TRUE;
        g_dev->CreateRasterizerState(&rs, &g_blit_rs);
        D3D11_DEPTH_STENCIL_DESC ds = {};
        g_dev->CreateDepthStencilState(&ds, &g_blit_ds);
        D3D11_BLEND_DESC bs = {};
        bs.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_dev->CreateBlendState(&bs, &g_blit_bs);
    }
    g_ready = true;
    LOGI("Renderer: Direct3D 11 back end ready (shader cache %ls, SRV no-overwrite %d)", g_cache_dir.c_str(),
         int(g_vring.no_overwrite));
    return true;
}

void load_shader(bool pixel, const uint32_t* words, uint32_t n) {
    if (!g_ready || !n) return;
    std::vector<uint32_t> w(words, words + n);
    const uint64_t h = hash64(w.data(), n * 4, kTranslatorVersion * 0x1000193ull + (pixel ? 2 : 1));
    auto it = g_shaders.find(h);
    if (it != g_shaders.end()) {
        (pixel ? g_cur_ps : g_cur_vs) = it->second;
        return;
    }
    auto* s = new Shader;
    s->hash = h;
    s->info = shader::translate(w.data(), n, pixel ? shader::Stage::Pixel : shader::Stage::Vertex);
    if (g_dump_shaders) {
        std::ofstream(g_cache_dir / (std::to_string(h) + (pixel ? ".ps.hlsl" : ".vs.hlsl"))) << s->info.hlsl;
        std::ofstream(g_cache_dir / (std::to_string(h) + (pixel ? ".ps.bin" : ".vs.bin")), std::ios::binary)
            .write(reinterpret_cast<const char*>(w.data()), n * 4);
    }
    if (!s->info.ok) {
        LOGW("Shader %016llX not translated: %s", h, s->info.error.c_str());
        s->failed = true;
    } else if (!compile(*s, pixel)) {
        s->failed = true;
    }
    g_stats.shaders++;
    if (s->failed) g_stats.shader_failures++;
    g_shaders[h] = s;
    (pixel ? g_cur_ps : g_cur_vs) = s;
}

void draw(const uint32_t* regs, uint32_t prim, uint32_t count, const IndexInfo& ii) {
    if (!g_ready) return;
    std::lock_guard lk(g_lock);
    ProfScope prof(0);
    const EdramMode mode = EdramMode(regs[RB_MODECONTROL] & 7);
    if (mode == EdramMode::Copy) {
        resolve(regs);
        return;
    }
    if ((mode != EdramMode::ColorDepth && mode != EdramMode::DepthOnly) || !count) {
        g_stats.draws_skipped++, g_skip[0]++;
        return;
    }
    Shader* vs = g_cur_vs;
    Shader* psh = g_cur_ps;
    if (!vs || vs->failed || !vs->vs || (mode == EdramMode::ColorDepth && (!psh || psh->failed || !psh->ps))) {
        g_stats.draws_skipped++, g_skip[1]++;
        return;
    }
    // ---- render targets ----
    const Surface sf = surface_info(regs);
    const uint32_t pitch = sf.pitch;
    if (!pitch) {
        g_stats.draws_skipped++, g_skip[2]++;
        return;
    }
    static const uint32_t info_regs[4] = {RB_COLOR_INFO, RB_COLOR1_INFO, RB_COLOR2_INFO, RB_COLOR3_INFO};
    ID3D11RenderTargetView* rtvs[4] = {};
    uint32_t rt_mask = 0;
    const uint32_t color_mask = regs[RB_COLOR_MASK];
    if (mode == EdramMode::ColorDepth) {
        for (uint32_t i = 0; i < 4; i++) {
            if (!(psh->info.color_exports & (1u << i)) || !((color_mask >> (i * 4)) & 0xF)) continue;
            const uint32_t info = regs[info_regs[i]];
            RenderTarget* rt = get_rt(info & 0xFFF, pitch, (info >> 16) & 0xF, false);
            if (rt && rt->rtv) {
                rtvs[i] = rt->rtv;
                rt_mask |= 1u << i;
            }
        }
    }
    const uint32_t dc = regs[RB_DEPTHCONTROL];
    ID3D11DepthStencilView* dsv = nullptr;
    if (dc & 3) {
        const uint32_t di = regs[RB_DEPTH_INFO];
        RenderTarget* rt = get_rt(di & 0xFFF, pitch, (di >> 16) & 1, true);
        if (rt) dsv = rt->dsv;
    }
    if (!rt_mask && !dsv) {
        if (log_once(0x7000000000ull ^ (uint64_t(color_mask) << 32) ^ (uint64_t(dc) << 8) ^ uint32_t(mode) ^
                     (psh ? psh->info.color_exports << 4 : 0)))
            LOGI("Draw skipped (no target): mode %u color mask %08X exports %X ci %08X dc %08X di %08X", uint32_t(mode),
                 color_mask, psh ? psh->info.color_exports : 0, regs[RB_COLOR_INFO], dc, regs[RB_DEPTH_INFO]);
        g_stats.draws_skipped++, g_skip[3]++;
        if (g_verbose && log_once(0x200000000ull ^ (vs->hash * 31 + (psh ? psh->hash : 0)) ^ color_mask ^ (uint64_t(dc) << 20)))
            LOGI("Renderer: draw without targets: mode %u vs %016llX ps %016llX exports %X color mask %X depthctl %08X "
                 "color info %08X prim %u count %u",
                 uint32_t(mode), vs->hash, psh ? psh->hash : 0, psh ? psh->info.color_exports : 0, color_mask, dc,
                 regs[RB_COLOR_INFO], prim, count);
        return;
    }
    // ---- primitive ----
    D3D11_PRIMITIVE_TOPOLOGY topo;
    bool use_gs, need_ib;
    const bool reset_enabled = (regs[PA_SU_SC_MODE_CNTL] >> 21) & 1;
    if (!build_indices(prim, count, ii, regs[VGT_MULTI_PRIM_IB_RESET_INDX], reset_enabled, &topo, &use_gs, &need_ib)) {
        g_stats.draws_skipped++, g_skip[4]++;
        if (log_once(0x100 + prim)) LOGW("Renderer: primitive type %u not supported", prim);
        return;
    }
    if (use_gs && !g_rect_gs) {
        g_stats.draws_skipped++, g_skip[5]++;
        return;
    }
    // ---- constants ----
    shader::SystemConstants sys[2] = {};
    memcpy(sys[0].bools, regs + SHADER_CONSTANT_BOOL_000_031, 32);
    memcpy(sys[0].loops, regs + SHADER_CONSTANT_LOOP_00, 128);
    const uint32_t vte = regs[PA_CL_VTE_CNTL];
    const float sx = (vte & 1) ? as_float(regs[PA_CL_VPORT_XSCALE]) : 1.0f;
    const float ox = (vte & 2) ? as_float(regs[PA_CL_VPORT_XOFFSET]) : 0.0f;
    const float sy = (vte & 4) ? as_float(regs[PA_CL_VPORT_YSCALE]) : 1.0f;
    const float oy = (vte & 8) ? as_float(regs[PA_CL_VPORT_YOFFSET]) : 0.0f;
    const float sz = (vte & 16) ? as_float(regs[PA_CL_VPORT_ZSCALE]) : 1.0f;
    const float oz = (vte & 32) ? as_float(regs[PA_CL_VPORT_ZOFFSET]) : 0.0f;
    float addx = 0, addy = 0;
    if ((regs[PA_SU_SC_MODE_CNTL] >> 16) & 1) {
        const uint32_t wo = regs[PA_SC_WINDOW_OFFSET];
        addx += float(sext(wo & 0x7FFF, 15));
        addy += float(sext((wo >> 16) & 0x7FFF, 15));
    }
    if (!(regs[PA_SU_VTX_CNTL] & 1)) addx += 0.5f, addy += 0.5f;
    const float W = float(std::max<uint32_t>(pitch, 1)), H = float(kRtHeight);
    const float fxs = float(1u << sf.sxl), fys = float(1u << sf.syl);  // pixels -> samples
    sys[0].ndc_scale[0] = 2.0f * sx * fxs / W;
    sys[0].ndc_scale[1] = -2.0f * sy * fys / H;
    sys[0].ndc_scale[2] = sz;
    sys[0].ndc_offset[0] = 2.0f * (ox + addx) * fxs / W - 1.0f;
    sys[0].ndc_offset[1] = 1.0f - 2.0f * (oy + addy) * fys / H;
    sys[0].ndc_offset[2] = oz;
    sys[0].base_index = int32_t(regs[VGT_INDX_OFFSET]);
    // PA_CL_VTE_CNTL: vtx_xy_fmt / vtx_z_fmt = 1 means the shader returned XY/W and Z/W; vtx_w0_fmt = 1 means W, not 1/W
    sys[0].vte_flags = ((vte >> 10) & 1) | (((vte >> 8) & 1) ? 2 : 0) | (((vte >> 9) & 1) ? 4 : 0);
    const uint32_t prog = regs[SQ_PROGRAM_CNTL];
    sys[0].param_gen = ((prog >> 18) & 1) ? int32_t((regs[SQ_CONTEXT_MISC] >> 8) & 0xFF) : -1;
    const uint32_t colorctl = regs[RB_COLORCONTROL];
    sys[0].alpha_func = ((colorctl >> 3) & 1) ? (colorctl & 7) : 7;
    sys[0].alpha_ref = as_float(regs[RB_ALPHA_REF]);
    sys[0].pos_scale = 100.0f / float(g_scale_pct);
    sys[1] = sys[0];

    // vertex data: only the vertices this draw can reach (index range x stride) are uploaded, unless a shader
    // fetches a stream with something other than the vertex index (SWSBR_FULL_VB=1 always uploads everything)
    static const bool full_vb = GetEnvironmentVariableW(L"SWSBR_FULL_VB", nullptr, 0) != 0;
    int64_t vmin = 0, vmax = int64_t(count) - 1;
    if (need_ib) {
        uint32_t lo = 0xFFFFFFFFu, hi = 0;
        for (uint32_t v : g_indices)
            if (v != 0xFFFFFFFFu) lo = std::min(lo, v), hi = std::max(hi, v);
        vmin = lo == 0xFFFFFFFFu ? 0 : lo, vmax = lo == 0xFFFFFFFFu ? -1 : hi;
    }
    vmin += int32_t(regs[VGT_INDX_OFFSET]), vmax += int32_t(regs[VGT_INDX_OFFSET]);
    for (uint32_t slot = 0; slot < 96; slot++) {
        if (!(vs->info.vfetch_used[slot >> 5] & (1u << (slot & 31)))) continue;
        const uint32_t base_reg = SHADER_CONSTANT_FETCH_00_0 + slot * 2;
        const VertexFetch f = decode_vertex_fetch(regs[base_reg], regs[base_reg + 1]);
        const uint32_t size = std::min<uint32_t>(f.size, 16u << 20);
        uint32_t start = 0, end = size;
        const uint32_t stride = vs->info.vfetch_stride[slot];
        if (!full_vb && stride && !(vs->info.vfetch_any[slot >> 5] & (1u << (slot & 31)))) {
            if (vmax < vmin) {
                end = 0;
            } else {
                start = uint32_t(std::clamp<int64_t>(vmin * stride, 0, size)) & ~15u;
                end = uint32_t(std::clamp<int64_t>(vmax * stride + vs->info.vfetch_end[slot], start, size));
            }
        }
        const uint32_t n = end - start;
        const uint32_t off = n ? g_vring.write(gmem(f.address + start), n) : ~0u;
        // the shader adds its byte offset (relative to the buffer start) to x and checks it against z
        sys[0].vfetch[slot][0] = off == ~0u ? 0 : off - start;
        sys[0].vfetch[slot][1] = f.endian;
        sys[0].vfetch[slot][2] = off == ~0u ? 0 : end;
    }
    // textures
    ID3D11ShaderResourceView* srvs[2][33] = {};
    ID3D11SamplerState* samplers[2][16] = {};
    Shader* stages[2] = {vs, mode == EdramMode::ColorDepth ? psh : nullptr};
    for (int st = 0; st < 2; st++) {
        Shader* s = stages[st];
        if (!s) continue;
        for (uint32_t slot = 0; slot < 32; slot++) {
            if (!(s->info.tex_used & (1u << slot))) continue;
            const TextureFetch t = decode_texture_fetch(regs + SHADER_CONSTANT_FETCH_00_0 + slot * 6);
            const uint32_t decl = s->info.tex_dim[slot] <= 1 ? 1 : s->info.tex_dim[slot];
            uint32_t comps_signed = 0;
            for (int c = 0; c < 4; c++) comps_signed += t.sign[c] == 1;
            const bool host_signed = t.sign[0] == 1;
            uint32_t w = 1, h = 1, d = 1;
            srvs[st][slot + 1] = get_texture(t, decl, host_signed, &w, &h, &d);
            const int smp = s->info.tex_sampler[slot];
            if (smp >= 0 && smp < 16) samplers[st][smp] = get_sampler(t);
            uint32_t signs = 0;
            for (int c = 0; c < 4; c++) signs |= ((host_signed && t.sign[c] == 1) ? 0 : t.sign[c]) << (c * 2);
            sys[st].tex_info[slot][0] = t.swizzle | (signs << 12);
            sys[st].tex_info[slot][1] = uint32_t(t.exp_adjust);
            const float bias = float(t.lod_bias) / 32.0f;
            memcpy(&sys[st].tex_info[slot][2], &bias, 4);
            sys[st].tex_size[slot][0] = float(w);
            sys[st].tex_size[slot][1] = float(h);
            sys[st].tex_size[slot][2] = float(d);
            (void)comps_signed;
        }
    }
    // float constants
    upload_cb(g_cb_float[0], regs + SHADER_CONSTANT_000_X, 4096);
    // pixel shader c0-c255 live in the upper half of the 512-entry constant file
    upload_cb(g_cb_float[1], regs + SHADER_CONSTANT_000_X + 256 * 4, 4096);
    upload_cb(g_cb_sys[0], &sys[0], sizeof(sys[0]));
    upload_cb(g_cb_sys[1], &sys[1], sizeof(sys[1]));

    if (g_capture_frame && g_frame == g_capture_frame) {
        const Scissor scd = scissor(regs);
        LOGI("CAP draw prim %u n %u idx %u mode %u vs %016llX ps %016llX rt %X ci %08X di %08X dc %08X blend %08X "
             "cmask %X vte %03X scale %g,%g,%g off %g,%g,%g wo %08X sc %d,%d-%d,%d sc_mode %08X clip %08X",
             prim, count, ii.indexed, uint32_t(mode), vs->hash, psh ? psh->hash : 0, rt_mask, regs[RB_COLOR_INFO],
             regs[RB_DEPTH_INFO], dc, regs[RB_BLENDCONTROL0], color_mask, vte, sx, sy, sz, ox, oy, oz,
             regs[PA_SC_WINDOW_OFFSET], scd.x0, scd.y0, scd.x1, scd.y1, regs[PA_SU_SC_MODE_CNTL], regs[PA_CL_CLIP_CNTL]);
        for (uint32_t slot = 0; slot < 96; slot++) {
            if (!(vs->info.vfetch_used[slot >> 5] & (1u << (slot & 31)))) continue;
            const VertexFetch f = decode_vertex_fetch(regs[SHADER_CONSTANT_FETCH_00_0 + slot * 2],
                                                      regs[SHADER_CONSTANT_FETCH_00_0 + slot * 2 + 1]);
            float v[24] = {};
            for (int k = 0; k < 24 && uint32_t(k * 4) < f.size; k++) {
                uint32_t raw;
                memcpy(&raw, gmem(f.address + k * 4), 4);
                v[k] = as_float(gpu_swap32(raw, f.endian));
            }
            LOGI("CAP   vf%u type %u addr %08X size %u endian %u: %g %g %g %g %g %g %g | %g %g %g %g %g %g %g | %g %g %g %g "
                 "%g %g %g",
                 slot, f.type, f.address, f.size, f.endian, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9],
                 v[10], v[11], v[12], v[13], v[14], v[15], v[16], v[17], v[18], v[19], v[20]);
            uint32_t x[18];
            for (int k = 0; k < 18; k++) memcpy(&x[k], &v[k], 4);
            LOGI("CAP   vf%u hex: %08X %08X %08X %08X %08X %08X %08X %08X %08X | %08X %08X %08X %08X %08X %08X %08X "
                 "%08X %08X",
                 slot, x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], x[8], x[9], x[10], x[11], x[12], x[13], x[14], x[15],
                 x[16], x[17]);
        }
        {
            // full vertex shader float constant file (c0-c255, host floats), for offline checks
            static uint32_t cap_draw = 0;
            char name[64];
            snprintf(name, sizeof(name), "vsc_%04u_%016llX.bin", cap_draw++, vs->hash);
            std::ofstream(g_cache_dir.parent_path() / "capture" / name, std::ios::binary)
                .write(reinterpret_cast<const char*>(regs + SHADER_CONSTANT_000_X), 4096);
            LOGI("CAP   constants -> %s (SQ_VS_CONST %08X SQ_PS_CONST %08X)", name, regs[0x2307], regs[0x2308]);
            {
                // raw vertex stream 95 (up to 256 KB) and 16-bit indices, for offline skinning checks
                const VertexFetch vf = decode_vertex_fetch(regs[SHADER_CONSTANT_FETCH_00_0 + 95 * 2],
                                                           regs[SHADER_CONSTANT_FETCH_00_0 + 95 * 2 + 1]);
                if (vf.address && vf.size) {
                    snprintf(name, sizeof(name), "vb_%04u.bin", cap_draw - 1);
                    std::ofstream(g_cache_dir.parent_path() / "capture" / name, std::ios::binary)
                        .write(reinterpret_cast<const char*>(gmem(vf.address)), std::min<uint32_t>(vf.size, 256u << 10));
                }
            }
            // where does the CPU keep this draw's c4 row (first bone)? search guest memory for it
            static int searches = 0;
            const uint32_t* c4 = regs + SHADER_CONSTANT_000_X + 16;
            if (searches < 3 && (c4[0] | c4[1] | c4[2] | c4[3]) && c4[3] != 0x3F800000 && c4[3]) {
                searches++;
                uint32_t want[4];
                for (int k = 0; k < 4; k++) want[k] = _byteswap_ulong(c4[k]);
                int hits = 0;
                auto scan = [&](uint32_t lo, uint32_t hi) {
                    for (uint32_t a = lo; a < hi && hits < 8;) {
                        uint32_t rb = 0, rs = 0;
                        bool committed = false;
                        if (!mem::query(a, &rb, &rs, &committed) || !rs) { a += 0x10000; continue; }
                        const uint32_t end = std::min<uint64_t>(uint64_t(rb) + rs, hi);
                        if (committed)
                            for (uint32_t p = std::max(a, rb) & ~3u; p + 16 <= end && hits < 8; p += 4)
                                if (!memcmp(mem::host(p), want, 16)) {
                                    LOGI("CAP   c4 row found at guest %08X, preceded by %08X %08X %08X %08X %08X %08X", p,
                                         mem::r32(p - 24), mem::r32(p - 20), mem::r32(p - 16), mem::r32(p - 12),
                                         mem::r32(p - 8), mem::r32(p - 4));
                                    hits++;
                                }
                        a = end > a ? end : a + 0x10000;
                    }
                };
                scan(0x40000000, 0x7F000000);
                scan(0xA0000000, 0xC0000000);
                // D3D keeps a shadow copy of all constants: find the c0 row in the heap too
                hits = 0;
                for (int k = 0; k < 4; k++) want[k] = _byteswap_ulong(regs[SHADER_CONSTANT_000_X + k]);
                LOGI("CAP   searching the heap for the c0 row (%08X %08X %08X %08X)", regs[SHADER_CONSTANT_000_X],
                     regs[SHADER_CONSTANT_000_X + 1], regs[SHADER_CONSTANT_000_X + 2], regs[SHADER_CONSTANT_000_X + 3]);
                scan(0x40000000, 0x48000000);
                LOGI("CAP   c4 row search (%08X %08X %08X %08X): %d hits", c4[0], c4[1], c4[2], c4[3], hits);
            }
        }
        if (psh) {
            const float* pc = reinterpret_cast<const float*>(regs + SHADER_CONSTANT_000_X) + 256 * 4;
            LOGI("CAP   ps c0 %g %g %g %g c1 %g %g %g %g", pc[0], pc[1], pc[2], pc[3], pc[4], pc[5], pc[6], pc[7]);
            for (uint32_t slot = 0; slot < 32; slot++) {
                if (!(psh->info.tex_used & (1u << slot))) continue;
                const uint32_t* d = regs + SHADER_CONSTANT_FETCH_00_0 + slot * 6;
                const TextureFetch t = decode_texture_fetch(d);
                LOGI("CAP   tf%u %08X %08X %08X %08X %08X %08X: %08X %ux%u fmt %u tiled %u endian %u swz %03X sign %u%u%u%u "
                     "mips %08X %u-%u packed %u",
                     slot, d[0], d[1], d[2], d[3], d[4], d[5], t.base_address, t.width, t.height, uint32_t(t.format),
                     t.tiled, uint32_t(t.endian), t.swizzle, t.sign[0], t.sign[1], t.sign[2], t.sign[3], t.mip_address,
                     t.mip_min_level, t.mip_max_level, t.packed_mips);
                // raw guest bytes of the base level, for offline decoding
                const Layout l = texture_layout(t);
                char name[128];
                snprintf(name, sizeof(name), "tex_%08X_f%u_%ux%u_p%u_e%u_t%u.bin", t.base_address, uint32_t(t.format),
                         t.width, t.height, l.pitch_blocks, uint32_t(t.endian), uint32_t(t.tiled));
                const auto path = g_cache_dir.parent_path() / "capture" / name;
                if (l.slice_bytes <= (4u << 20) && !std::filesystem::exists(path))
                    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(gmem(t.base_address)), l.slice_bytes);
            }
        }
        const float* c = reinterpret_cast<const float*>(regs + SHADER_CONSTANT_000_X);
        LOGI("CAP   c0 %g %g %g %g c1 %g %g %g %g c2 %g %g %g %g c3 %g %g %g %g", c[0], c[1], c[2], c[3], c[4], c[5],
             c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
        if (ii.indexed && !g_indices.empty())
            LOGI("CAP   indices (%s, endian %u, base %08X): %u %u %u %u %u %u, max %u; INDX_OFFSET %d MIN %u MAX %u",
                 ii.is32 ? "32" : "16", ii.endian, ii.base, g_indices[0], g_indices[1 % g_indices.size()],
                 g_indices[2 % g_indices.size()], g_indices[3 % g_indices.size()], g_indices[4 % g_indices.size()],
                 g_indices[5 % g_indices.size()], *std::max_element(g_indices.begin(), g_indices.end()),
                 int32_t(regs[VGT_INDX_OFFSET]), regs[VGT_MIN_VTX_INDX], regs[VGT_MAX_VTX_INDX]);
        LOGI("CAP   c10 %g %g %g %g c254 %g %g %g %g c255 %g %g %g %g", c[40], c[41], c[42], c[43], c[1016], c[1017],
             c[1018], c[1019], c[1020], c[1021], c[1022], c[1023]);
    }
    // ---- state ----
    g_ctx->OMSetRenderTargets(4, rtvs, dsv);
    const float bf[4] = {as_float(regs[RB_BLEND_RED]), as_float(regs[RB_BLEND_RED + 1]), as_float(regs[RB_BLEND_RED + 2]),
                         as_float(regs[RB_BLEND_RED + 3])};
    g_ctx->OMSetBlendState(get_blend(regs, rt_mask), bf, 0xFFFFFFFF);
    g_ctx->OMSetDepthStencilState(get_depth_state(regs, dsv != nullptr), regs[RB_STENCILREFMASK] & 0xFF);
    g_ctx->RSSetState(get_raster(regs, use_gs));
    const D3D11_VIEWPORT vp = {0, 0, float(hs(uint32_t(W))), float(hs(uint32_t(H))), 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    const Scissor sc = scissor(regs);
    const D3D11_RECT rect = {hs(sc.x0 << sf.sxl), hs(sc.y0 << sf.syl), hs(std::max(sc.x0, sc.x1) << sf.sxl),
                             hs(std::max(sc.y0, sc.y1) << sf.syl)};
    g_ctx->RSSetScissorRects(1, &rect);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->IASetPrimitiveTopology(topo);
    g_ctx->VSSetShader(vs->vs, nullptr, 0);
    g_ctx->GSSetShader(use_gs ? g_rect_gs : nullptr, nullptr, 0);
    g_ctx->PSSetShader(stages[1] ? debug_ps_override(psh) : nullptr, nullptr, 0);
    ID3D11Buffer* cbs0[2] = {g_cb_float[0], g_cb_sys[0]};
    ID3D11Buffer* cbs1[2] = {g_cb_float[1], g_cb_sys[1]};
    g_ctx->VSSetConstantBuffers(0, 2, cbs0);
    g_ctx->PSSetConstantBuffers(0, 2, cbs1);
    srvs[0][0] = g_vring.srv;
    g_ctx->VSSetShaderResources(0, 33, srvs[0]);
    g_ctx->PSSetShaderResources(0, 33, srvs[1]);
    g_ctx->VSSetSamplers(0, 16, samplers[0]);
    g_ctx->PSSetSamplers(0, 16, samplers[1]);
    const bool capture_stats = g_capture_frame && g_frame == g_capture_frame;
    ID3D11Query* stats_query = nullptr;
    if (capture_stats) {
        D3D11_QUERY_DESC qd = {D3D11_QUERY_PIPELINE_STATISTICS, 0};
        if (SUCCEEDED(g_dev->CreateQuery(&qd, &stats_query))) g_ctx->Begin(stats_query);
    }
    if (need_ib) {
        const uint32_t off = g_iring.write(g_indices.data(), uint32_t(g_indices.size() * 4), 4);
        if (off == ~0u) {
            g_stats.draws_skipped++, g_skip[6]++;
            return;
        }
        g_ctx->IASetIndexBuffer(g_iring.buf, DXGI_FORMAT_R32_UINT, off);
        g_ctx->DrawIndexed(uint32_t(g_indices.size()), 0, 0);
    } else {
        g_ctx->Draw(count, 0);
    }
    if (stats_query) {
        g_ctx->End(stats_query);
        D3D11_QUERY_DATA_PIPELINE_STATISTICS ps = {};
        while (g_ctx->GetData(stats_query, &ps, sizeof(ps), 0) == S_FALSE) {
        }
        LOGI("CAP   stats: IA verts %llu prims %llu, VS %llu, clip in %llu out %llu, PS %llu", ps.IAVertices,
             ps.IAPrimitives, ps.VSInvocations, ps.CInvocations, ps.CPrimitives, ps.PSInvocations);
        stats_query->Release();
        static int so_done = 0;
        if (ps.CInvocations && !ps.CPrimitives && so_done < 2 && !use_gs && !vs->code.empty()) {
            // replay the draw with stream output of the vertex shader's SV_Position
            so_done++;
            const D3D11_SO_DECLARATION_ENTRY decl[] = {{0, "SV_Position", 0, 0, 4, 0}, {0, "TEXCOORD", 0, 0, 4, 0}};
            const UINT stride = 32;
            ID3D11GeometryShader* so_gs = nullptr;
            g_dev->CreateGeometryShaderWithStreamOutput(vs->code.data(), vs->code.size(), decl, 2, &stride, 1,
                                                        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &so_gs);
            D3D11_BUFFER_DESC bd = {};
            bd.ByteWidth = 32 * 64;
            bd.BindFlags = D3D11_BIND_STREAM_OUTPUT;
            ID3D11Buffer *so_buf = nullptr, *so_read = nullptr;
            g_dev->CreateBuffer(&bd, nullptr, &so_buf);
            bd.BindFlags = 0;
            bd.Usage = D3D11_USAGE_STAGING;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            g_dev->CreateBuffer(&bd, nullptr, &so_read);
            if (so_gs && so_buf && so_read) {
                const UINT zero = 0;
                g_ctx->GSSetShader(so_gs, nullptr, 0);
                g_ctx->SOSetTargets(1, &so_buf, &zero);
                g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
                g_ctx->DrawIndexed(std::min<uint32_t>(uint32_t(g_indices.size()), 64), 0, 0);
                ID3D11Buffer* none = nullptr;
                g_ctx->SOSetTargets(1, &none, &zero);
                g_ctx->GSSetShader(nullptr, nullptr, 0);
                g_ctx->IASetPrimitiveTopology(topo);
                g_ctx->CopyResource(so_read, so_buf);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(g_ctx->Map(so_read, 0, D3D11_MAP_READ, 0, &m))) {
                    const float* v = static_cast<const float*>(m.pData);
                    for (int k = 0; k < 4; k++)
                        LOGI("CAP   SO vertex %d (index %u): pos %g %g %g %g  t0 %g %g %g %g", k, g_indices[k], v[k * 8],
                             v[k * 8 + 1], v[k * 8 + 2], v[k * 8 + 3], v[k * 8 + 4], v[k * 8 + 5], v[k * 8 + 6], v[k * 8 + 7]);
                    g_ctx->Unmap(so_read, 0);
                }
                LOGI("CAP   SO sys: ndc scale %g %g %g offset %g %g %g vte %X base %d vf95 off %u endian %u size %u",
                     sys[0].ndc_scale[0], sys[0].ndc_scale[1], sys[0].ndc_scale[2], sys[0].ndc_offset[0],
                     sys[0].ndc_offset[1], sys[0].ndc_offset[2], sys[0].vte_flags, sys[0].base_index,
                     sys[0].vfetch[95][0], sys[0].vfetch[95][1], sys[0].vfetch[95][2]);
            }
            release(so_gs);
            release(so_buf);
            release(so_read);
        }
    }
    g_ctx->GSSetShader(nullptr, nullptr, 0);
    if (g_capture_frame && g_frame == g_capture_frame && rt_mask) {
        const uint32_t info = regs[RB_COLOR_INFO];
        char label[64];
        snprintf(label, sizeof(label), "draw_rt%03X_prim%u_n%u", info & 0xFFF, prim, count);
        ID3D11RenderTargetView* none[4] = {};
        g_ctx->OMSetRenderTargets(4, none, nullptr);
        capture_rt(get_rt(info & 0xFFF, pitch, (info >> 16) & 0xF, false), label);
    }
    // unbind render targets so they can be copied by resolves
    ID3D11RenderTargetView* none[4] = {};
    g_ctx->OMSetRenderTargets(4, none, nullptr);
    g_stats.draws_submitted++;
}

// Development aid: creating build\cmakein\capture.now captures the next frame (see SWSBR_CAPTURE).
void poll_capture_trigger() {
    if (g_frame % 30) return;
    const std::filesystem::path flag = g_cache_dir.parent_path() / "capture.now";
    std::error_code ec;
    if (!std::filesystem::exists(flag, ec)) return;
    std::filesystem::remove(flag, ec);
    std::filesystem::create_directories(g_cache_dir.parent_path() / "capture", ec);
    g_capture_frame = g_frame + 2;
    g_capture_seq = 0;
    LOGI("Renderer: capturing frame %llu", g_capture_frame);
}

void swap(uint32_t frontbuffer_phys, const uint32_t* fetch) {
    if (!g_ready) return;
    std::lock_guard lk(g_lock);
    ProfScope prof(3);
    TextureFetch t = decode_texture_fetch(fetch);
    // VdSwap's fetch constant and front buffer pointer hold CPU addresses (E0 view, offset by 4 KB from physical)
    if (!t.base_address) t.base_address = frontbuffer_phys;
    if (t.base_address >= 0x20000000) t.base_address = mem::to_physical(t.base_address);
    t.base_address &= 0x1FFFF000;
    if (log_once(0x5000000000ull ^ hash64(fetch, 24, frontbuffer_phys)))
        LOGI("Swap: front buffer %08X %ux%u format %u tiled %u endian %u swizzle %03X pitch %u", t.base_address, t.width,
             t.height, uint32_t(t.format), t.tiled, uint32_t(t.endian), t.swizzle, t.pitch);
    static uint64_t last_log = 0;
    if (GetTickCount64() - last_log > 4000) {
        last_log = GetTickCount64();
        LOGI("Renderer: frame %llu, %llu draws, skipped %llu (mode %llu shader %llu pitch %llu target %llu prim %llu), %llu resolves, "
             "%llu shaders (%llu failed), %llu texture uploads (%llu with mips)",
             g_frame, g_stats.draws_submitted, g_stats.draws_skipped, g_skip[0], g_skip[1], g_skip[2], g_skip[3], g_skip[4],
             g_stats.resolves, g_stats.shaders, g_stats.shader_failures, g_stats.textures, g_stats.mipped_textures);
        LOGI("Renderer time: draw %.0f ms (%llu), texture upload path %.0f ms (%llu), resolve %.0f ms, swap %.0f ms, "
             "%u resolve targets created, ring uploads %.0f MB in %.0f ms",
             g_prof[0], g_prof_count[0], g_prof[1], g_prof_count[1], g_prof[2], g_prof[3], g_rtarget_creates,
             double(g_ring_bytes) / 1048576.0, g_ring_ms);
        g_ring_bytes = 0, g_ring_ms = 0;
        for (double& v : g_prof) v = 0;
        for (auto& v : g_prof_count) v = 0;
        g_rtarget_creates = 0;
    }
    {
        int32_t dx, dy;
        ResolveTarget* rt = t.tiled ? find_resolve_target(t.base_address, align_up(t.pitch ? t.pitch : t.width, 32),
                                                           format_class(t.format), &dx, &dy)
                                    : nullptr;
        if (rt && !dx && !dy && g_blit_ps) {
            const uint32_t fw = hs(t.width), fh = hs(t.height);
            if (!g_front_tex || g_front_w != fw || g_front_h != fh || !g_front_rtv) {
                release(g_front_rtv);
                release(g_front_srv);
                release(g_front_tex);
                D3D11_TEXTURE2D_DESC td = {};
                td.Width = fw;
                td.Height = fh;
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                if (SUCCEEDED(g_dev->CreateTexture2D(&td, nullptr, &g_front_tex))) {
                    g_dev->CreateShaderResourceView(g_front_tex, nullptr, &g_front_srv);
                    g_dev->CreateRenderTargetView(g_front_tex, nullptr, &g_front_rtv);
                }
                g_front_w = fw;
                g_front_h = fh;
            }
            if (g_front_rtv) {
                BlitConstants c = {};
                c.scale = 1.0f;
                c.swizzle = int32_t(t.swizzle & 0x1FF) | (5 << 9);  // opaque
                const D3D11_RECT r = {0, 0, int32_t(fw), int32_t(fh)};
                run_blit(g_front_rtv, fw, fh, rt->srv, nullptr, c, r);
            }
            g_frame++;
            g_resolved_ranges.clear();
            poll_capture_trigger();
            return;
        }
    }
    t.type = 2;
    if (t.width > 1 && t.height > 1 && t.width <= 4096 && t.height <= 4096) {
        const Layout l = texture_layout(t);
        const HostFormat hf = host_format(t.format, false);
        std::vector<uint8_t> swapped(l.slice_bytes);
        const uint32_t* s32 = reinterpret_cast<const uint32_t*>(gmem(t.base_address));
        uint32_t* d32 = reinterpret_cast<uint32_t*>(swapped.data());
        for (uint32_t i = 0; i < l.slice_bytes / 4; i++) d32[i] = gpu_swap32(s32[i], uint32_t(t.endian));
        std::vector<uint8_t> px;
        untile(swapped.data(), l, hf, px);
        // apply the fetch swizzle on the CPU so the presenter can sample RGBA directly
        if (hf.fmt == DXGI_FORMAT_R8G8B8A8_UNORM && (hf.conv == kDirect || hf.conv != kZero)) {
            for (size_t i = 0; i + 4 <= px.size(); i += 4) {
                const uint8_t c[6] = {px[i], px[i + 1], px[i + 2], px[i + 3], 0, 255};
                for (int k = 0; k < 4; k++) px[i + k] = c[std::min<uint32_t>((t.swizzle >> (k * 3)) & 7, 5)];
                px[i + 3] = 255;
            }
        }
        if (!g_front_tex || g_front_w != t.width || g_front_h != t.height) {
            release(g_front_srv);
            release(g_front_tex);
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = t.width;
            td.Height = t.height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = hf.fmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            release(g_front_rtv);
            if (SUCCEEDED(g_dev->CreateTexture2D(&td, nullptr, &g_front_tex)))
                g_dev->CreateShaderResourceView(g_front_tex, nullptr, &g_front_srv);
            g_front_w = t.width;
            g_front_h = t.height;
        }
        if (g_front_tex) g_ctx->UpdateSubresource(g_front_tex, 0, nullptr, px.data(), l.blocks_w * hf.host_bpb, 0);
    }
    g_frame++;
    g_resolved_ranges.clear();
    poll_capture_trigger();
}

ID3D11ShaderResourceView* frontbuffer(uint32_t* w, uint32_t* h) {
    *w = g_front_w;
    *h = g_front_h;
    return g_front_srv;
}

Stats stats() { return g_stats; }

}  // namespace gpu::render
