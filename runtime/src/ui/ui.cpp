#include "ui.h"
#include "../config.h"
#include "../gpu/gpu.h"
#include "../gpu/renderer.h"
#include "../log.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <Xinput.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

// Hybrid-graphics laptops: ask the NVIDIA and AMD drivers for the discrete GPU.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace kernel {
void audio_set_volume(float v);
void request_exit(uint32_t code);
}  // namespace kernel

namespace ui {
namespace {

HWND g_hwnd = nullptr;
ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain1* g_swap = nullptr;
// The GPU thread shares the immediate context; a blocking Present would hold the device lock for a whole vblank.
// The waitable swap chain lets the UI thread wait for the next frame slot before touching the device.
HANDLE g_frame_wait = nullptr;
constexpr UINT kSwapFlags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
ID3D11RenderTargetView* g_rtv = nullptr;
ID3D11VertexShader* g_vs = nullptr;
ID3D11PixelShader* g_ps = nullptr;
ID3D11PixelShader* g_ps_img = nullptr;
ID3D11InputLayout* g_layout = nullptr;
ID3D11Buffer* g_vb = nullptr;
ID3D11Buffer* g_cb = nullptr;
ID3D11ShaderResourceView* g_font_srv = nullptr;
ID3D11SamplerState* g_sampler = nullptr;
ID3D11BlendState* g_blend = nullptr;
ID3D11RasterizerState* g_raster = nullptr;
int g_width = 1280, g_height = 720;
std::atomic<bool> g_overlay{false};
std::atomic<bool> g_focused{true};
bool g_running = true;
RECT g_windowed_rect = {};

// ---- font atlas -------------------------------------------------------------------------------
constexpr int kAtlasW = 512, kAtlasH = 512;
struct Glyph {
    float u0, v0, u1, v1;
    int w, h, advance;
};
Glyph g_glyphs[2][96];  // [0] regular, [1] large
int g_line_h[2];

bool build_font() {
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = kAtlasW;
    bi.bmiHeader.biHeight = -kAtlasH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(dc, bmp);
    memset(bits, 0, kAtlasW * kAtlasH * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    int x = 4, y = 4, row_h = 0;
    const int sizes[2] = {20, 34};
    for (int f = 0; f < 2; f++) {
        HFONT font = CreateFontW(-sizes[f], 0, 0, 0, f ? FW_BOLD : FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        SelectObject(dc, font);
        TEXTMETRICW tm;
        GetTextMetricsW(dc, &tm);
        g_line_h[f] = tm.tmHeight;
        for (int c = 32; c < 128; c++) {
            wchar_t ch = wchar_t(c);
            SIZE sz;
            GetTextExtentPoint32W(dc, &ch, 1, &sz);
            if (x + sz.cx + 4 > kAtlasW) {
                x = 4;
                y += row_h + 4;
                row_h = 0;
            }
            TextOutW(dc, x, y, &ch, 1);
            g_glyphs[f][c - 32] = {float(x) / kAtlasW, float(y) / kAtlasH, float(x + sz.cx) / kAtlasW,
                                   float(y + sz.cy) / kAtlasH, sz.cx, sz.cy, sz.cx};
            x += sz.cx + 4;
            row_h = std::max<int>(row_h, sz.cy);
        }
        x = 4;
        y += row_h + 8;
        row_h = 0;
        DeleteObject(font);
    }
    GdiFlush();
    std::vector<uint8_t> alpha(kAtlasW * kAtlasH);
    const uint8_t* px = static_cast<const uint8_t*>(bits);
    for (int i = 0; i < kAtlasW * kAtlasH; i++) alpha[i] = px[i * 4 + 1];
    // solid white texel block at the very top-left for untextured quads
    for (int yy = 0; yy < 3; yy++)
        for (int xx = 0; xx < 3; xx++) alpha[yy * kAtlasW + xx] = 255;
    DeleteObject(bmp);
    DeleteDC(dc);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = kAtlasW;
    td.Height = kAtlasH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {alpha.data(), kAtlasW, 0};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&td, &sd, &tex))) return false;
    g_dev->CreateShaderResourceView(tex, nullptr, &g_font_srv);
    tex->Release();
    return true;
}

// ---- 2D batch -------------------------------------------------------------------------------
struct Vertex {
    float x, y, u, v;
    uint32_t color;
};
std::vector<Vertex> g_verts;
size_t g_ui_start = 0;  // vertices before this index belong to the game image (brightness applies)
constexpr float kWhiteU = 1.0f / kAtlasW, kWhiteV = 1.0f / kAtlasH;

uint32_t rgba(int r, int g, int b, int a = 255) { return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24); }

void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c0, uint32_t c1 = 0) {
    if (!c1) c1 = c0;
    g_verts.push_back({x0, y0, u0, v0, c0});
    g_verts.push_back({x1, y0, u1, v0, c0});
    g_verts.push_back({x0, y1, u0, v1, c1});
    g_verts.push_back({x1, y0, u1, v0, c0});
    g_verts.push_back({x1, y1, u1, v1, c1});
    g_verts.push_back({x0, y1, u0, v1, c1});
}
void rect(float x, float y, float w, float h, uint32_t c, uint32_t c_bottom = 0) {
    quad(x, y, x + w, y + h, kWhiteU, kWhiteV, kWhiteU, kWhiteV, c, c_bottom);
}
void frame(float x, float y, float w, float h, uint32_t c, float t = 1.0f) {
    rect(x, y, w, t, c);
    rect(x, y + h - t, w, t, c);
    rect(x, y, t, h, c);
    rect(x + w - t, y, t, h, c);
}
float text_width(const std::string& s, int font = 0) {
    float w = 0;
    for (unsigned char c : s)
        if (c >= 32 && c < 128) w += float(g_glyphs[font][c - 32].advance);
    return w;
}
void text(float x, float y, const std::string& s, uint32_t color, int font = 0) {
    for (unsigned char c : s) {
        if (c < 32 || c >= 128) continue;
        const Glyph& g = g_glyphs[font][c - 32];
        quad(x, y, x + float(g.w), y + float(g.h), g.u0, g.v0, g.u1, g.v1, color);
        x += float(g.advance);
    }
}

// ---- device -----------------------------------------------------------------------------------
const char* kShader = R"(
cbuffer C : register(b0) { float2 inv_size; float brightness; float pad; };
Texture2D font : register(t0);
SamplerState samp : register(s0);
struct V { float2 pos : POSITION; float2 uv : TEXCOORD; float4 col : COLOR; };
struct P { float4 pos : SV_Position; float2 uv : TEXCOORD; float4 col : COLOR; };
P vs(V v) {
    P p;
    p.pos = float4(v.pos * inv_size * float2(2, -2) + float2(-1, 1), 0, 1);
    p.uv = v.uv;
    p.col = v.col;
    return p;
}
float4 ps(P p) : SV_Target {
    float a = font.Sample(samp, p.uv).r;
    return float4(saturate(p.col.rgb * brightness), p.col.a * a);
}
Texture2D img : register(t1);
float4 ps_img(P p) : SV_Target {
    return float4(saturate(img.Sample(samp, p.uv).rgb * brightness), 1.0);
}
)";

void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

bool init_d3d() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    // prefer the high-performance GPU (the discrete one on hybrid laptops); fall back to the default adapter
    IDXGIFactory6* f6 = nullptr;
    IDXGIAdapter1* preferred = nullptr;
    // SWSBR_DEFAULT_GPU=1 keeps Windows' default adapter (for comparisons, or Remote Desktop sessions)
    if (!GetEnvironmentVariableW(L"SWSBR_DEFAULT_GPU", nullptr, 0) &&
        SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory6), (void**)&f6))) {
        f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1), (void**)&preferred);
        f6->Release();
    }
    HRESULT created = E_FAIL;
    if (preferred) {
        created = D3D11CreateDevice(preferred, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &g_dev,
                                    nullptr, &g_ctx);
        preferred->Release();
    }
    if (FAILED(created) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
        return false;
    IDXGIDevice* dxdev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    dxdev->GetAdapter(&adapter);
    {
        DXGI_ADAPTER_DESC ad = {};
        adapter->GetDesc(&ad);
        LOGI("Display: GPU %ls (%llu MB)", ad.Description, uint64_t(ad.DedicatedVideoMemory >> 20));
    }
    adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = g_width;
    sd.Height = g_height;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = kSwapFlags;
    HRESULT hr = factory->CreateSwapChainForHwnd(g_dev, g_hwnd, &sd, nullptr, nullptr, &g_swap);
    factory->MakeWindowAssociation(g_hwnd, DXGI_MWA_NO_ALT_ENTER);
    factory->Release();
    adapter->Release();
    dxdev->Release();
    if (FAILED(hr)) return false;
    IDXGISwapChain2* sc2 = nullptr;
    if (SUCCEEDED(g_swap->QueryInterface(__uuidof(IDXGISwapChain2), (void**)&sc2))) {
        sc2->SetMaximumFrameLatency(1);
        g_frame_wait = sc2->GetFrameLatencyWaitableObject();
        sc2->Release();
    }
    create_rtv();

    ID3DBlob *vsb = nullptr, *psb = nullptr, *pib = nullptr, *err = nullptr;
    if (FAILED(D3DCompile(kShader, strlen(kShader), "ui", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err)) ||
        FAILED(D3DCompile(kShader, strlen(kShader), "ui", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err)) ||
        FAILED(D3DCompile(kShader, strlen(kShader), "ui", nullptr, nullptr, "ps_img", "ps_5_0", 0, 0, &pib, &err))) {
        LOGE("UI shader compile failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs);
    g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps);
    g_dev->CreatePixelShader(pib->GetBufferPointer(), pib->GetBufferSize(), nullptr, &g_ps_img);
    pib->Release();
    const D3D11_INPUT_ELEMENT_DESC il[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    g_dev->CreateInputLayout(il, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g_layout);
    vsb->Release();
    psb->Release();
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(Vertex) * 6 * 16384;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_dev->CreateBuffer(&bd, nullptr, &g_vb);
    bd.ByteWidth = 16;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g_dev->CreateBuffer(&bd, nullptr, &g_cb);
    D3D11_SAMPLER_DESC smp = {};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    g_dev->CreateSamplerState(&smp, &g_sampler);
    D3D11_BLEND_DESC bl = {};
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_dev->CreateBlendState(&bl, &g_blend);
    D3D11_RASTERIZER_DESC rs = {};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    g_dev->CreateRasterizerState(&rs, &g_raster);
    if (!build_font()) return false;
    if (!gpu::render::init(g_dev, g_ctx)) LOGE("Renderer initialisation failed; the game image will not be drawn");
    return true;
}

void resize(int w, int h) {
    if (!g_swap || w <= 0 || h <= 0) return;
    g_width = w;
    g_height = h;
    if (g_rtv) g_rtv->Release();
    g_rtv = nullptr;
    {
        std::lock_guard lk(gpu::render::device_lock());
        g_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, kSwapFlags);
    }
    create_rtv();
}

bool have_game_image() {
    uint32_t w, h;
    std::lock_guard lk(gpu::render::device_lock());
    return gpu::render::frontbuffer(&w, &h) != nullptr;
}

void flush_draw() {
    std::lock_guard lk(gpu::render::device_lock());
    // the game's front buffer, fitted to the window according to the aspect setting
    uint32_t fw = 0, fh = 0;
    ID3D11ShaderResourceView* img = gpu::render::frontbuffer(&fw, &fh);
    size_t image_verts = 0;
    if (img && fw && fh) {
        const cfg::Settings& st = cfg::get();
        float ar = float(fw) / float(fh);
        if (st.aspect == cfg::Aspect::Wide16x9) ar = 16.0f / 9.0f;
        if (st.aspect == cfg::Aspect::Standard4x3) ar = 4.0f / 3.0f;
        float w = float(g_width), h = float(g_height);
        if (st.aspect != cfg::Aspect::Stretch) {
            if (w / h > ar) w = h * ar;
            else h = w / ar;
        }
        const float x = (float(g_width) - w) / 2, y = (float(g_height) - h) / 2;
        const uint32_t white = rgba(255, 255, 255);
        const Vertex q[6] = {{x, y, 0, 0, white},     {x + w, y, 1, 0, white},     {x, y + h, 0, 1, white},
                             {x + w, y, 1, 0, white}, {x + w, y + h, 1, 1, white}, {x, y + h, 0, 1, white}};
        g_verts.insert(g_verts.begin(), q, q + 6);
        g_ui_start += 6;
        image_verts = 6;
    }
    const float clear[4] = {0.02f, 0.03f, 0.05f, 1.0f};
    const float black[4] = {0, 0, 0, 1};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, img ? black : clear);
    D3D11_VIEWPORT vp = {0, 0, float(g_width), float(g_height), 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    D3D11_MAPPED_SUBRESOURCE m;
    const size_t max_verts = 6 * 16384;
    if (g_verts.size() > max_verts) g_verts.resize(max_verts);
    if (SUCCEEDED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, g_verts.data(), g_verts.size() * sizeof(Vertex));
        g_ctx->Unmap(g_vb, 0);
    }
    const UINT stride = sizeof(Vertex), offset = 0;
    g_ctx->GSSetShader(nullptr, nullptr, 0);
    g_ctx->OMSetDepthStencilState(nullptr, 0);
    const D3D11_RECT full = {0, 0, g_width, g_height};
    g_ctx->RSSetScissorRects(1, &full);
    g_ctx->IASetInputLayout(g_layout);
    g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &offset);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->VSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->PSSetShaderResources(0, 1, &g_font_srv);
    g_ctx->PSSetSamplers(0, 1, &g_sampler);
    const float bf[4] = {};
    g_ctx->OMSetBlendState(g_blend, bf, 0xFFFFFFFF);
    g_ctx->RSSetState(g_raster);
    const size_t split = std::min(g_ui_start, g_verts.size());
    if (image_verts) {
        if (SUCCEEDED(g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            float c[4] = {1.0f / g_width, 1.0f / g_height, cfg::get().brightness, 0};
            memcpy(m.pData, c, 16);
            g_ctx->Unmap(g_cb, 0);
        }
        g_ctx->PSSetShader(g_ps_img, nullptr, 0);
        g_ctx->PSSetShaderResources(1, 1, &img);
        const float bf0[4] = {};
        g_ctx->OMSetBlendState(nullptr, bf0, 0xFFFFFFFF);
        g_ctx->Draw(UINT(image_verts), 0);
        g_ctx->PSSetShader(g_ps, nullptr, 0);
        ID3D11ShaderResourceView* none = nullptr;
        g_ctx->PSSetShaderResources(1, 1, &none);
        g_ctx->OMSetBlendState(g_blend, bf0, 0xFFFFFFFF);
    }
    // pass 1: status screen with the brightness setting, pass 2: UI at neutral brightness
    for (int pass = 0; pass < 2; pass++) {
        const size_t first = pass ? split : image_verts, count = pass ? g_verts.size() - split : split - image_verts;
        if (!count) continue;
        if (SUCCEEDED(g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            float c[4] = {1.0f / g_width, 1.0f / g_height, pass ? 1.0f : cfg::get().brightness, 0};
            memcpy(m.pData, c, 16);
            g_ctx->Unmap(g_cb, 0);
        }
        g_ctx->Draw(UINT(count), UINT(first));
    }
    g_verts.clear();
}

// ---- display mode -----------------------------------------------------------------------------
void apply_display_mode() {
    const cfg::Settings& s = cfg::get();
    BOOL fs = FALSE;
    g_swap->GetFullscreenState(&fs, nullptr);
    if (s.display_mode != cfg::DisplayMode::Fullscreen && fs) g_swap->SetFullscreenState(FALSE, nullptr);
    if (s.display_mode == cfg::DisplayMode::Windowed) {
        SetWindowLongW(g_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        RECT r = {0, 0, s.window_width, s.window_height};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        const int w = r.right - r.left, h = r.bottom - r.top;
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, std::max(0, (sw - w) / 2), std::max(0, (sh - h) / 2), w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else if (s.display_mode == cfg::DisplayMode::Borderless) {
        HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = {sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        SetWindowLongW(g_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(g_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        SetWindowLongW(g_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        DXGI_MODE_DESC md = {};
        md.Width = s.window_width;
        md.Height = s.window_height;
        md.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        g_swap->ResizeTarget(&md);
        if (FAILED(g_swap->SetFullscreenState(TRUE, nullptr))) LOGW("Exclusive fullscreen unavailable");
    }
}

// ---- overlay input ------------------------------------------------------------------------------
struct Input {
    bool up, down, left, right, accept, back, tab_prev, tab_next;
    float mx, my;
    bool mouse_down, mouse_clicked;
    int wheel;
} g_in;
bool g_mouse_down_prev = false;
int g_wheel_accum = 0;
WORD g_pad_prev = 0;
bool g_keys_prev[256];

bool pressed(int vk) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool was = g_keys_prev[vk];
    g_keys_prev[vk] = down;
    return down && !was && g_focused;
}

void poll_input() {
    XINPUT_STATE xs = {};
    WORD pad = 0;
    if (XInputGetState(0, &xs) == ERROR_SUCCESS) pad = xs.Gamepad.wButtons;
    // stick as d-pad for menu navigation
    if (xs.Gamepad.sThumbLY > 20000) pad |= XINPUT_GAMEPAD_DPAD_UP;
    if (xs.Gamepad.sThumbLY < -20000) pad |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (xs.Gamepad.sThumbLX < -20000) pad |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (xs.Gamepad.sThumbLX > 20000) pad |= XINPUT_GAMEPAD_DPAD_RIGHT;
    const WORD edge = pad & ~g_pad_prev;
    // toggle: F1, or Back+Start on the controller
    const bool combo = (pad & XINPUT_GAMEPAD_BACK) && (pad & XINPUT_GAMEPAD_START) &&
                       !((g_pad_prev & XINPUT_GAMEPAD_BACK) && (g_pad_prev & XINPUT_GAMEPAD_START));
    if (pressed(VK_F1) || combo) g_overlay = !g_overlay;
    g_in = {};
    g_in.up = pressed(VK_UP) || (edge & XINPUT_GAMEPAD_DPAD_UP);
    g_in.down = pressed(VK_DOWN) || (edge & XINPUT_GAMEPAD_DPAD_DOWN);
    g_in.left = pressed(VK_LEFT) || (edge & XINPUT_GAMEPAD_DPAD_LEFT);
    g_in.right = pressed(VK_RIGHT) || (edge & XINPUT_GAMEPAD_DPAD_RIGHT);
    g_in.accept = pressed(VK_RETURN) || pressed(VK_SPACE) || (edge & XINPUT_GAMEPAD_A);
    g_in.back = pressed(VK_ESCAPE) || (edge & XINPUT_GAMEPAD_B);
    g_in.tab_prev = pressed('Q') || (edge & XINPUT_GAMEPAD_LEFT_SHOULDER);
    g_in.tab_next = pressed('E') || (edge & XINPUT_GAMEPAD_RIGHT_SHOULDER);
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(g_hwnd, &p);
    g_in.mx = float(p.x);
    g_in.my = float(p.y);
    const bool md = g_focused && (GetAsyncKeyState(VK_LBUTTON) & 0x8000);
    g_in.mouse_down = md;
    g_in.mouse_clicked = md && !g_mouse_down_prev;
    g_mouse_down_prev = md;
    g_in.wheel = g_wheel_accum;
    g_wheel_accum = 0;
    g_pad_prev = pad;
}

// ---- overlay widgets -----------------------------------------------------------------------------
enum class Tab { Display, Audio, Input, Game, About, Count };
const char* kTabNames[] = {"Display", "Audio", "Controls", "Game", "About"};
Tab g_tab = Tab::Display;
int g_focus = 0;
int g_item = 0;  // index of the widget being laid out
float g_y = 0, g_panel_x = 0, g_panel_w = 0;
bool g_dirty = false, g_restart_needed = false, g_display_changed = false;
int g_drag_item = -1;
std::string g_hint;

uint32_t accent(int a = 255) { return rgba(64, 170, 255, a); }

bool row_begin(float h, bool& hovered) {
    const float x = g_panel_x + 24, w = g_panel_w - 48;
    hovered = g_in.mx >= x && g_in.mx < x + w && g_in.my >= g_y && g_in.my < g_y + h;
    if (hovered && (g_in.mouse_clicked || std::abs(g_in.mx) > 0) && g_in.mouse_clicked) g_focus = g_item;
    const bool focused = g_focus == g_item;
    if (focused) rect(x, g_y, w, h, rgba(255, 255, 255, 18)), rect(x, g_y, 3, h, accent());
    else if (hovered) rect(x, g_y, w, h, rgba(255, 255, 255, 8));
    return focused;
}

void label(const char* name, const char* hint, bool focused) {
    text(g_panel_x + 40, g_y + 6, name, focused ? rgba(255, 255, 255) : rgba(200, 208, 220));
    if (focused && hint) g_hint = hint;
}

bool toggle(const char* name, bool& v, const char* hint = nullptr) {
    bool hov;
    const bool f = row_begin(34, hov);
    label(name, hint, f);
    const float sx = g_panel_x + g_panel_w - 96, sy = g_y + 7;
    rect(sx, sy, 48, 20, v ? accent() : rgba(70, 76, 90));
    rect(v ? sx + 30 : sx + 2, sy + 2, 16, 16, rgba(255, 255, 255));
    bool changed = false;
    if ((f && (g_in.accept || g_in.left || g_in.right)) || (hov && g_in.mouse_clicked)) {
        v = !v;
        changed = true;
    }
    g_y += 36;
    g_item++;
    if (changed) g_dirty = true;
    return changed;
}

bool choice(const char* name, int& v, const std::vector<std::string>& options, const char* hint = nullptr) {
    bool hov;
    const bool f = row_begin(34, hov);
    label(name, hint, f);
    const int n = int(options.size());
    v = std::clamp(v, 0, n - 1);
    const float right = g_panel_x + g_panel_w - 48;
    const std::string& s = options[v];
    const float tw = text_width(s);
    text(right - tw - 24, g_y + 6, s, rgba(255, 255, 255));
    text(right - tw - 52, g_y + 6, "<", f ? accent() : rgba(120, 130, 145));
    text(right - 14, g_y + 6, ">", f ? accent() : rgba(120, 130, 145));
    int d = 0;
    if (f && g_in.left) d = -1;
    if (f && (g_in.right || g_in.accept)) d = 1;
    if (hov && g_in.mouse_clicked) d = g_in.mx < right - tw / 2 - 24 ? -1 : 1;
    if (d) {
        v = (v + d + n) % n;
        g_dirty = true;
    }
    g_y += 36;
    g_item++;
    return d != 0;
}

bool slider(const char* name, float& v, float lo, float hi, float step, const char* fmt, const char* hint = nullptr) {
    bool hov;
    const bool f = row_begin(34, hov);
    label(name, hint, f);
    const float bx = g_panel_x + g_panel_w * 0.48f, bw = g_panel_w * 0.52f - 150, by = g_y + 15;
    rect(bx, by, bw, 4, rgba(70, 76, 90));
    const float t = (v - lo) / (hi - lo);
    rect(bx, by, bw * t, 4, accent());
    rect(bx + bw * t - 7, by - 6, 14, 16, rgba(255, 255, 255));
    char buf[32];
    snprintf(buf, sizeof(buf), fmt, v);
    text(g_panel_x + g_panel_w - 48 - text_width(buf), g_y + 6, buf, rgba(255, 255, 255));
    const float old = v;
    if (f && g_in.left) v -= step;
    if (f && g_in.right) v += step;
    if (hov && g_in.mouse_clicked && g_in.mx >= bx - 8 && g_in.mx <= bx + bw + 8) g_drag_item = g_item;
    if (g_drag_item == g_item) {
        if (!g_in.mouse_down) g_drag_item = -1;
        else v = lo + (hi - lo) * std::clamp((g_in.mx - bx) / bw, 0.0f, 1.0f);
    }
    v = std::clamp(std::round(v / step) * step, lo, hi);
    g_y += 36;
    g_item++;
    if (v != old) g_dirty = true;
    return v != old;
}

bool button(const char* name, const char* hint = nullptr) {
    bool hov;
    const bool f = row_begin(34, hov);
    text(g_panel_x + 40, g_y + 6, name, f ? accent() : rgba(220, 225, 235));
    if (f && hint) g_hint = hint;
    const bool hit = (f && g_in.accept) || (hov && g_in.mouse_clicked);
    g_y += 36;
    g_item++;
    return hit;
}

void section(const char* name) {
    g_y += 4;
    text(g_panel_x + 40, g_y, name, rgba(120, 140, 170));
    g_y += 28;
}

const int kResolutions[][2] = {{1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}};

void draw_overlay() {
    cfg::Settings& s = cfg::get();
    rect(0, 0, float(g_width), float(g_height), rgba(4, 6, 10, 190));
    g_panel_w = std::min(900.0f, float(g_width) - 80);
    const float panel_h = std::min(700.0f, float(g_height) - 40);
    g_panel_x = (float(g_width) - g_panel_w) / 2;
    const float py = (float(g_height) - panel_h) / 2;
    rect(g_panel_x, py, g_panel_w, panel_h, rgba(18, 22, 30, 245), rgba(12, 15, 21, 245));
    frame(g_panel_x, py, g_panel_w, panel_h, rgba(255, 255, 255, 28));
    text(g_panel_x + 32, py + 22, "SETTINGS", rgba(255, 255, 255), 1);
    text(g_panel_x + 32 + text_width("SETTINGS", 1) + 16, py + 34, "Shaun White Snowboarding  -  PC Recomp", rgba(130, 145, 165));

    // tabs
    if (g_in.tab_prev) g_tab = Tab((int(g_tab) + int(Tab::Count) - 1) % int(Tab::Count)), g_focus = 0;
    if (g_in.tab_next) g_tab = Tab((int(g_tab) + 1) % int(Tab::Count)), g_focus = 0;
    float tx = g_panel_x + 32;
    const float ty = py + 78;
    for (int i = 0; i < int(Tab::Count); i++) {
        const float w = text_width(kTabNames[i]) + 32;
        const bool active = int(g_tab) == i;
        const bool hov = g_in.mx >= tx && g_in.mx < tx + w && g_in.my >= ty && g_in.my < ty + 36;
        if (hov && g_in.mouse_clicked) g_tab = Tab(i), g_focus = 0;
        rect(tx, ty, w, 36, active ? rgba(64, 170, 255, 40) : (hov ? rgba(255, 255, 255, 12) : rgba(0, 0, 0, 0)));
        if (active) rect(tx, ty + 34, w, 2, accent());
        text(tx + 16, ty + 7, kTabNames[i], active ? rgba(255, 255, 255) : rgba(160, 170, 185));
        tx += w + 6;
    }
    text(g_panel_x + g_panel_w - 32 - text_width("Q / E  or  LB / RB"), ty + 7, "Q / E  or  LB / RB", rgba(90, 100, 115));
    rect(g_panel_x + 24, ty + 40, g_panel_w - 48, 1, rgba(255, 255, 255, 20));

    g_y = ty + 52;
    g_item = 0;
    g_hint.clear();
    const int before_focus = g_focus;
    switch (g_tab) {
        case Tab::Display: {
            section("WINDOW");
            int mode = int(s.display_mode);
            if (choice("Display mode", mode, {"Windowed", "Borderless", "Fullscreen"}, "Borderless uses the desktop resolution.")) {
                s.display_mode = cfg::DisplayMode(mode);
                g_display_changed = true;
            }
            int res = 0;
            for (int i = 0; i < int(std::size(kResolutions)); i++)
                if (kResolutions[i][0] == s.window_width && kResolutions[i][1] == s.window_height) res = i;
            std::vector<std::string> res_names;
            for (auto& r : kResolutions) res_names.push_back(std::to_string(r[0]) + " x " + std::to_string(r[1]));
            if (choice("Resolution", res, res_names, "Window size in windowed mode, output mode in fullscreen.")) {
                s.window_width = kResolutions[res][0];
                s.window_height = kResolutions[res][1];
                g_display_changed = true;
            }
            toggle("V-Sync", s.vsync, "Synchronise presentation with the monitor refresh.");
            int fps_idx = s.fps_limit == 30 ? 0 : s.fps_limit == 60 ? 1 : s.fps_limit == 120 ? 2 : s.fps_limit == 144 ? 3 : 4;
            if (choice("Frame rate limit", fps_idx, {"30", "60", "120", "144", "Unlimited"}, "The original game targets 30 FPS.")) {
                const int v[] = {30, 60, 120, 144, 0};
                s.fps_limit = v[fps_idx];
            }
            section("RENDERING");
            int scale_idx = s.render_scale <= 50 ? 0 : s.render_scale <= 75 ? 1 : s.render_scale <= 100 ? 2 : s.render_scale <= 150 ? 3 : s.render_scale <= 200 ? 4 : 5;
            if (choice("Internal resolution", scale_idx, {"50%", "75%", "100% (720p)", "150% (1080p)", "200% (1440p)", "300% (4K)"},
                       "Render target scale relative to the console's 1280x720."))
                { static const int v[] = {50, 75, 100, 150, 200, 300}; s.render_scale = v[scale_idx]; }
            int msaa_idx = s.msaa >= 4 ? 2 : s.msaa >= 2 ? 1 : 0;
            if (choice("Anti-aliasing", msaa_idx, {"Off", "2x MSAA", "4x MSAA"}, "Multisample anti-aliasing for scene render targets."))
                { static const int v[] = {1, 2, 4}; s.msaa = v[msaa_idx]; }
            int af_idx = s.anisotropy >= 16 ? 4 : s.anisotropy >= 8 ? 3 : s.anisotropy >= 4 ? 2 : s.anisotropy >= 2 ? 1 : 0;
            if (choice("Anisotropic filtering", af_idx, {"Off", "2x", "4x", "8x", "16x"}, "Texture filtering quality at oblique angles."))
                { static const int v[] = {1, 2, 4, 8, 16}; s.anisotropy = v[af_idx]; }
            int aspect = int(s.aspect);
            if (choice("Aspect ratio", aspect, {"Auto", "16:9", "4:3", "Stretch"}, "Letterbox or stretch the game image to the window."))
                s.aspect = cfg::Aspect(aspect);
            slider("Brightness", s.brightness, 0.5f, 2.0f, 0.05f, "%.2f", "Output brightness multiplier.");
            toggle("Show FPS counter", s.show_fps);
            break;
        }
        case Tab::Audio: {
            section("OUTPUT");
            float vol = s.master_volume * 100.0f;
            if (slider("Master volume", vol, 0, 100, 5, "%.0f%%", "Volume of the game's final mix.")) s.master_volume = vol / 100.0f;
            toggle("Mute when window is unfocused", s.mute_when_unfocused);
            break;
        }
        case Tab::Input: {
            section("CONTROLLER");
            toggle("Vibration", s.vibration, "Controller rumble.");
            float dz = s.stick_deadzone * 100.0f;
            if (slider("Stick dead zone", dz, 0, 60, 1, "%.0f%%", "Radial dead zone applied to both thumbsticks.")) s.stick_deadzone = dz / 100.0f;
            toggle("Invert camera Y axis", s.invert_camera_y, "Flips the right stick vertical axis.");
            section("KEYBOARD");
            toggle("Keyboard controls", s.keyboard_controls,
                   "WASD steer, Space jump, Q/E/R face buttons, Ctrl/Shift triggers, Enter start.");
            break;
        }
        case Tab::Game: {
            section("GAME");
            const int ids[] = {1, 3, 4, 5, 6};
            int li = 0;
            for (int i = 0; i < 5; i++)
                if (ids[i] == s.language) li = i;
            if (choice("Language", li, {"English", "Deutsch", "Francais", "Espanol", "Italiano"}, "Takes effect after restarting the game.")) {
                s.language = ids[li];
                g_restart_needed = true;
            }
            if (toggle("Skip intro videos", s.skip_intro_videos, "Hides the publisher logos and intro movie. Takes effect on restart."))
                g_restart_needed = true;
            section("SESSION");
            if (button("Quit to desktop", "Closes the game. Settings are saved.")) {
                cfg::save();
                kernel::request_exit(0);
            }
            break;
        }
        case Tab::About: {
            const gpu::Stats st = gpu::stats();
            char buf[256];
            section("RECOMPILATION");
            text(g_panel_x + 40, g_y, "Static recompilation of the Xbox 360 executable (PowerPC -> x64 C++).", rgba(200, 208, 220));
            g_y += 30;
            snprintf(buf, sizeof(buf), "GPU: %llu packets, %llu draw calls, %llu swaps, %llu vblanks", st.packets, st.draws, st.swaps, st.vblanks);
            text(g_panel_x + 40, g_y, buf, rgba(160, 170, 185));
            g_y += 30;
            {
                const gpu::render::Stats rs = gpu::render::stats();
                snprintf(buf, sizeof(buf), "Renderer: Direct3D 11, %llu shaders translated (%llu failed), %llu resolves",
                         rs.shaders, rs.shader_failures, rs.resolves);
                text(g_panel_x + 40, g_y, buf, rgba(160, 170, 185));
            }
            g_y += 30;
            text(g_panel_x + 40, g_y, "Audio status: XMA streams are silent; software-mixed audio plays.", rgba(255, 190, 90));
            g_y += 40;
            section("KEYS");
            text(g_panel_x + 40, g_y, "F1 / Back+Start: settings      Alt+Enter: toggle fullscreen", rgba(160, 170, 185));
            g_y += 30;
            break;
        }
        default: break;
    }
    const int count = g_item;
    if (count) {
        if (g_in.up) g_focus = (g_focus + count - 1) % count;
        if (g_in.down) g_focus = (g_focus + 1) % count;
        if (before_focus >= count) g_focus = 0;
    }
    // footer
    const float fy = py + panel_h - 56;
    rect(g_panel_x + 24, fy, g_panel_w - 48, 1, rgba(255, 255, 255, 20));
    if (!g_hint.empty()) text(g_panel_x + 40, fy + 16, g_hint, rgba(140, 150, 165));
    else if (g_restart_needed) text(g_panel_x + 40, fy + 16, "Some changes apply after restarting the game.", rgba(255, 190, 90));
    const char* close = "Esc / B  close";
    text(g_panel_x + g_panel_w - 40 - text_width(close), fy + 16, close, rgba(140, 150, 165));
    if (g_in.back) g_overlay = false;
}

void draw_status_screen() {
    // The Xenos renderer is not implemented yet, so the game image is a status screen.
    const gpu::Stats st = gpu::stats();
    rect(0, 0, float(g_width), float(g_height), rgba(10, 16, 28), rgba(2, 3, 6));
    const float cx = float(g_width) / 2;
    const char* title = "SHAUN WHITE SNOWBOARDING";
    text(cx - text_width(title, 1) / 2, float(g_height) * 0.36f, title, rgba(255, 255, 255), 1);
    const char* sub = "PC static recompilation  -  game code running";
    text(cx - text_width(sub) / 2, float(g_height) * 0.36f + 48, sub, rgba(130, 150, 180));
    char buf[200];
    snprintf(buf, sizeof(buf), "frames submitted %llu   draw calls %llu   command packets %llu", st.swaps, st.draws, st.packets);
    text(cx - text_width(buf) / 2, float(g_height) * 0.36f + 90, buf, rgba(110, 120, 140));
    const char* note = "Waiting for the first frame from the game.  Press F1 for settings.";
    text(cx - text_width(note) / 2, float(g_height) * 0.36f + 124, note, rgba(255, 190, 90));
}

LARGE_INTEGER g_freq, g_last_frame;
double g_fps = 0;

LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) resize(LOWORD(lp), HIWORD(lp));
            return 0;
        case WM_ACTIVATE:
            g_focused = LOWORD(wp) != WA_INACTIVE;
            return 0;
        case WM_MOUSEWHEEL:
            g_wheel_accum += GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            return 0;
        case WM_SYSKEYDOWN:
            if (wp == VK_RETURN && (lp & (1 << 29))) {
                cfg::Settings& s = cfg::get();
                s.display_mode = s.display_mode == cfg::DisplayMode::Windowed ? cfg::DisplayMode::Borderless : cfg::DisplayMode::Windowed;
                apply_display_mode();
                cfg::save();
                return 0;
            }
            break;
        case WM_CLOSE:
            g_running = false;
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

bool overlay_open() { return g_overlay; }
bool window_focused() { return g_focused; }
HWND window() { return g_hwnd; }

bool init(HINSTANCE inst) {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"SWSBRRecomp";
    RegisterClassExW(&wc);
    const cfg::Settings& s = cfg::get();
    g_width = s.window_width;
    g_height = s.window_height;
    RECT r = {0, 0, g_width, g_height};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Shaun White Snowboarding (PC Recomp)", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                             CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd || !init_d3d()) {
        LOGE("Failed to create the game window / Direct3D 11 device");
        return false;
    }
    ShowWindow(g_hwnd, SW_SHOW);
    apply_display_mode();
    if (GetEnvironmentVariableW(L"SWSBR_OVERLAY", nullptr, 0)) g_overlay = true;  // development aid
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_last_frame);
    return true;
}

void run() {
    float applied_volume = -1;
    while (g_running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g_running) break;
        if (g_frame_wait) WaitForSingleObjectEx(g_frame_wait, 100, TRUE);
        poll_input();
        cfg::Settings& s = cfg::get();
        if (!have_game_image()) draw_status_screen();
        g_ui_start = g_verts.size();
        if (g_overlay) draw_overlay();
        else if (g_dirty) {
            cfg::save();
            g_dirty = false;
        }
        if (g_display_changed) {
            apply_display_mode();
            g_display_changed = false;
        }
        const float vol = (s.mute_when_unfocused && !g_focused) ? 0.0f : s.master_volume;
        if (vol != applied_volume) {
            kernel::audio_set_volume(vol);
            applied_volume = vol;
        }
        if (s.show_fps) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%.0f FPS", g_fps);
            rect(8, 8, text_width(buf) + 16, 30, rgba(0, 0, 0, 150));
            text(16, 12, buf, rgba(120, 255, 140));
        }
        flush_draw();
        g_swap->Present(s.vsync ? 1 : 0, 0);
        // frame pacing
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (s.fps_limit > 0) {
            const double target = 1.0 / s.fps_limit;
            for (;;) {
                QueryPerformanceCounter(&now);
                const double dt = double(now.QuadPart - g_last_frame.QuadPart) / double(g_freq.QuadPart);
                if (dt >= target) break;
                if (target - dt > 0.002) Sleep(1);
            }
        }
        const double dt = double(now.QuadPart - g_last_frame.QuadPart) / double(g_freq.QuadPart);
        g_last_frame = now;
        if (dt > 0) g_fps = g_fps * 0.9 + (1.0 / dt) * 0.1;
    }
    cfg::save();
    if (g_swap) g_swap->SetFullscreenState(FALSE, nullptr);
}

}  // namespace ui
