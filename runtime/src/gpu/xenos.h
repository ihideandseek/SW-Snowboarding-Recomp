// Xenos (Xbox 360 GPU) register indices, enums and memory layout helpers used by the renderer.
// Register numbers, bit layouts and the tiled address function follow the public documentation in the
// Xenia project (BSD-3-Clause, https://github.com/xenia-project/xenia), see src/xenia/gpu/registers.h,
// xenos.h and texture_address.h there.
#pragma once
#include <cstdint>
#include <cstring>
#include <intrin.h>

namespace gpu::xe {

// ---- registers --------------------------------------------------------------------------------------
enum : uint32_t {
    RB_SURFACE_INFO = 0x2000,
    RB_COLOR_INFO = 0x2001,
    RB_DEPTH_INFO = 0x2002,
    RB_COLOR1_INFO = 0x2003,
    RB_COLOR2_INFO = 0x2004,
    RB_COLOR3_INFO = 0x2005,
    PA_SC_SCREEN_SCISSOR_TL = 0x200E,
    PA_SC_SCREEN_SCISSOR_BR = 0x200F,
    PA_SC_WINDOW_OFFSET = 0x2080,
    PA_SC_WINDOW_SCISSOR_TL = 0x2081,
    PA_SC_WINDOW_SCISSOR_BR = 0x2082,
    VGT_MAX_VTX_INDX = 0x2100,
    VGT_MIN_VTX_INDX = 0x2101,
    VGT_INDX_OFFSET = 0x2102,
    VGT_MULTI_PRIM_IB_RESET_INDX = 0x2103,
    RB_COLOR_MASK = 0x2104,
    RB_BLEND_RED = 0x2105,
    RB_STENCILREFMASK_BF = 0x210C,
    RB_STENCILREFMASK = 0x210D,
    RB_ALPHA_REF = 0x210E,
    PA_CL_VPORT_XSCALE = 0x210F,
    PA_CL_VPORT_XOFFSET = 0x2110,
    PA_CL_VPORT_YSCALE = 0x2111,
    PA_CL_VPORT_YOFFSET = 0x2112,
    PA_CL_VPORT_ZSCALE = 0x2113,
    PA_CL_VPORT_ZOFFSET = 0x2114,
    SQ_PROGRAM_CNTL = 0x2180,
    SQ_CONTEXT_MISC = 0x2181,
    SQ_INTERPOLATOR_CNTL = 0x2182,
    VGT_DMA_BASE = 0x21FA,
    VGT_DMA_SIZE = 0x21FB,
    VGT_DRAW_INITIATOR = 0x21FC,
    RB_DEPTHCONTROL = 0x2200,
    RB_BLENDCONTROL0 = 0x2201,
    RB_COLORCONTROL = 0x2202,
    PA_CL_CLIP_CNTL = 0x2204,
    PA_SU_SC_MODE_CNTL = 0x2205,
    PA_CL_VTE_CNTL = 0x2206,
    RB_MODECONTROL = 0x2208,
    RB_BLENDCONTROL1 = 0x2209,
    PA_SU_POINT_SIZE = 0x2280,
    PA_SU_POINT_MINMAX = 0x2281,
    PA_SC_VIZ_QUERY = 0x2293,
    PA_SC_AA_CONFIG = 0x2301,
    PA_SU_VTX_CNTL = 0x2302,
    PA_SC_AA_MASK = 0x2312,
    RB_COPY_CONTROL = 0x2318,
    RB_COPY_DEST_BASE = 0x2319,
    RB_COPY_DEST_PITCH = 0x231A,
    RB_COPY_DEST_INFO = 0x231B,
    RB_DEPTH_CLEAR = 0x231D,
    RB_COLOR_CLEAR = 0x231E,
    RB_COLOR_CLEAR_LO = 0x231F,
    PA_SU_POLY_OFFSET_FRONT_SCALE = 0x2380,
    PA_SU_POLY_OFFSET_FRONT_OFFSET = 0x2381,
    // constant files
    SHADER_CONSTANT_000_X = 0x4000,  // 512 float4: vertex shader c0-c255, pixel shader c256-c511
    SHADER_CONSTANT_FETCH_00_0 = 0x4800,  // 32 texture fetch constants of 6 dwords (= 96 vertex fetch of 2)
    SHADER_CONSTANT_BOOL_000_031 = 0x4900,  // 8 dwords: VS b0-b127, PS b128-b255
    SHADER_CONSTANT_LOOP_00 = 0x4908,  // 32 dwords: VS i0-i15... (loop constants, VS 0-31 / PS 32-63 overall)
};

inline float as_float(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

// ---- enums ------------------------------------------------------------------------------------------
enum class PrimitiveType : uint32_t {
    None = 0, PointList = 1, LineList = 2, LineStrip = 3, TriangleList = 4, TriangleFan = 5, TriangleStrip = 6,
    TriangleWithWFlags = 7, RectangleList = 8, LineLoop = 12, QuadList = 13, QuadStrip = 14, Polygon = 15,
};
enum class SourceSelect : uint32_t { DMA = 0, Immediate = 1, AutoIndex = 2 };
enum class Endian : uint32_t { None = 0, k8in16 = 1, k8in32 = 2, k16in32 = 3 };
enum class MsaaSamples : uint32_t { k1X = 0, k2X = 1, k4X = 2 };
enum class ColorRTFormat : uint32_t {
    k8888 = 0, k8888_GAMMA = 1, k2_10_10_10 = 2, k2_10_10_10_FLOAT = 3, k16_16 = 4, k16_16_16_16 = 5,
    k16_16_FLOAT = 6, k16_16_16_16_FLOAT = 7, k2_10_10_10_AS_10_10_10_10 = 10, k2_10_10_10_FLOAT_AS_16_16_16_16 = 12,
    k32_FLOAT = 14, k32_32_FLOAT = 15,
};
enum class DepthRTFormat : uint32_t { D24S8 = 0, D24FS8 = 1 };
enum class TextureFormat : uint32_t {
    k1_REVERSE = 0, k1 = 1, k8 = 2, k1_5_5_5 = 3, k5_6_5 = 4, k6_5_5 = 5, k8_8_8_8 = 6, k2_10_10_10 = 7, k8_A = 8,
    k8_B = 9, k8_8 = 10, kCr_Y1_Cb_Y0_REP = 11, kY1_Cr_Y0_Cb_REP = 12, k16_16_EDRAM = 13, k8_8_8_8_A = 14,
    k4_4_4_4 = 15, k10_11_11 = 16, k11_11_10 = 17, kDXT1 = 18, kDXT2_3 = 19, kDXT4_5 = 20,
    k16_16_16_16_EDRAM = 21, k24_8 = 22, k24_8_FLOAT = 23, k16 = 24, k16_16 = 25, k16_16_16_16 = 26,
    k16_EXPAND = 27, k16_16_EXPAND = 28, k16_16_16_16_EXPAND = 29, k16_FLOAT = 30, k16_16_FLOAT = 31,
    k16_16_16_16_FLOAT = 32, k32 = 33, k32_32 = 34, k32_32_32_32 = 35, k32_FLOAT = 36, k32_32_FLOAT = 37,
    k32_32_32_32_FLOAT = 38, k32_AS_8 = 39, k32_AS_8_8 = 40, k16_MPEG = 41, k16_16_MPEG = 42,
    k8_INTERLACED = 43, k32_AS_8_INTERLACED = 44, k32_AS_8_8_INTERLACED = 45, k16_INTERLACED = 46,
    k16_MPEG_INTERLACED = 47, k16_16_MPEG_INTERLACED = 48, kDXN = 49, k8_8_8_8_AS_16_16_16_16 = 50,
    kDXT1_AS_16_16_16_16 = 51, kDXT2_3_AS_16_16_16_16 = 52, kDXT4_5_AS_16_16_16_16 = 53,
    k2_10_10_10_AS_16_16_16_16 = 54, k10_11_11_AS_16_16_16_16 = 55, k11_11_10_AS_16_16_16_16 = 56,
    k32_32_32_FLOAT = 57, kDXT3A = 58, kDXT5A = 59, kCTX1 = 60, kDXT3A_AS_1_1_1_1 = 61,
    k8_8_8_8_GAMMA_EDRAM = 62, k2_10_10_10_FLOAT_EDRAM = 63,
};
enum class VertexFormat : uint32_t {
    Undefined = 0, k8_8_8_8 = 6, k2_10_10_10 = 7, k10_11_11 = 16, k11_11_10 = 17, k16_16 = 25,
    k16_16_16_16 = 26, k16_16_FLOAT = 31, k16_16_16_16_FLOAT = 32, k32 = 33, k32_32 = 34, k32_32_32_32 = 35,
    k32_FLOAT = 36, k32_32_FLOAT = 37, k32_32_32_32_FLOAT = 38, k32_32_32_FLOAT = 57,
};
enum class EdramMode : uint32_t { NoOperation = 0, ColorDepth = 4, DepthOnly = 5, Copy = 6 };
enum class CompareFunction : uint32_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class DataDimension : uint32_t { k1D = 0, k2DOrStacked = 1, k3D = 2, kCube = 3 };
enum class ClampMode : uint32_t {
    Repeat = 0, MirroredRepeat = 1, ClampToEdge = 2, MirrorClampToEdge = 3, ClampToHalfway = 4,
    MirrorClampToHalfway = 5, ClampToBorder = 6, MirrorClampToBorder = 7,
};
enum class TextureFilter : uint32_t { Point = 0, Linear = 1, BaseMap = 2, UseFetchConst = 3 };

// ---- fetch constants ---------------------------------------------------------------------------------
struct VertexFetch {
    uint32_t type, address /* bytes */, endian, size /* bytes */;
};
inline VertexFetch decode_vertex_fetch(uint32_t d0, uint32_t d1) {
    return {d0 & 3, d0 & ~3u, d1 & 3, (d1 >> 2 & 0xFFFFFF) * 4};
}

struct TextureFetch {
    uint32_t type;
    uint32_t sign[4];
    ClampMode clamp[3];
    uint32_t pitch;  // texels, >>5 encoded
    bool tiled;
    TextureFormat format;
    Endian endian;
    bool stacked;
    uint32_t base_address;  // bytes
    uint32_t width, height, depth;  // full size
    uint32_t num_format;   // 0 = fraction, 1 = integer
    uint32_t swizzle;      // 3 bits per component: 0-3 = xyzw, 4 = 0, 5 = 1
    int32_t exp_adjust;
    TextureFilter mag_filter, min_filter, mip_filter;
    uint32_t aniso;
    uint32_t mip_min_level, mip_max_level;
    int32_t lod_bias;  // 5 fractional bits
    uint32_t border_color;
    DataDimension dimension;
    bool packed_mips;
    uint32_t mip_address;  // bytes
};

inline TextureFetch decode_texture_fetch(const uint32_t* d) {
    TextureFetch t{};
    t.type = d[0] & 3;
    for (int i = 0; i < 4; i++) t.sign[i] = (d[0] >> (2 + i * 2)) & 3;
    for (int i = 0; i < 3; i++) t.clamp[i] = ClampMode((d[0] >> (10 + i * 3)) & 7);
    t.pitch = ((d[0] >> 22) & 0x1FF) << 5;
    t.tiled = (d[0] >> 31) & 1;
    t.format = TextureFormat(d[1] & 0x3F);
    t.endian = Endian((d[1] >> 6) & 3);
    t.stacked = (d[1] >> 10) & 1;
    t.base_address = d[1] & 0xFFFFF000;
    t.dimension = DataDimension((d[5] >> 9) & 3);
    switch (t.dimension) {
        case DataDimension::k1D:
            t.width = (d[2] & 0xFFFFFF) + 1, t.height = 1, t.depth = 1;
            break;
        case DataDimension::k3D:
            t.width = (d[2] & 0x7FF) + 1, t.height = ((d[2] >> 11) & 0x7FF) + 1, t.depth = ((d[2] >> 22) & 0x3FF) + 1;
            break;
        default:
            t.width = (d[2] & 0x1FFF) + 1, t.height = ((d[2] >> 13) & 0x1FFF) + 1, t.depth = ((d[2] >> 26) & 0x3F) + 1;
            break;
    }
    t.num_format = d[3] & 1;
    t.swizzle = (d[3] >> 1) & 0xFFF;
    t.exp_adjust = int32_t(d[3] << 13) >> 26;
    t.mag_filter = TextureFilter((d[3] >> 19) & 3);
    t.min_filter = TextureFilter((d[3] >> 21) & 3);
    t.mip_filter = TextureFilter((d[3] >> 23) & 3);
    t.aniso = (d[3] >> 25) & 7;
    t.mip_min_level = (d[4] >> 2) & 0xF;
    t.mip_max_level = (d[4] >> 6) & 0xF;
    t.lod_bias = int32_t(d[4] << 10) >> 22;
    t.border_color = d[5] & 3;
    t.packed_mips = (d[5] >> 11) & 1;
    t.mip_address = d[5] & 0xFFFFF000;
    return t;
}

// ---- texture formats ---------------------------------------------------------------------------------
struct FormatInfo {
    uint32_t block_w, block_h, bytes_per_block;
};
inline FormatInfo format_info(TextureFormat f) {
    switch (f) {
        case TextureFormat::k1_REVERSE: case TextureFormat::k1: return {8, 1, 1};
        case TextureFormat::k8: case TextureFormat::k8_A: case TextureFormat::k8_B: case TextureFormat::k8_INTERLACED:
            return {1, 1, 1};
        case TextureFormat::k1_5_5_5: case TextureFormat::k5_6_5: case TextureFormat::k6_5_5: case TextureFormat::k8_8:
        case TextureFormat::k4_4_4_4: case TextureFormat::k16: case TextureFormat::k16_EXPAND:
        case TextureFormat::k16_FLOAT: case TextureFormat::k16_MPEG: case TextureFormat::k16_INTERLACED:
        case TextureFormat::k16_MPEG_INTERLACED:
            return {1, 1, 2};
        case TextureFormat::kCr_Y1_Cb_Y0_REP: case TextureFormat::kY1_Cr_Y0_Cb_REP: return {2, 1, 4};
        case TextureFormat::kDXT1: case TextureFormat::kDXT1_AS_16_16_16_16: case TextureFormat::kDXT3A:
        case TextureFormat::kDXT5A: case TextureFormat::kCTX1: case TextureFormat::kDXT3A_AS_1_1_1_1:
            return {4, 4, 8};
        case TextureFormat::kDXT2_3: case TextureFormat::kDXT4_5: case TextureFormat::kDXN:
        case TextureFormat::kDXT2_3_AS_16_16_16_16: case TextureFormat::kDXT4_5_AS_16_16_16_16:
            return {4, 4, 16};
        case TextureFormat::k16_16_16_16: case TextureFormat::k16_16_16_16_EXPAND:
        case TextureFormat::k16_16_16_16_FLOAT: case TextureFormat::k32_32: case TextureFormat::k32_32_FLOAT:
        case TextureFormat::k16_16_16_16_EDRAM:
            return {1, 1, 8};
        case TextureFormat::k32_32_32_32: case TextureFormat::k32_32_32_32_FLOAT: return {1, 1, 16};
        case TextureFormat::k32_32_32_FLOAT: return {1, 1, 12};
        default: return {1, 1, 4};
    }
}

// ---- tiled addressing --------------------------------------------------------------------------------
// Byte offset of block (x, y) in a tiled 2D surface whose pitch (in blocks) is aligned to 32.
inline int32_t tiled_offset_2d(int32_t x, int32_t y, uint32_t pitch_aligned, uint32_t bpb_log2) {
    const int32_t outer = ((y >> 5) * int32_t(pitch_aligned >> 5) + (x >> 5)) << 6;
    const int32_t inner = (((y >> 1) & 7) << 3) | (x & 7);
    const int32_t oib = (outer | inner) << bpb_log2;
    const uint32_t bank = (y >> 4) & 1;
    const uint32_t pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
    return int32_t((uint32_t(y & 1) << 4) | (pipe << 6) | (bank << 11)) | (oib & 0xF) | (((oib >> 4) & 1) << 5) |
           (((oib >> 5) & 7) << 8) | ((oib >> 8) << 12);
}

inline uint32_t log2_floor(uint32_t v) {
    unsigned long i;
    return _BitScanReverse(&i, v) ? i : 0;
}

}  // namespace gpu::xe
