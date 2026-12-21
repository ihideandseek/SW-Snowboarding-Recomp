// sws: unattended-test helpers. Nothing here does anything unless its SWS_* environment variable is set
// (tools\Auto-SWS.ps1 and tools\run.ps1 set them).
//
//   SWS_AUTOPAD     scripted pad for player 1, OR-ed into what the game reads from XInputGetState.
//                   Entries separated by ';':   T1-T2:TOKENS        hold from T1 to T2 seconds after start
//                                               T1-T2/P:TOKENS      tap (0.25 s) every P seconds between T1 and T2
//                   TOKENS joined by '+': A B X Y START BACK LB RB L3 R3 UP DOWN LEFT RIGHT LT RT
//                                         LSU LSD LSL LSR RSU RSD RSL RSR (sticks pushed fully)
//                   Example: 5-60/2:A;20-25/1:START;70-600:LSU
//   SWS_XMA_DIAG    N = log the state of every active XMA voice every N seconds (1 if not a number). For the music cut-outs.
//   SWS_AUDIO_DIAG  1 = audio layer logging at debug level.
//
// Pad hook addresses (default.xex sha1 7C8D0274): XamInputGetState import thunk 0x82F8AFEC;
//   sub_829CEF10(user, state*)        = XInputGetState   (sets flags = 1, tail-calls the import)
//   sub_829CEF08(user, flags, state*) = the import called directly
#include "sws_mem.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/audio/audio_system.h>
#include <rex/audio/xma/decoder.h>
#include <rex/logging.h>
#include <rex/logging/macros.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

extern "C" void __imp__sub_829CEF10(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void __imp__sub_829CEF08(PPCContext& __restrict ctx, uint8_t* base);

namespace {
const auto g_t0 = std::chrono::steady_clock::now();

struct PadEntry { double t1 = 0, t2 = 0, period = 0; uint16_t buttons = 0; uint8_t lt = 0, rt = 0; int16_t lx = 0, ly = 0, rx = 0, ry = 0; };
std::vector<PadEntry> g_pad;
bool g_pad_on = false;
uint32_t g_packet = 1;
uint64_t g_last_sig = 0;

bool Token(const std::string& t, PadEntry& e) {
  struct B { const char* n; uint16_t v; };
  static const B bs[] = {{"UP", 0x0001}, {"DOWN", 0x0002}, {"LEFT", 0x0004}, {"RIGHT", 0x0008}, {"START", 0x0010}, {"BACK", 0x0020},
                         {"L3", 0x0040}, {"R3", 0x0080}, {"LB", 0x0100}, {"RB", 0x0200}, {"A", 0x1000}, {"B", 0x2000}, {"X", 0x4000}, {"Y", 0x8000}};
  for (const B& b : bs) if (t == b.n) { e.buttons |= b.v; return true; }
  if (t == "LT") { e.lt = 255; return true; }
  if (t == "RT") { e.rt = 255; return true; }
  if (t == "LSU") { e.ly = 32767; return true; }
  if (t == "LSD") { e.ly = -32767; return true; }
  if (t == "LSL") { e.lx = -32767; return true; }
  if (t == "LSR") { e.lx = 32767; return true; }
  if (t == "RSU") { e.ry = 32767; return true; }
  if (t == "RSD") { e.ry = -32767; return true; }
  if (t == "RSL") { e.rx = -32767; return true; }
  if (t == "RSR") { e.rx = 32767; return true; }
  return false;
}
void ParsePad(const char* s) {
  std::string all = s ? s : "";
  size_t pos = 0;
  while (pos < all.size()) {
    size_t end = all.find(';', pos); if (end == std::string::npos) end = all.size();
    const std::string item = all.substr(pos, end - pos); pos = end + 1;
    const size_t colon = item.find(':');
    if (colon == std::string::npos) continue;
    PadEntry e;
    double a = 0, b = 0, p = 0;
    const std::string when = item.substr(0, colon);
    const int got = std::sscanf(when.c_str(), "%lf-%lf/%lf", &a, &b, &p);
    if (got < 2) continue;
    e.t1 = a; e.t2 = b; e.period = got >= 3 ? p : 0;
    std::string toks = item.substr(colon + 1); bool ok = true; size_t q = 0;
    while (q <= toks.size()) {
      size_t plus = toks.find('+', q); if (plus == std::string::npos) plus = toks.size();
      if (plus > q && !Token(toks.substr(q, plus - q), e)) ok = false;
      q = plus + 1;
    }
    if (ok) g_pad.push_back(e); else REXLOG_WARN("sws autopad: bad entry '{}'", item);
  }
  g_pad_on = !g_pad.empty();
  REXLOG_INFO("sws autopad: {} entries", g_pad.size());
}
// OR the script into the XINPUT_STATE the game just read (guest layout: +0 packet u32, +4 buttons u16, +6 LT, +7 RT, +8 LX LY RX RY s16).
void ApplyPad(PPCContext& ctx, uint8_t* base, uint32_t user, uint32_t state) {
  if (ctx.r3.u32 == 0 && Readable(base, state, 16)) {   // button remapping (CONTROLS tab), every pad
    uint16_t b = Rd16(base, state + 4); uint8_t lt = base[state + 6], rt = base[state + 7];
    SwsRemapPad(b, lt, rt);
    Wr16(base, state + 4, b); base[state + 6] = lt; base[state + 7] = rt;
  }
  if (!g_pad_on || user != 0 || !Readable(base, state, 16)) return;
  if (ctx.r3.u32 != 0) { std::memset(base + state, 0, 16); ctx.r3.u64 = 0; }   // no real pad: report a connected, idle one
  const double t = SwsNow();
  PadEntry sum;
  for (const PadEntry& e : g_pad) {
    if (t < e.t1 || t >= e.t2) continue;
    if (e.period > 0) { const double ph = std::fmod(t - e.t1, e.period); if (ph >= 0.25 || ph >= e.period * 0.5) continue; }
    sum.buttons |= e.buttons; if (e.lt) sum.lt = e.lt; if (e.rt) sum.rt = e.rt;
    if (e.lx) sum.lx = e.lx; if (e.ly) sum.ly = e.ly; if (e.rx) sum.rx = e.rx; if (e.ry) sum.ry = e.ry;
  }
  const uint64_t sig = uint64_t(sum.buttons) | (uint64_t(sum.lt) << 16) | (uint64_t(sum.rt) << 24) | (uint64_t(uint16_t(sum.lx)) << 32) | (uint64_t(uint16_t(sum.ly)) << 48);
  if (sig != g_last_sig) { g_last_sig = sig; ++g_packet; }
  Wr32(base, state, Rd32(base, state) + g_packet);
  Wr16(base, state + 4, uint16_t(Rd16(base, state + 4) | sum.buttons));
  if (sum.lt) base[state + 6] = sum.lt;
  if (sum.rt) base[state + 7] = sum.rt;
  if (sum.lx) Wr16(base, state + 8, uint16_t(sum.lx));
  if (sum.ly) Wr16(base, state + 10, uint16_t(sum.ly));
  if (sum.rx) Wr16(base, state + 12, uint16_t(sum.rx));
  if (sum.ry) Wr16(base, state + 14, uint16_t(sum.ry));
}

std::atomic<bool> g_xma_warned{false};

// ---- streamed sounds: the game's own feed throttle (2026-12-06) ----
// The game's XMA stream object (allocated in sub_82EC15D8; serviced every millisecond by sub_82EC0710 on its own thread):
//   +0x004 state (0 = running)            +0x124 packets handed to the decoder      +0x130 "no more data" flag
//   +0x1B8 samples it expects from the packets handed over so far (per-packet counts from the stream's table, sub_82EC51E8)
//   +0x1BC samples the mixer has pulled from the stream (sub_82EC1D50)
//   +0x1D0 which of the two decoder input buffers it fills next (strictly alternating)
//   +0x1A4 its XMA service record: +0 {context handle, enabled}, +8 the XMA context, +0xC callback sub_82EC1440, +0x10 this
// sub_82EC12C8 (FillPacket) refuses to hand over another packet while  +0x1B8 - +0x1BC >= 0xF00  (after the first two).
// On the console that keeps the decoder's 15-block output ring from overflowing. Here about 2650 samples stay held back
// between the decoder and the mixer for the whole life of a stream (measured: flat, it does not grow), which leaves only
// about 1180 samples of headroom under 0xF00. When a packet ends with more than that still inside the decoder (which
// needs the next packet to emit it) the throttle closes and nothing can open it again: the same stream stops at the same
// place every session (music after 20-60 s, ambience loops after one pass).
// Until the held-back samples are found in the decoder: when the throttle is closed, the mixer has pulled nothing for
// 0.25 s and the decoder has released both input buffers (so nothing is on its way), write the difference off
// (+0x1BC = +0x1B8). Costs a gap of about a quarter second. SWS_DARE_FIX=0 turns it off.
struct DareStream { uint32_t obj = 0, last_b = 0, last_pk = 0, win_min = 0xFFFFFFFFu, forgiven = 0, written_off = 0; double t_b = 0, win_t = 0, t0 = 0, t_fed = 0; bool starve_logged = false; };
DareStream g_dare[128];
bool g_dare_fix = true, g_dare_diag = false;
std::atomic<uint32_t> g_dare_total{0};
std::mutex g_dare_mu;      // the table below is normally touched by the game's one stream thread; the lock makes that a fact
DareStream* DareSlot(uint8_t* base, uint32_t obj, double t) {
  DareStream* free_slot = nullptr; DareStream* oldest = &g_dare[0];
  for (auto& s : g_dare) {
    if (s.obj == obj) return &s;
    if (!s.obj && !free_slot) free_slot = &s;
    if (s.t_b < oldest->t_b) oldest = &s;
  }
  if (!Readable(base, obj, 0x1D4)) return nullptr;
  DareStream* s = free_slot ? free_slot : oldest;
  *s = DareStream{}; s->obj = obj; s->t0 = s->t_b = s->win_t = s->t_fed = t;
  return s;
}
}  // namespace

extern "C" void __imp__sub_82EC12C8(PPCContext& __restrict ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82EC12C8) {   // FillPacket(stream* this, slot): 1 = packet handed to the decoder
  const uint32_t obj = ctx.r3.u32; const double t = SwsNow();
  std::unique_lock<std::mutex> lk(g_dare_mu);
  if (DareStream* s = DareSlot(base, obj, t)) {
    const uint32_t state = Rd32(base, obj + 4), end = Rd32(base, obj + 0x130), pk = Rd32(base, obj + 0x124);
    const uint32_t a = Rd32(base, obj + 0x1B8), b = Rd32(base, obj + 0x1BC);
    if (pk < s->last_pk) { const uint32_t o = s->obj; *s = DareStream{}; s->obj = o; s->t0 = s->t_b = s->win_t = s->t_fed = t; }   // object reused
    s->last_pk = pk;
    const uint32_t owed = a > b ? a - b : 0;
    if (owed < s->win_min) s->win_min = owed;
    if (t - s->win_t >= 5.0) {
      if (g_dare_diag && s->win_min != 0xFFFFFFFFu)
        REXLOG_INFO("sws dare: stream {:08X} age {:.0f} s packets {} lowest owed in 5 s {} written off {} ({}x)", obj, t - s->t0, pk, s->win_min, s->written_off, s->forgiven);
      s->win_t = t; s->win_min = 0xFFFFFFFFu;
    }
    const bool blocked = state == 0 && end == 0 && pk >= 2 && owed >= 0xF00;
    if (!blocked || b != s->last_b) { s->last_b = b; s->t_b = t; }
    else if (g_dare_fix && t - s->t_b >= 0.25) {
      // Only when the decoder has nothing left to decode: both of its input buffers released (needs the split-frame carry
      // in the SDK, which releases a buffer when its bits are used up). A paused stream keeps a valid buffer and is left alone.
      const uint32_t svc = Rd32(base, obj + 0x1A4);                                   // the XMA service record (sub_82EB5340)
      const uint32_t xma = Readable(base, svc, 0x18) ? Rd32(base, svc + 8) : 0;       // its XMA context
      const bool drained = xma && Readable(base, xma, 64) && ((Rd32(base, xma) >> 20) & 3) == 0;
      if (!drained) { s->t_b = t - 0.2; }                                             // look again in 50 ms
      else {
        Wr32(base, obj + 0x1BC, a);
        ++s->forgiven; s->written_off += owed; s->last_b = a; s->t_b = t;
        const uint32_t n = ++g_dare_total;
        if (n <= 40 || (n % 50) == 0)
          REXLOG_INFO("sws dare: stream {:08X} stopped feeding its decoder after {} packets ({:.0f} s): {} samples owed, none arriving. Written off (#{} for this stream, {} in all)", obj, pk, t - s->t0, owed, s->forgiven, n);
      }
    }
    lk.unlock();                       // never hold the lock across the game's own code
    __imp__sub_82EC12C8(ctx, base);
    lk.lock();
    if (s->obj != obj) return;         // the slot was given to another stream meanwhile
    // Which of the game's own reasons keeps a stream unfed: state, the "no more data" flag, or the throttle.
    if (ctx.r3.u32 != 0) { s->t_fed = t; s->starve_logged = false; }
    else if (g_dare_diag && !s->starve_logged && t - s->t_fed >= 2.0) {
      s->starve_logged = true;
      const uint32_t tbl = Rd32(base, obj + 0x128);
      const uint32_t total = Readable(base, tbl, 8) ? Rd32(base, tbl + 4) : 0;
      const uint32_t a2 = Rd32(base, obj + 0x1B8), b2 = Rd32(base, obj + 0x1BC);
      REXLOG_INFO("sws dare: stream {:08X} asked for a packet for 2 s and got none: state {} no-more-data {} packets {}/{} expected {} pulled {} (owed {}) age {:.0f} s",
                  obj, Rd32(base, obj + 4), Rd32(base, obj + 0x130), Rd32(base, obj + 0x124), total, a2, b2, a2 > b2 ? a2 - b2 : 0, t - s->t0);
    }
    return;
  }
  lk.unlock();
  __imp__sub_82EC12C8(ctx, base);
}

double SwsNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count(); }

extern "C" REX_FUNC(sub_829CEF10) {   // XInputGetState(user, state*)
  const uint32_t user = ctx.r3.u32, state = ctx.r4.u32;
  __imp__sub_829CEF10(ctx, base);
  ApplyPad(ctx, base, user, state);
}
extern "C" REX_FUNC(sub_829CEF08) {   // XamInputGetState(user, flags, state*)
  const uint32_t user = ctx.r3.u32, state = ctx.r5.u32;
  __imp__sub_829CEF08(ctx, base);
  ApplyPad(ctx, base, user, state);
}

// One log line listing every XMA voice that has an input buffer. Fields per voice (XMA_CONTEXT_DATA, 64 bytes, big-endian):
//   id  v<in0 valid><in1 valid>  o<output valid>  c<current buffer>  r<input read offset, bits>  p<packets in0>/<in1>
//   w<output write offset>/<output read offset> b<output block count>  l<loop count>  s<1 = stereo>  e<error status>
void BsDumpThreads(const char* tag);   // crash_trace.cpp
void SwsXmaSnapshot(const char* why) {
  // Stall detector: a streamed voice (one packet per input buffer) that has a valid input buffer and has not moved its
  // read position for 10 s. Logged once per episode; the first two episodes also write every thread's stack, which
  // shows what the game's stream feeder is waiting on.
  static uint64_t s_key[320]; static double s_since[320]; static bool s_reported[320]; static int s_dumps = 0;
  static std::mutex s_mu;            // called from the sampler thread and from the menu's "mark" item
  std::lock_guard<std::mutex> s_lk(s_mu);
  bool want_dump = false;
  auto* rt = rex::Runtime::instance();
  if (!rt) return;
  auto* as = static_cast<rex::audio::AudioSystem*>(rt->audio_system());
  auto* dec = as ? as->xma_decoder() : nullptr;
  if (!dec) return;
  uint8_t* base = rt->virtual_membase();
  const uint32_t phys = dec->context_array_ptr();
  const uint32_t va = 0xA0000000u + phys;   // physical memory is mirrored at 0xA0000000
  if (!phys || phys >= 0x20000000u || !Readable(base, va, 320 * 64)) {
    if (!g_xma_warned.exchange(true)) REXLOG_WARN("sws xma: context array not readable (phys {:08X})", phys);
    return;
  }
  std::string line; int n = 0; char b[160];
  for (int i = 0; i < 320; ++i) {
    const uint32_t c = va + i * 64;
    const uint32_t d0 = Rd32(base, c), d1 = Rd32(base, c + 4), d2 = Rd32(base, c + 8), d4 = Rd32(base, c + 16);
    const uint32_t in0 = Rd32(base, c + 20), in1 = Rd32(base, c + 24), d9 = Rd32(base, c + 36);
    if (!in0 && !in1) continue;
    ++n;
    // d<subframe decode count>+<output padding blocks> added 2026-12-06 (the decoder's write granularity and reserve)
    std::snprintf(b, sizeof(b), " [%d v%u%u o%u c%u r%u p%u/%u w%u/%u b%u l%u s%u e%u d%u+%u]", i, (d0 >> 20) & 1, (d0 >> 21) & 1, (d1 >> 31) & 1,
                  (d4 >> 31) & 1, d2 & 0x3FFFFFF, d0 & 0xFFF, d1 & 0xFFF, (d0 >> 27) & 31, d9 & 31, (d0 >> 22) & 31, (d0 >> 12) & 0xFF,
                  (d1 >> 29) & 1, (d2 >> 26) & 31, (d1 >> 20) & 15, (d1 >> 24) & 7);
    line += b;
    const bool streamed = (d0 & 0xFFF) <= 1 && (d1 & 0xFFF) <= 1 && ((d0 >> 20) & 3) != 0;
    const uint64_t key = uint64_t(d2 & 0x3FFFFFF) | (uint64_t((d0 >> 20) & 3) << 26) | (uint64_t((d4 >> 31) & 1) << 28) |
                         (uint64_t(in0 ^ (in1 * 31u)) << 32);
    const double now = SwsNow();
    if (!streamed || key != s_key[i]) { s_key[i] = key; s_since[i] = now; s_reported[i] = false; }
    else if (!s_reported[i] && now - s_since[i] >= 10.0) {
      s_reported[i] = true;
      REXLOG_INFO("sws xma STALL voice {}: valid input, read position unchanged for {:.0f} s -{}", i, now - s_since[i], b);
      if (s_dumps < 2) { ++s_dumps; want_dump = true; }
    }
  }
  if (want_dump) BsDumpThreads("xmastall");
  REXLOG_INFO("sws xma {} t={:.1f} n={}{}", why, SwsNow(), n, line);
}

// Called from OnPostInitLogging (logging exists, the runtime does not yet).
void SwsAutoInit() {
  if (const char* d = std::getenv("SWS_AUDIO_DIAG"); d && d[0] == '1') {
    if (auto* l = rex::GetLoggerRaw(rex::log::apu())) l->set_level(spdlog::level::debug);
    REXLOG_INFO("sws: SWS_AUDIO_DIAG on - audio logging at debug");
  }
  if (const char* p = std::getenv("SWS_AUTOPAD"); p && p[0]) ParsePad(p);
  if (const char* f = std::getenv("SWS_DARE_FIX"); f && f[0] == '0') g_dare_fix = false;
  if (const char* x = std::getenv("SWS_XMA_DIAG"); x && x[0]) g_dare_diag = true;
  REXLOG_INFO("sws: stream feed throttle write-off {} (SWS_DARE_FIX)", g_dare_fix ? "on" : "off");
}
// Called from OnPostSetup (the runtime exists).
void SwsAutoStart() {
  if (const char* x = std::getenv("SWS_XMA_DIAG"); x && x[0]) {
    int every = std::atoi(x); if (every < 1) every = 1;
    std::thread([every] {
      for (;;) { std::this_thread::sleep_for(std::chrono::seconds(every)); SwsXmaSnapshot("tick"); }
    }).detach();
    REXLOG_INFO("sws: SWS_XMA_DIAG on - XMA voices logged every {} s", every);
  }
}
