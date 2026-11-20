// XAudio render driver (game mix -> XAudio2 on the PC) and XMA context management.
// XMA decoding is not implemented: contexts consume their input and produce silence so the
// title's streaming logic keeps running. Software-mixed audio submitted to the render driver plays.
#include "kernel.h"
#include "../config.h"

#include <xaudio2.h>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "xaudio2.lib")

namespace kernel {
namespace {

struct Client {
    uint32_t callback = 0, callback_arg = 0;
    bool active = false;
};
std::mutex g_lock;
Client g_clients[8];

IXAudio2* g_xaudio = nullptr;
IXAudio2MasteringVoice* g_master = nullptr;
IXAudio2SourceVoice* g_source = nullptr;
constexpr int kFrames = 256, kChannelsIn = 6, kQueue = 6;
std::vector<float> g_buffers[kQueue];
int g_next_buffer = 0;
std::atomic<bool> g_submitted{false};
std::atomic<float> g_output_volume{1.0f};

void submit_samples(uint32_t samples) {
    if (!g_source) return;
    std::vector<float>& out = g_buffers[g_next_buffer];
    out.assign(kFrames * 2, 0.0f);
    if (samples) {
        // planar big-endian float: [channel][256]  (FL, FR, C, LFE, SL, SR)
        auto s = [&](int ch, int i) {
            const uint32_t u = mem::r32(samples + uint32_t((ch * kFrames + i) * 4));
            float f;
            memcpy(&f, &u, 4);
            return f;
        };
        for (int i = 0; i < kFrames; i++) {
            const float c = s(2, i) * 0.7071f, sl = s(4, i) * 0.7071f, sr = s(5, i) * 0.7071f;
            out[i * 2 + 0] = s(0, i) + c + sl;
            out[i * 2 + 1] = s(1, i) + c + sr;
        }
    }
    XAUDIO2_BUFFER b = {};
    b.AudioBytes = kFrames * 2 * sizeof(float);
    b.pAudioData = reinterpret_cast<const BYTE*>(out.data());
    g_source->SubmitSourceBuffer(&b);
    g_next_buffer = (g_next_buffer + 1) % kQueue;
}

void audio_thread() {
    SetThreadDescription(GetCurrentThread(), L"Audio driver");
    PPCContext* ctx = create_host_context("audio");
    while (!g_shutdown) {
        XAUDIO2_VOICE_STATE st;
        g_source->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (st.BuffersQueued >= 3) {
            Sleep(1);
            continue;
        }
        g_source->SetVolume(g_output_volume);
        Client c;
        {
            std::lock_guard lk(g_lock);
            c = g_clients[0];
        }
        g_submitted = false;
        if (c.active && c.callback) {
            ctx->r[3].u64 = c.callback_arg;
            call_guest(*ctx, c.callback);
        }
        if (!g_submitted) submit_samples(0);
    }
}

// ---- XMA ----------------------------------------------------------------------------------
struct XmaContext {
    uint32_t guest = 0;
    bool enabled = false;
};
std::mutex g_xma_lock;
std::vector<XmaContext> g_xma;

uint32_t xr(uint32_t c, int dword) { return mem::r32(c + dword * 4); }
void xw(uint32_t c, int dword, uint32_t v) { mem::w32(c + dword * 4, v); }

void xma_thread() {
    SetThreadDescription(GetCurrentThread(), L"XMA (silence)");
    while (!g_shutdown) {
        {
            std::lock_guard lk(g_xma_lock);
            for (auto& x : g_xma) {
                if (!x.enabled) continue;
                const uint32_t c = x.guest;
                uint32_t d0 = xr(c, 0), d1 = xr(c, 1);
                // consume one input buffer per tick
                if (d0 & (1u << 20)) d0 &= ~(1u << 20);
                else if (d0 & (1u << 21)) d0 &= ~(1u << 21);
                // fill the output ring with silence
                if (d1 & (1u << 31)) {
                    const uint32_t blocks = std::max<uint32_t>((d0 >> 22) & 0x1F, 1);
                    const uint32_t out = xr(c, 6);
                    if (out) memset(mem::host(0xA0000000 + (out & 0x1FFFFFFF)), 0, blocks * 256);
                    const uint32_t read = xr(c, 3) & 0x1F;
                    const uint32_t write = (read + blocks - 1) % blocks;
                    d0 = (d0 & ~(0x1Fu << 27)) | (write << 27);
                }
                xw(c, 0, d0);
            }
        }
        Sleep(10);
    }
}

}  // namespace

void audio_set_volume(float v) { g_output_volume = v; }

void audio_init() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hr = XAudio2Create(&g_xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (SUCCEEDED(hr)) hr = g_xaudio->CreateMasteringVoice(&g_master);
    if (FAILED(hr)) {
        LOGE("XAudio2 initialisation failed (%08lX): audio disabled", hr);
        return;
    }
    WAVEFORMATEX wf = {};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = 8;
    wf.nAvgBytesPerSec = 48000 * 8;
    if (FAILED(g_xaudio->CreateSourceVoice(&g_source, &wf))) {
        LOGE("XAudio2 source voice failed: audio disabled");
        return;
    }
    g_source->Start();
    g_output_volume = cfg::get().master_volume;
    std::thread(audio_thread).detach();
    std::thread(xma_thread).detach();
    LOGI("Audio: XAudio2 48 kHz stereo output");
}

}  // namespace kernel

using namespace kernel;

KFUNC(XAudioRegisterRenderDriverClient) {
    // (callback_ptr -> {be32 fn, be32 arg}, driver_ptr)
    const uint32_t cb = arg(ctx, 0);
    std::lock_guard lk(g_lock);
    for (int i = 0; i < 8; i++)
        if (!g_clients[i].active) {
            g_clients[i] = {mem::r32(cb), mem::r32(cb + 4), true};
            mem::w32(arg(ctx, 1), 0x41550000 | i);
            LOGI("XAudio render client %d: callback %08X arg %08X", i, g_clients[i].callback, g_clients[i].callback_arg);
            return ret(ctx, X_STATUS_SUCCESS);
        }
    ret(ctx, X_STATUS_UNSUCCESSFUL);
}
KFUNC(XAudioUnregisterRenderDriverClient) {
    std::lock_guard lk(g_lock);
    g_clients[arg(ctx, 0) & 7].active = false;
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(XAudioSubmitRenderDriverFrame) {
    if ((arg(ctx, 0) & 7) == 0) {
        submit_samples(arg(ctx, 1));
        g_submitted = true;
    }
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(XAudioGetVoiceCategoryVolumeChangeMask) {
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), 0);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(XAudioGetVoiceCategoryVolume) {
    const float one = 1.0f;
    uint32_t u;
    memcpy(&u, &one, 4);
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), u);
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(XMACreateContext) {
    const uint32_t c = mem::physical_alloc(64, 0x100, 0x1000);
    {
        std::lock_guard lk(g_xma_lock);
        g_xma.push_back({c, false});
    }
    mem::w32(arg(ctx, 0), c);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(XMAReleaseContext) {
    std::lock_guard lk(g_xma_lock);
    for (auto it = g_xma.begin(); it != g_xma.end(); ++it)
        if (it->guest == arg(ctx, 0)) {
            g_xma.erase(it);
            break;
        }
    ret(ctx, 0);
}
KFUNC(XMAInitializeContext) {
    // (context, init_data): XMA_CONTEXT_INIT { input0, input0_size, input1, input1_size, input_offset, output,
    //  output_size(blocks), loop..., subframes, channels, sample rate }
    const uint32_t c = arg(ctx, 0), init = arg(ctx, 1);
    memset(mem::host(c), 0, 64);
    xw(c, 4, mem::r32(init + 0));
    xw(c, 5, mem::r32(init + 8));
    xw(c, 6, mem::r32(init + 20));
    const uint32_t blocks = mem::r32(init + 24) & 0x1F;
    xw(c, 0, blocks << 22);
    ret(ctx, 0);
}
static void set_enabled(uint32_t c, bool e) {
    std::lock_guard lk(g_xma_lock);
    for (auto& x : g_xma)
        if (x.guest == c) x.enabled = e;
}
KFUNC(XMAEnableContext) { set_enabled(arg(ctx, 0), true); ret(ctx, 0); }
KFUNC(XMADisableContext) { set_enabled(arg(ctx, 0), false); ret(ctx, 0); }
KFUNC(XMAGetOutputBufferWriteOffset) { ret(ctx, xr(arg(ctx, 0), 0) >> 27); }
KFUNC(XMASetOutputBufferReadOffset) { xw(arg(ctx, 0), 3, (xr(arg(ctx, 0), 3) & ~0x1Fu) | (arg(ctx, 1) & 0x1F)); ret(ctx, 0); }
KFUNC(XMAGetOutputBufferReadOffset) { ret(ctx, xr(arg(ctx, 0), 3) & 0x1F); }
KFUNC(XMASetOutputBufferValid) { xw(arg(ctx, 0), 1, xr(arg(ctx, 0), 1) | (1u << 31)); ret(ctx, 0); }
KFUNC(XMAIsOutputBufferValid) { ret(ctx, (xr(arg(ctx, 0), 1) >> 31) & 1); }
KFUNC(XMASetInputBuffer0Valid) { xw(arg(ctx, 0), 0, xr(arg(ctx, 0), 0) | (1u << 20)); ret(ctx, 0); }
KFUNC(XMAIsInputBuffer0Valid) { ret(ctx, (xr(arg(ctx, 0), 0) >> 20) & 1); }
KFUNC(XMASetInputBuffer1Valid) { xw(arg(ctx, 0), 0, xr(arg(ctx, 0), 0) | (1u << 21)); ret(ctx, 0); }
KFUNC(XMAIsInputBuffer1Valid) { ret(ctx, (xr(arg(ctx, 0), 0) >> 21) & 1); }
