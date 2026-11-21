// XAudio render driver (game mix -> XAudio2 on the PC) and the XMA hardware decoder.
// XMA contexts use the hardware layout (see the XMA section) and are decoded with FFmpeg's xma2 decoder.
// avcodec/avutil are delay-loaded; without them contexts produce silence so streaming keeps running.
#include "kernel.h"
#include "../config.h"

#ifdef SWSBR_HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libavutil/version.h>
}
#endif

#include <xaudio2.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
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
bool log_once_audio(uint64_t sig) {
    static std::mutex m;
    static std::vector<uint64_t> seen;
    std::lock_guard lk(m);
    if (std::find(seen.begin(), seen.end(), sig) != seen.end()) return false;
    seen.push_back(sig);
    return true;
}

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
// Hardware context (64 bytes, big-endian dwords; field layout from Xenia's xma_context.h):
//   d0: in0 packet count 0-11, loop count 12-19, in0 valid 20, in1 valid 21, output block count 22-26,
//       output write offset 27-31
//   d1: in1 packet count 0-11, loop subframe start/end/skip 12-19, subframe decode count 20-23,
//       subframe skip 24-26, sample rate 27-28, stereo 29, output valid 31
//   d2: input read offset (bits) 0-25     d3: loop start (bits)     d4: loop end (bits), current buffer 31
//   d5/d6: input buffer 0/1 (physical)    d7: output buffer (physical)    d8: work buffer
//   d9: output read offset 0-4
// Input buffers hold 2 KB packets; the output buffer is a ring of 256-byte blocks of 16-bit big-endian PCM
// (interleaved when stereo).
constexpr uint32_t kPacketBytes = 2048, kPacketBits = kPacketBytes * 8, kBlockBytes = 256;
std::atomic<uint64_t> g_xma_packets{0}, g_xma_blocks{0};
std::atomic<int> g_xma_peak{0};
std::atomic<uint64_t> g_xma_samples{0}, g_xma_clipped{0};  // statistics for the periodic log line

uint32_t xr(uint32_t c, int dword) { return mem::r32(c + dword * 4); }
void xw(uint32_t c, int dword, uint32_t v) { mem::w32(c + dword * 4, v); }
// Atomically replaces the bits in `mask` of a context dword (the title updates other bits concurrently).
void xset(uint32_t c, int dword, uint32_t mask, uint32_t value) {
    auto* p = reinterpret_cast<volatile LONG*>(mem::host(c + dword * 4));
    for (;;) {
        const LONG old = *p;
        const uint32_t v = (_byteswap_ulong(uint32_t(old)) & ~mask) | (value & mask);
        if (InterlockedCompareExchange(p, LONG(_byteswap_ulong(v)), old) == old) return;
    }
}
uint8_t* phys(uint32_t a) { return mem::host(mem::gpu_to_guest(a)); }

bool g_ffmpeg = false;  // decoder DLLs present
bool g_xma_trace = GetEnvironmentVariableW(L"SWSBR_XMALOG", nullptr, 0) != 0;

// XMA is WMA Pro with fixed parameters. The hardware outputs every 512-sample frame as soon as it is decoded,
// and titles depend on that: they compare samples submitted with samples played and stop feeding input when
// the gap gets too large. FFmpeg's xma2 decoder holds 4096 samples back until end of stream, so instead the
// frames are cut out of the XMA packets here (joining frames that span packets) and each one is sent to the
// plain WMA Pro decoder as its own packet, which outputs it immediately.
struct BitReader {
    const uint8_t* p;
    uint32_t read(uint32_t pos, uint32_t n) const {  // n <= 25 bits, MSB first
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; i++) v = (v << 1) | ((p[(pos + i) >> 3] >> (7 - ((pos + i) & 7))) & 1);
        return v;
    }
};
struct BitWriter {
    std::vector<uint8_t> buf;
    uint32_t bits = 0;
    void put(uint32_t v, uint32_t n) {
        for (uint32_t i = n; i-- > 0;) bit((v >> i) & 1);
    }
    void bit(uint32_t b) {
        if ((bits >> 3) >= buf.size()) buf.push_back(0);
        if (b) buf[bits >> 3] |= uint8_t(0x80 >> (bits & 7));
        bits++;
    }
    void copy(const uint8_t* src, uint32_t pos, uint32_t n) {
        for (uint32_t i = 0; i < n; i++) bit((src[(pos + i) >> 3] >> (7 - ((pos + i) & 7))) & 1);
    }
    void clear() { buf.clear(), bits = 0; }
};

constexpr uint32_t kWmaBlockAlign = 4095;  // log2 frame size 15 = the XMA frame length prefix width
constexpr uint32_t kFrameSamples = 512;

struct XmaContext {
    uint32_t guest = 0;
    bool enabled = false;
    std::vector<int16_t> pcm;  // decoded samples (interleaved) waiting for room in the output ring
    size_t pcm_pos = 0;
    int channels = 0, rate = 0;
    uint64_t packets = 0;
    BitWriter frame;           // frame being assembled across packets
    uint32_t frame_len = 0;    // its total length in bits (0 = length prefix not complete yet)
    bool in_frame = false;
    uint32_t seq = 0;          // WMA Pro packet sequence number
    bool pcm_dumped = false;
#ifdef SWSBR_HAVE_FFMPEG
    AVCodecContext* av = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* out = nullptr;
#endif
    void reset_stream() {
        frame.clear(), frame_len = 0, in_frame = false;
#ifdef SWSBR_HAVE_FFMPEG
        if (av) avcodec_flush_buffers(av);
#endif
        // the decoder skips the first frame of a stream; keep the sample count the title expects
        pcm.insert(pcm.end(), size_t(kFrameSamples) * std::max(channels, 1), int16_t(0));
    }
    void release() {
#ifdef SWSBR_HAVE_FFMPEG
        if (av) avcodec_free_context(&av);
        if (pkt) av_packet_free(&pkt);
        if (out) av_frame_free(&out);
#endif
        pcm.clear(), pcm_pos = 0, channels = 0, rate = 0;
        frame.clear(), frame_len = 0, in_frame = false;
    }
};
std::mutex g_xma_lock;
std::vector<XmaContext*> g_xma;

#ifdef SWSBR_HAVE_FFMPEG
bool open_decoder(XmaContext& x, int channels, int rate) {
    x.release();
    x.channels = channels, x.rate = rate;
    if (!g_ffmpeg) return false;
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_WMAPRO);
    if (!codec) return false;
    x.av = avcodec_alloc_context3(codec);
    x.pkt = av_packet_alloc();
    x.out = av_frame_alloc();
    av_channel_layout_default(&x.av->ch_layout, channels);
    x.av->sample_rate = rate;
    x.av->block_align = int(kWmaBlockAlign);
    // WMAPRO extradata: bits per sample, channel mask, decode flags (XMA: 0x10D6 -> 512-sample frames, length
    // prefixes)
    x.av->extradata = static_cast<uint8_t*>(av_mallocz(18 + AV_INPUT_BUFFER_PADDING_SIZE));
    x.av->extradata_size = 18;
    x.av->extradata[0] = 16;
    const uint32_t mask = channels > 1 ? 0x3 : 0x4;
    memcpy(x.av->extradata + 2, &mask, 4);
    x.av->extradata[14] = 0xD6, x.av->extradata[15] = 0x10;
    if (avcodec_open2(x.av, codec, nullptr) < 0) {
        LOGE("XMA: decoder for %d ch %d Hz failed to open", channels, rate);
        avcodec_free_context(&x.av);
        return false;
    }
    x.reset_stream();
    return true;
}

void receive(XmaContext& x) {
    while (avcodec_receive_frame(x.av, x.out) == 0) {
        const int n = x.out->nb_samples, ch = std::min(x.channels, x.out->ch_layout.nb_channels);
        const float* l = reinterpret_cast<const float*>(x.out->extended_data[0]);
        const float* r = reinterpret_cast<const float*>(x.out->extended_data[ch > 1 ? 1 : 0]);
        uint64_t clipped = 0;
        auto conv = [&clipped](float v) {
            if (v > 1.0f || v < -1.0f) clipped++, v = std::clamp(v, -1.0f, 1.0f);
            return int16_t(v * 32767.0f);
        };
        for (int i = 0; i < n; i++) {
            x.pcm.push_back(conv(l[i]));
            if (x.channels > 1) x.pcm.push_back(conv(r[i]));
        }
        g_xma_samples += uint64_t(n) * uint64_t(std::max(x.channels, 1));
        g_xma_clipped += clipped;
        av_frame_unref(x.out);
        if (g_xma_trace && x.packets <= 64) {  // decoded samples of the dumped packets, for offline checks
            char name[64];
            snprintf(name, sizeof(name), "xma_%08X.pcm", x.guest);
            const size_t count = size_t(n) * size_t(std::max(x.channels, 1));
            if (FILE* f = fopen(name, x.packets == 1 && !x.pcm_dumped ? "wb" : "ab"))
                fwrite(x.pcm.data() + (x.pcm.size() - count), 2, count, f), fclose(f);
            x.pcm_dumped = true;
        }
    }
}
#endif

// A complete XMA frame (length prefix included) is in x.frame: decode it.
void decode_frame(XmaContext& x) {
#ifdef SWSBR_HAVE_FFMPEG
    if (x.av && x.frame.bits + 21 <= kWmaBlockAlign * 8 && av_new_packet(x.pkt, int(kWmaBlockAlign)) == 0) {
        // WMA Pro packet: sequence number (4), unused (2), bits of a frame continued from the last packet (15)
        BitWriter w;
        w.put(x.seq++ & 0xF, 4);
        w.put(0, 2);
        w.put(0, 15);
        w.copy(x.frame.buf.data(), 0, x.frame.bits);
        memset(x.pkt->data, 0, kWmaBlockAlign);
        memcpy(x.pkt->data, w.buf.data(), std::min<size_t>(w.buf.size(), kWmaBlockAlign));
        const int ret = avcodec_send_packet(x.av, x.pkt);
        av_packet_unref(x.pkt);
        if (ret < 0 && log_once_audio(0x300000000ull | uint32_t(ret))) LOGW("XMA: frame rejected (%d)", ret);
        receive(x);
        return;
    }
#endif
    x.pcm.insert(x.pcm.end(), size_t(kFrameSamples) * std::max(x.channels, 1), int16_t(0));  // no decoder
}

// Cuts the frames out of one 2 KB XMA packet. Header: frame count (6, unused), bit offset of the first frame after
// the header (15), metadata (3), packet skip (8). Each frame starts with its length in bits (15, including
// the prefix); 0x7FFF marks padding. A frame that runs past the packet end continues after the header of the
// stream's next packet.
void decode_packet(XmaContext& x, const uint8_t* data) {
    x.packets++;
    g_xma_packets++;
    if (g_xma_trace && x.packets <= 64) {  // raw packets for offline checks
        char name[64];
        snprintf(name, sizeof(name), "xma_%08X.bin", x.guest);
        if (FILE* f = fopen(name, x.packets == 1 ? "wb" : "ab")) fwrite(data, 1, kPacketBytes, f), fclose(f);
    }
    const BitReader br{data};
    const uint32_t first = br.read(6, 15);
    uint32_t pos = 32;
    if (x.in_frame) {
        // the first `first` bits after the header finish the frame carried over from the previous packet
        uint32_t avail = std::min(first, kPacketBits - 32);
        if (!x.frame_len) {  // its length prefix was split too
            const uint32_t n = std::min(avail, 15 - x.frame.bits);
            x.frame.copy(data, pos, n), pos += n, avail -= n;
            if (x.frame.bits >= 15) x.frame_len = BitReader{x.frame.buf.data()}.read(0, 15);
        }
        if (x.frame_len) {
            const uint32_t n = std::min(avail, x.frame_len > x.frame.bits ? x.frame_len - x.frame.bits : 0u);
            x.frame.copy(data, pos, n), pos += n;
        }
        if (x.frame_len >= 15 && x.frame_len != 0x7FFF && x.frame.bits >= x.frame_len) {
            decode_frame(x);
            x.frame.clear(), x.frame_len = 0, x.in_frame = false;
        } else if (first < kPacketBits - 32 || (x.frame_len && (x.frame_len < 15 || x.frame_len == 0x7FFF))) {
            x.frame.clear(), x.frame_len = 0, x.in_frame = false;  // inconsistent: drop the partial frame
        } else {
            return;  // the whole packet continued the frame
        }
    }
    pos = 32 + first;
    // (the 6-bit field in the header is not the number of frames in the packet: walk the length prefixes)
    while (pos < kPacketBits) {
        if (kPacketBits - pos < 15) {  // the length prefix itself is split
            x.frame.clear();
            x.frame.copy(data, pos, kPacketBits - pos);
            x.frame_len = 0, x.in_frame = true;
            return;
        }
        const uint32_t len = br.read(pos, 15);
        if (len == 0x7FFF || len < 15) break;
        x.frame.clear();
        if (pos + len <= kPacketBits) {
            x.frame.copy(data, pos, len);
            x.frame_len = len;
            decode_frame(x);
            x.frame.clear(), x.frame_len = 0;
            pos += len;
        } else {
            x.frame.copy(data, pos, kPacketBits - pos);
            x.frame_len = len, x.in_frame = true;
            return;
        }
    }
}

// Marks the current input buffer used up and moves on to the other one.
void finish_buffer(uint32_t c, uint32_t cur) {
    xset(c, 0, 1u << (20 + cur), 0);
    xset(c, 4, 1u << 31, (cur ^ 1) << 31);
    xset(c, 2, 0x03FFFFFF, 0);
}

// Sends the next packet of the current input buffer to the decoder. Returns false when no input is left.
bool feed(XmaContext& x, uint32_t c) {
    for (int attempt = 0; attempt < 3; attempt++) {
        const uint32_t d0 = xr(c, 0), d1 = xr(c, 1), d4 = xr(c, 4);
        const uint32_t cur = d4 >> 31;
        const uint32_t valid_bit = 1u << (20 + cur), other_bit = 1u << (21 - cur);
        if (!(d0 & valid_bit)) {
            if (!(d0 & other_bit)) return false;
            xset(c, 4, 1u << 31, (cur ^ 1) << 31);  // only the other buffer is ready: switch to it
            xset(c, 2, 0x03FFFFFF, 0);
            continue;
        }
        const uint32_t count = cur ? (d1 & 0xFFF) : (d0 & 0xFFF);
        const uint32_t ptr = xr(c, cur ? 6 : 5);
        const uint32_t packet = (xr(c, 2) & 0x03FFFFFF) / kPacketBits;
        if (!ptr || packet >= count) {
            finish_buffer(c, cur);
            continue;
        }
        const uint8_t* data = phys(ptr) + size_t(packet) * kPacketBytes;
        // packets of other streams interleaved in the same buffer are skipped (header byte 3)
        uint32_t next = packet + 1 + (data[3] == 0xFF ? count : data[3]);
        // loops: d3/d4 hold the loop start/end as bit offsets, d0 bits 12-19 the remaining count (255 = forever)
        const uint32_t loops = (d0 >> 12) & 0xFF, loop_end = xr(c, 4) & 0x03FFFFFF;
        bool looped = false;
        if (loops && loop_end && next * kPacketBits > loop_end) {
            next = (xr(c, 3) & 0x03FFFFFF) / kPacketBits;
            if (loops != 255) xset(c, 0, 0xFFu << 12, (loops - 1) << 12);
            looped = true;
        }
        decode_packet(x, data);
        if (looped) x.frame.clear(), x.frame_len = 0, x.in_frame = false;  // a frame does not continue across the jump
        if (next >= count) {
            finish_buffer(c, cur);
        } else {
            xset(c, 2, 0x03FFFFFF, next * kPacketBits);
        }
        return true;
    }
    return false;
}

void work(XmaContext& x) {
    const uint32_t c = x.guest;
    const uint32_t d1 = xr(c, 1);
    if (!(d1 >> 31)) return;  // output buffer not valid
    const uint32_t blocks = (xr(c, 0) >> 22) & 0x1F, out = xr(c, 7);
    if (!blocks || !out) return;
    static const int kRates[4] = {24000, 32000, 44100, 48000};
    const int channels = ((d1 >> 29) & 1) ? 2 : 1, rate = kRates[(d1 >> 27) & 3];
    if (channels != x.channels || rate != x.rate) {
#ifdef SWSBR_HAVE_FFMPEG
        open_decoder(x, channels, rate);
#else
        x.channels = channels, x.rate = rate;
#endif
        if (log_once_audio(0x100000000ull | (uint64_t(channels) << 20) | uint64_t(rate)))
            LOGI("XMA: decoding %d ch %d Hz", channels, rate);
    }
    uint8_t* ring = phys(out);
    constexpr size_t kBlockSamples = kBlockBytes / 2;
    for (;;) {
        const uint32_t write = (xr(c, 0) >> 27) & 0x1F, read = xr(c, 9) & 0x1F;
        if ((write + 1) % blocks == read) break;  // ring full (one block stays free so that full != empty)
        if (x.pcm.size() - x.pcm_pos < kBlockSamples) {
            if (x.pcm_pos) x.pcm.erase(x.pcm.begin(), x.pcm.begin() + ptrdiff_t(x.pcm_pos)), x.pcm_pos = 0;
            if (feed(x, c)) continue;
            if (x.pcm.empty()) break;  // no input: wait for the title to provide more
            x.pcm.resize(kBlockSamples, 0);  // pad the last partial block with silence
        }
        uint16_t* dst = reinterpret_cast<uint16_t*>(ring + size_t(write) * kBlockBytes);
        int peak = 0;
        for (size_t i = 0; i < kBlockSamples; i++) {
            const int16_t v = x.pcm[x.pcm_pos + i];
            peak = std::max(peak, std::abs(int(v)));
            dst[i] = _byteswap_ushort(uint16_t(v));
        }
        if (peak > g_xma_peak) g_xma_peak = peak;
        g_xma_blocks++;
        x.pcm_pos += kBlockSamples;
        xset(c, 0, 0x1Fu << 27, ((write + 1) % blocks) << 27);
    }
}

void xma_thread() {
    SetThreadDescription(GetCurrentThread(), L"XMA decoder");
    while (!g_shutdown) {
        {
            std::lock_guard lk(g_xma_lock);
            int active = 0;
            for (XmaContext* x : g_xma)
                if (x->enabled) work(*x), active++;
            static uint64_t last = GetTickCount64();
            if (GetTickCount64() - last > 10000) {
                last = GetTickCount64();
                LOGI("XMA: %zu contexts (%d enabled), %llu packets decoded, %llu blocks written, peak %d, %llu of %llu "
                     "samples clipped",
                     g_xma.size(), active, (unsigned long long)g_xma_packets.load(),
                     (unsigned long long)g_xma_blocks.load(), g_xma_peak.exchange(0),
                     (unsigned long long)g_xma_clipped.load(), (unsigned long long)g_xma_samples.load());
                if (GetEnvironmentVariableW(L"SWSBR_XMALOG", nullptr, 0))
                    for (XmaContext* x : g_xma)
                        if (x->enabled || x->packets)
                            LOGI("XMA   %08X en %d pk %llu pcm %zu | %08X %08X %08X %08X %08X in %08X %08X out %08X %08X",
                                 x->guest, int(x->enabled), (unsigned long long)x->packets, x->pcm.size() - x->pcm_pos,
                                 xr(x->guest, 0), xr(x->guest, 1), xr(x->guest, 2), xr(x->guest, 3),
                                 xr(x->guest, 4), xr(x->guest, 5), xr(x->guest, 6), xr(x->guest, 7),
                                 xr(x->guest, 9));
            }
        }
        Sleep(2);
    }
}

std::atomic<int> g_xma_trace_lines{0};
void trace(uint32_t lr, const char* fn, uint32_t c, uint32_t a = 0, uint32_t r = 0) {
    if (!g_xma_trace || g_xma_trace_lines++ > 600) return;
    LOGI("XMA call %s(%08X, %X) -> %X lr %08X | %08X %08X %08X %08X r%02X", fn, c, a, r, lr, xr(c, 0), xr(c, 1), xr(c, 2), xr(c, 4),
         xr(c, 9));
}

XmaContext* find_xma(uint32_t c) {
    for (XmaContext* x : g_xma)
        if (x->guest == c) return x;
    return nullptr;
}

}  // namespace

void audio_set_volume(float v) { g_output_volume = v; }

void audio_init() {
#ifdef SWSBR_HAVE_FFMPEG
    // the FFmpeg DLLs are delay-loaded: make sure they load before the first call into them
    g_ffmpeg = LoadLibraryW(L"avutil-60.dll") && LoadLibraryW(L"swresample-6.dll") && LoadLibraryW(L"avcodec-62.dll");
    if (g_ffmpeg) av_log_set_level(AV_LOG_ERROR), LOGI("XMA: decoding with FFmpeg %s", av_version_info());
    else LOGW("XMA: FFmpeg DLLs not found, XMA audio will be silent");
#else
    LOGW("XMA: built without FFmpeg, XMA audio will be silent");
#endif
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
    memset(mem::host(c), 0, 64);
    {
        std::lock_guard lk(g_xma_lock);
        auto* x = new XmaContext;
        x->guest = c;
        g_xma.push_back(x);
    }
    mem::w32(arg(ctx, 0), c);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(XMAReleaseContext) {
    std::lock_guard lk(g_xma_lock);
    for (auto it = g_xma.begin(); it != g_xma.end(); ++it)
        if ((*it)->guest == arg(ctx, 0)) {
            (*it)->release();
            delete *it;
            g_xma.erase(it);
            break;
        }
    ret(ctx, 0);
}
KFUNC(XMAInitializeContext) {
    // (context, XMA_CONTEXT_INIT*): { input0, input0 packets, input1, input1 packets, input read offset, output,
    //  output blocks, work buffer, subframe decode count, channel count (0 mono, 1 stereo), sample rate,
    //  loop start, loop end, loop count:8 loop subframe end:8 loop subframe skip:8 }
    const uint32_t c = arg(ctx, 0), init = arg(ctx, 1);
    std::lock_guard lk(g_xma_lock);
    auto to_phys = [](uint32_t v) { return v ? mem::to_physical(v) : 0u; };
    const uint32_t loop = mem::r32(init + 52);
    xw(c, 0, (mem::r32(init + 4) & 0xFFF) | ((loop >> 24) << 12) | ((mem::r32(init + 24) & 0x1F) << 22));
    xw(c, 1, (mem::r32(init + 12) & 0xFFF) | (((loop >> 16) & 7) << 14) | (((loop >> 8) & 7) << 17) |
                 ((mem::r32(init + 32) & 0xF) << 20) | ((mem::r32(init + 40) & 3) << 27) |
                 ((mem::r32(init + 36) >= 1 ? 1u : 0u) << 29));
    xw(c, 2, mem::r32(init + 16) & 0x03FFFFFF);
    xw(c, 3, mem::r32(init + 44) & 0x03FFFFFF);
    xw(c, 4, mem::r32(init + 48) & 0x03FFFFFF);
    xw(c, 5, to_phys(mem::r32(init + 0)));
    xw(c, 6, to_phys(mem::r32(init + 8)));
    xw(c, 7, to_phys(mem::r32(init + 20)));
    xw(c, 8, mem::r32(init + 28));
    for (int i = 9; i < 16; i++) xw(c, i, 0);
    if (XmaContext* x = find_xma(c)) {
        x->pcm.clear(), x->pcm_pos = 0;
        if (x->channels) x->reset_stream();
    }
    trace(uint32_t(ctx.lr), "XMAInitializeContext", c, init);
    ret(ctx, 0);
}
static void set_enabled(uint32_t c, bool e) {
    std::lock_guard lk(g_xma_lock);
    if (XmaContext* x = find_xma(c)) x->enabled = e;
}
KFUNC(XMAEnableContext) { set_enabled(arg(ctx, 0), true); trace(uint32_t(ctx.lr), "XMAEnableContext", arg(ctx, 0), arg(ctx, 1)); ret(ctx, 0); }
KFUNC(XMADisableContext) { set_enabled(arg(ctx, 0), false); trace(uint32_t(ctx.lr), "XMADisableContext", arg(ctx, 0), arg(ctx, 1)); ret(ctx, 0); }
KFUNC(XMAGetOutputBufferWriteOffset) { const uint32_t r = xr(arg(ctx, 0), 0) >> 27; trace(uint32_t(ctx.lr), "XMAGetOutputBufferWriteOffset", arg(ctx, 0), arg(ctx, 1), r); ret(ctx, r); }
KFUNC(XMASetOutputBufferReadOffset) { xset(arg(ctx, 0), 9, 0x1F, arg(ctx, 1) & 0x1F); trace(uint32_t(ctx.lr), "XMASetOutputBufferReadOffset", arg(ctx, 0), arg(ctx, 1)); ret(ctx, 0); }
KFUNC(XMAGetOutputBufferReadOffset) { const uint32_t r = xr(arg(ctx, 0), 9) & 0x1F; trace(uint32_t(ctx.lr), "XMAGetOutputBufferReadOffset", arg(ctx, 0), arg(ctx, 1), r); ret(ctx, r); }
KFUNC(XMASetOutputBufferValid) { xset(arg(ctx, 0), 1, 1u << 31, 1u << 31); trace(uint32_t(ctx.lr), "XMASetOutputBufferValid", arg(ctx, 0), arg(ctx, 1)); ret(ctx, 0); }
KFUNC(XMAIsOutputBufferValid) { const uint32_t r = (xr(arg(ctx, 0), 1) >> 31) & 1; trace(uint32_t(ctx.lr), "XMAIsOutputBufferValid", arg(ctx, 0), arg(ctx, 1), r); ret(ctx, r); }
KFUNC(XMASetInputBuffer0Valid) { xset(arg(ctx, 0), 0, 1u << 20, 1u << 20); trace(uint32_t(ctx.lr), "XMASetInputBuffer0Valid", arg(ctx, 0), arg(ctx, 1)); ret(ctx, 0); }
KFUNC(XMAIsInputBuffer0Valid) { const uint32_t r = (xr(arg(ctx, 0), 0) >> 20) & 1; trace(uint32_t(ctx.lr), "XMAIsInputBuffer0Valid", arg(ctx, 0), arg(ctx, 1), r); ret(ctx, r); }
KFUNC(XMASetInputBuffer1Valid) { xset(arg(ctx, 0), 0, 1u << 21, 1u << 21); trace(uint32_t(ctx.lr), "XMASetInputBuffer1Valid", arg(ctx, 0), arg(ctx, 1)); ret(ctx, 0); }
KFUNC(XMAIsInputBuffer1Valid) { const uint32_t r = (xr(arg(ctx, 0), 0) >> 21) & 1; trace(uint32_t(ctx.lr), "XMAIsInputBuffer1Valid", arg(ctx, 0), arg(ctx, 1), r); ret(ctx, r); }
