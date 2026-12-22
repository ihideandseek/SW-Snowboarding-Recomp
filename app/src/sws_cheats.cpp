// sws: in-game recomp menu (cheats, quit). START+BACK, L3+R3 (both stick clicks) or F9 toggles. While open the game gets
// no pad input. Drawn in the style of the game's own menus.
// D-pad / arrows: move   A / Enter: use   B / Esc: close.
// Menu shell ported from the TFU2 recomp (same input gate, same XInput read).
//
// What it does and how each address was found (all static, docs\STATUS.md 2026-12-06):
//   Money        float at *(0x8325DCB4)+0x18. sub_829A4088 (AddCurrency) does  cur = lfs 0x18(p); cur += f1; stfs  and then
//                builds a CurrencyAmountChangedEvent (sub_829A4150). VERIFIED in game.
//   Locked items UnlockableManager singleton at *(0x8325E2B8) (stored by its constructor sub_82909670). this+8 = 32 entries of
//                8 bytes: +0 pointer to the unlockable (id at +0xC), +4 one byte "locked". The game's own UnlockItemEvent handler
//                (sub_82909A58) clears that byte; "Unlock all" does the same for every real entry (13 on the retail disc).
//   Focus powers FocusComponent (vtable 0x8213B230): +0x24 one byte, bits 1/2/4/8 = enabled abilities; +0x1C focus amount (float);
//                +0x98 dirty byte. The game's ToggleFocusAbilityEvent handler (sub_827E0720) ORs the event's bit into +0x24.
//                sub_827E0B68 copies +0x24 and +0x1C into the save block *(0x8325E2A0) (+8 mask u32, +0xC amount float) for the
//                local rider only, and sub_827DF8B0 loads them back when the rider is created. So: OR the bits into the save block
//                (survives a reload) and into the live component (takes effect now).
//   Condition hooks: slot 37 of every *ConditionClip vtable is Evaluate() -> bool (AlwaysTrueConditionClip's is "li r3,1; blr").
//                sub_8290A488 ItemUnlockedConditionClip, sub_829547C8 MountainAvailableConditionClip,
//                sub_8299E5E8 RequirementConditionClip (returns its cached "met" byte at this+0xA0).
//
//   Out of bounds (challenges): the competition rules object keeps a countdown at this+0x10 (start, end, paused: 3 x u64).
//                sub_82943D78(this, bool out, f1, f2) starts it when the rider leaves the course (this+0x35 = 1) and stops it
//                when he comes back; sub_82945A98 (per frame) sends CompetitionOutOfBoundsEvent(true) for the warning and
//                aborts the challenge (sub_829456C8, reason 8) when the countdown runs out. "No countdown" turns every
//                "left the course" call into "back on course" and stops a countdown that is already running.
//   Kill request sub_829781F0(this): sets the rider blackboard byte (ctx+0x270+0x3A7) that sub_82738A10 turns into a DyingEvent
//                (the fall / scream / respawn sequence). What raises it (pits, world edge, ...) is NOT known yet: every call is
//                counted and logged, and "Ignore kill requests" drops them. UNVERIFIED in game.
//   Power controls: the on-screen list comes from the PS3 manual (Square = Focus, Cross = Power Shove) mapped to the 360 pad.
//                To confirm them the SetFocus hook records which buttons are held whenever the game spends focus, shows that
//                on screen and logs it ("sws focus: spending ...").
//
//   Rider physics (2026-12-06, second pass): a rider is NOT a RigidBodyComponent (the first uphill-boost build looked for
//                one and found none: run_20261206_150442.log). The rider's BoardComponent (type hash 0xB85C1DF5, a
//                PhysicComponent, size 0x4E0) runs its own integrator: velocity is the vector at +0x450, sub_827401C0 applies the
//                forces to it and sub_82741028 scales it down to the top speed (float at *(0x8325E270)+0x70), sweeps the Havok
//                body at +0x280 along it and copies it into that body. So the velocity to change is BoardComponent+0x450.
//   Uphill boost: while Focus is on and the left stick is pushed forward, speed is added to BoardComponent+0x450 along the
//                direction of travel (slow or standing: the way the rider faces), up to a cap below the game's top speed.
//                It runs in a hook on the board's own update, sub_82745468 (vtable slot 48), once per physics step.
//                VERIFIED 2026-12-06 15:52 (run_20261206_155039.log): 16 s of climbing at 30 m/s. While climbing the
//                heading drifted round until it pointed downhill again (the push followed the velocity, and gravity bends
//                any traverse downhill). "Heading hold": once a boost is going up, the heading is kept; the left stick
//                turns it (left / right) and the horizontal part of the velocity is turned onto it every step.
//                WRONG, second build: it ran from the FocusComponent sync hook, which fires only when the focus amount
//                or mask changes (every ~4 s while boosting, run_20261206_154006.log: 10 pushes in 100 s), not 40 times
//                a second as assumed.
//   Other riders: SWNPCHerderManager (vtable 0x82140D18, update sub_828DC848) keeps three pools of 0x20 bytes at this+0x54:
//                +0 how many the game wants, +4 most spawns per update, +0xC / +0x10 the live members (pointer array, count in
//                the top 14 bits), +0x1C enabled. Pool 0 is the one the nav-mesh regions spawn into (sub_828D7388 ->
//                sub_828DE198 -> sub_828DE848 appends to this+0x60) and the one the game shrinks by the number of online
//                players: the free riders. "2x riders" multiplies pool 0's wanted count. A member is 0x40 bytes: +0x14 state
//                (3 and 4: no entity), +0x2C the entity.
//   Force Push:  what a snowball hit does, for every herder member within range: a DamageEvent (pool getter sub_827C7248,
//                +0xC handle of the thrower, +0x10 direction, +0x20 type 2 = snowball, +0x24 handle of the victim) queued
//                with sub_822B3858(*(0x8325DCEC), event, receiver), receiver = behaviour+0x2CC (or TargetComponent+0x24).
//                This is the game's own local snowball path (sub_8298D8C0); its handler sub_82977B48 starts the hit
//                reaction. On top of that the victim's BoardComponent velocity is set away from the player and upward, and
//                held for a quarter of a second. Whether the reaction keeps that velocity is NOT known: the log records how
//                far each rider moved ("sws push: ...").
//
// Settings are kept in sws_cheats.cfg next to sws.exe (written whenever a menu item is used). Without that file every
// cheat is off (a fresh install plays as the retail game); the on-screen controls list is off too.
// Force Push: click the right stick (short press) or F7, while Focus is on.
// Unattended runs: SWS_CHEAT=money,unlock,powers,focus,req,oob,nodeath,hud  applies those as soon as they are available;
//                  SWS_STATUS=N logs one status line every N seconds.
#include "sws_mem.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/input/input_system.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>

void SwsXmaSnapshot(const char* why);   // sws_auto.cpp
void BsDumpThreads(const char* tag);    // crash_trace.cpp

extern "C" void __imp__sub_8290A488(PPCContext& __restrict ctx, uint8_t* base);   // ItemUnlockedConditionClip::Evaluate
extern "C" void __imp__sub_829547C8(PPCContext& __restrict ctx, uint8_t* base);   // MountainAvailableConditionClip::Evaluate
extern "C" void __imp__sub_8299E5E8(PPCContext& __restrict ctx, uint8_t* base);   // RequirementConditionClip::Evaluate
extern "C" void __imp__sub_827E0B68(PPCContext& __restrict ctx, uint8_t* base);   // FocusComponent: publish mask + amount to the save block
extern "C" void __imp__sub_827E0028(PPCContext& __restrict ctx, uint8_t* base);   // FocusComponent::SetFocus(this, f1 = amount)
extern "C" void __imp__sub_82943D78(PPCContext& __restrict ctx, uint8_t* base);   // competition rules: SetOutOfBounds(this, bool out, f1, f2)
extern "C" void __imp__sub_82945A98(PPCContext& __restrict ctx, uint8_t* base);   // competition rules: out-of-bounds countdown, per frame
extern "C" void __imp__sub_82945BF0(PPCContext& __restrict ctx, uint8_t* base);   // competition rules: send CompetitionOutOfBoundsEvent(this, bool)
extern "C" void __imp__sub_829781F0(PPCContext& __restrict ctx, uint8_t* base);   // rider behaviour: kill request (-> DyingEvent)
extern "C" void __imp__sub_82987150(PPCContext& __restrict ctx, uint8_t* base);   // menus: go to page (this, page id)
extern "C" void __imp__sub_827C8DC0(PPCContext& __restrict ctx, uint8_t* base);   // event pool: FocusToggleEvent
extern "C" void __imp__sub_827C8EC8(PPCContext& __restrict ctx, uint8_t* base);   // event pool: FocusActivationEvent
extern "C" void __imp__sub_827C72D0(PPCContext& __restrict ctx, uint8_t* base);   // event pool: FocusAbilityEvent
extern "C" void __imp__sub_821FCCC0(PPCContext& __restrict ctx, uint8_t* base);   // engine: mount name for a content package (this+4: 1 SAV, 2 DLC, else PUB)
extern "C" void __imp__sub_828DC848(PPCContext& __restrict ctx, uint8_t* base);   // SWNPCHerderManager::Update(this)
extern "C" void __imp__sub_827C7248(PPCContext& __restrict ctx, uint8_t* base);   // event pool: DamageEvent
extern "C" void __imp__sub_822E7C88(PPCContext& __restrict ctx, uint8_t* base);   // handle of an entity: (out*, entity), one reference taken
extern "C" void __imp__sub_822E80C0(PPCContext& __restrict ctx, uint8_t* base);   // assign a handle: (dst*, handle)
extern "C" void __imp__sub_821C1378(PPCContext& __restrict ctx, uint8_t* base);   // release a handle
extern "C" void __imp__sub_822B3858(PPCContext& __restrict ctx, uint8_t* base);   // queue an event: (queue, event, receiver)
extern "C" void __imp__sub_822E7860(PPCContext& __restrict ctx, uint8_t* base);   // world position of an entity: (out vec*, entity)
extern "C" void __imp__sub_82745468(PPCContext& __restrict ctx, uint8_t* base);   // BoardComponent: update, once per physics step
extern "C" void __imp__sub_82514EC0(PPCContext& __restrict ctx, uint8_t* base);   // world matrix of an entity's transform proxy (entity+0x50)
extern "C" void __imp__sub_825550C8(PPCContext& __restrict ctx, uint8_t* base);   // RagdollComponent constructor
extern "C" void __imp__sub_827A09E0(PPCContext& __restrict ctx, uint8_t* base);   // ControlledRagdollComponent constructor
extern "C" void __imp__sub_827C8218(PPCContext& __restrict ctx, uint8_t* base);   // event pool: BailingEvent

namespace {
constexpr uint32_t kProfilePtr   = 0x8325DCB4;   // -> object with the money float at +0x18
constexpr uint32_t kUnlockMgrPtr = 0x8325E2B8;   // -> UnlockableManager
constexpr uint32_t kSavePtr      = 0x8325E2A0;   // -> save block: +8 focus ability mask (u32), +0xC focus amount (float)
constexpr uint32_t kFocusVtable  = 0x8213B230;   // FocusComponent
constexpr uint8_t  kAllPowers    = 0x0F;         // the four ability bits the engine tests (1, 2, 4, 8)
constexpr uint32_t kSentinel     = 0xA5A5A5A5;

std::atomic<bool> g_open{false};
std::atomic<bool> g_started{false};                // a rider has been on a mountain: the save is loaded
std::atomic<bool> g_pass_items{false}, g_pass_mountains{false}, g_pass_requirements{false};
std::atomic<bool> g_keep_powers{false}, g_full_focus{false};
std::atomic<uint32_t> g_seen_items{0}, g_seen_mountains{0}, g_seen_requirements{0};
std::atomic<uint32_t> g_false_items{0}, g_false_mountains{0}, g_false_requirements{0};
std::atomic<uint32_t> g_rider_focus{0};          // the local rider's FocusComponent (learned in the sub_827E0B68 hook)
std::atomic<uint32_t> g_focus_syncs{0};
std::atomic<bool> g_no_oob{false}, g_no_death{false};
std::atomic<int> g_fps_limit{120};                 // frames per second, 0 = unlimited (the vblank clock the game waits for)
constexpr int kFpsLimits[] = {60, 90, 120, 144, 165, 240, 0, 30};
std::atomic<double> g_dlc_msg_t{-1.0e9};           // when the game's downloadable content button was last pressed
std::atomic<bool> g_fps_show{false};               // frame rate counter, top right
std::atomic<bool> g_mute{false}, g_mute_bg{false}, g_letterbox{true}, g_mnk_mouse{false};   // live SDK settings
std::atomic<int> g_mnk_sens{2};                   // index into kMouseSens

// ---- button remapping (CONTROLS tab) ----
// Physical button p reaches the game as button g_pmap[p]. Start and the d-pad are never remapped, so Start + Back
// always opens this menu, and the menu itself always reads the physical buttons. Applied in sws_auto.cpp's pad hook.
enum PadIn { kInA, kInB, kInX, kInY, kInLB, kInRB, kInLT, kInRT, kInL3, kInR3, kInBack, kPadIns };
constexpr uint16_t kInBit[kPadIns] = {0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0, 0, 0x0040, 0x0080, 0x0020};
std::atomic<uint8_t> g_pmap[kPadIns] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
std::atomic<bool> g_remap_on{false};               // anything not standard
std::atomic<int> g_labels{0};                      // button names: 0 Xbox, 1 PlayStation, 2 Switch
std::atomic<bool> g_rebuild_controls{false};       // the CONTROLS tab's names changed
constexpr double kMouseSens[] = {0.5, 0.75, 1.0, 1.5, 2.0, 3.0};
std::atomic<int> g_shader_overlay{1};             // shader building indicator: 0 off, 1 while building, 2 always
std::atomic<int> g_hud{0};                        // power-controls overlay: 0 off, 1 top left, 2 top right, 3 bottom left, 4 bottom right
std::atomic<uint32_t> g_oob_seen{0}, g_oob_blocked{0}, g_death_seen{0}, g_death_blocked{0};
std::atomic<float> g_use_rate{0.0f};              // focus change per second, averaged over half a second
std::atomic<int> g_evt_kind{-1};                  // last focus event the game raised: 0 toggle, 1 activation, 2 ability
std::atomic<uint32_t> g_evt_pad{0};               // pad snapshot (PadBits) at that event
std::atomic<double> g_evt_t{-1.0e9};
std::atomic<uint32_t> g_evt_count[3];
std::atomic<uint32_t> g_mounts[3];                // content packages the engine named: [0] saves, [1] DLC, [2] publisher
const char* const kEvtName[3] = {"Focus toggle", "Focus activation", "Focus ability"};
std::atomic<int> g_boost{0};                      // uphill boost: 0 off, 1 on, 2 strong
std::atomic<int> g_boost_state{0};                // 0 rider not seen, 1 no BoardComponent, 3 ready
std::atomic<uint32_t> g_boost_pushes{0};
std::atomic<uint32_t> g_rider_board{0};           // the local rider's BoardComponent (learned at the FocusComponent sync)
std::atomic<float> g_rider_speed{0.0f};
std::atomic<bool> g_boost_hold{true};             // uphill boost keeps the heading (steer with the stick)
std::atomic<bool> g_dev_log{false};               // SWS_STATUS or SWS_XMA_DIAG set (tools\run.ps1 does, Play.cmd does not): diagnostic log lines
std::atomic<bool> g_boost_climbing{false};
std::atomic<uint32_t> g_ragdolls{0}, g_ctl_ragdolls{0}, g_bails{0};   // diagnostics: ragdoll components created, bail events raised
std::atomic<int> g_riders{1};                     // other riders: 1 as the game wants, 2 twice as many, 3 three times
std::atomic<uint32_t> g_herd_orig{0}, g_herd_target{0}, g_herd_live{0};
std::atomic<int> g_push_power{0};                 // Force Push: 0 off, 1 on, 2 strong
std::atomic<double> g_push_req{-1.0e9}, g_push_t{-1.0e9};   // when it was asked for / when the last one went out
std::atomic<uint32_t> g_push_count{0}, g_push_seen{0}, g_push_hit{0}, g_push_nofocus{0};
inline uint64_t Rd64(uint8_t* base, uint32_t a) { return (uint64_t(Rd32(base, a)) << 32) | Rd32(base, a + 4); }
inline void Wr64(uint8_t* base, uint32_t a, uint64_t v) { Wr32(base, a, uint32_t(v >> 32)); Wr32(base, a + 4, uint32_t(v)); }

// ---- money ----
// Returns the guest address of the money float, or 0 when the profile object is not there yet / does not look like money.
uint32_t MoneyAddr(float* cur = nullptr) {
  uint8_t* base = SwsBase();
  if (!Readable(base, kProfilePtr, 4)) return 0;
  const uint32_t p = Rd32(base, kProfilePtr);
  if (!Readable(base, p, 0x20)) return 0;
  const float f = RdF(base, p + 0x18);
  if (!std::isfinite(f) || f < 0.0f || f > 2.0e9f) return 0;   // guard: wrong object -> do not write
  if (cur) *cur = f;
  return p + 0x18;
}
std::string MoneyText() {
  float v = 0;
  if (!MoneyAddr(&v)) return "not available yet (load into a mountain first)";
  std::string t = std::to_string((long long)(v));   // whole dollars, thousands separators
  for (int k = int(t.size()) - 3; k > 0; k -= 3) t.insert(size_t(k), ",");
  return "$" + t;
}
bool MoneyAdd(float d) {
  float f = 0; const uint32_t a = MoneyAddr(&f);
  if (!a) { REXLOG_WARN("sws cheats: money not available"); return false; }
  WrF(SwsBase(), a, f + d);
  REXLOG_INFO("sws cheats: money {} -> {}", f, f + d);
  return true;
}
bool MoneySet(float v) {
  float f = 0; const uint32_t a = MoneyAddr(&f);
  if (!a) { REXLOG_WARN("sws cheats: money not available"); return false; }
  WrF(SwsBase(), a, v);
  REXLOG_INFO("sws cheats: money {} -> {}", f, v);
  return true;
}

// ---- respect ----
// Total respect is a u32 at +0xC of the same SWGameplayManager (online respect +0x10). The game's award code
// (sub_829A4A20 / the one around 829A37F8) does gm+0xC += n and pays money for it; the "total respect" achievement
// (sub_828BB6B0) compares +0xC against its threshold. Per-mountain respect lives in four MapRespectData at +0x340.
uint32_t RespectAddr(uint32_t* cur = nullptr) {
  if (!MoneyAddr()) return 0;                       // same object; MoneyAddr checks it looks right
  uint8_t* base = SwsBase();
  const uint32_t a = Rd32(base, kProfilePtr) + 0xC, v = Rd32(base, a);
  if (v > 2000000000u) return 0;                    // guard: not a respect count
  if (cur) *cur = v;
  return a;
}
std::string RespectText() {
  uint32_t v = 0; char b[64];
  if (!RespectAddr(&v)) return "not available yet (load into a mountain first)";
  std::snprintf(b, sizeof(b), "%u", v);
  std::string s = b;                                // thousands separators
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
  return s;
}
bool RespectSet(uint32_t v) {
  uint32_t cur = 0; const uint32_t a = RespectAddr(&cur);
  if (!a) { REXLOG_WARN("sws cheats: respect not available"); return false; }
  Wr32(SwsBase(), a, v);
  REXLOG_INFO("sws cheats: respect {} -> {}", cur, v);
  return true;
}
bool RespectAdd(uint32_t d) { uint32_t cur = 0; return RespectAddr(&cur) && RespectSet(cur + d); }

// ---- locked items ----
struct LockInfo { int slots = 0, locked = 0; bool ok = false; };
LockInfo Locks(bool clear, bool log) {
  LockInfo r; uint8_t* base = SwsBase();
  if (!Readable(base, kUnlockMgrPtr, 4)) return r;
  const uint32_t mgr = Rd32(base, kUnlockMgrPtr);
  if (!Readable(base, mgr, 0x110)) return r;
  r.ok = true;
  for (int i = 0; i < 32; ++i) {
    const uint32_t e = mgr + 8 + i * 8, item = Rd32(base, e);
    if (!Readable(base, item, 0x10)) continue;
    const uint32_t id = Rd32(base, item + 0xC);
    if (!id) continue;                                   // unused slot (points at a shared empty object)
    ++r.slots;
    const uint8_t locked = base[e + 4];
    if (log) REXLOG_INFO("sws cheats: unlockable slot {:2d} item {:08X} id {:08X} locked {}", i, item, id, int(locked));
    if (locked) { ++r.locked; if (clear) base[e + 4] = 0; }
  }
  return r;
}
std::string LocksText() {
  const LockInfo r = Locks(false, false); char b[96];
  if (!r.ok) return "not available yet";
  std::snprintf(b, sizeof(b), "%d locked of %d", r.locked, r.slots); return b;
}

// ---- focus powers ----
uint32_t SaveBlock() {
  uint8_t* base = SwsBase();
  if (!Readable(base, kSavePtr, 4)) return 0;
  const uint32_t s = Rd32(base, kSavePtr);
  return Readable(base, s, 0x10) ? s : 0;
}
uint32_t Rider() {   // live FocusComponent of the local rider, or 0
  uint8_t* base = SwsBase(); const uint32_t c = g_rider_focus.load();
  return (c && Readable(base, c, 0x9C) && Rd32(base, c) == kFocusVtable) ? c : 0;
}
bool GivePowers() {
  uint8_t* base = SwsBase(); const uint32_t s = SaveBlock(), c = Rider();
  if (!s) { REXLOG_WARN("sws cheats: save block not available"); return false; }
  const uint32_t before = Rd32(base, s + 8);
  if (before != kSentinel) Wr32(base, s + 8, before | kAllPowers);
  if (c) { base[c + 0x24] |= kAllPowers; base[c + 0x98] = 1; }
  REXLOG_INFO("sws cheats: focus powers - save mask {:02X} -> {:02X}, rider {:08X} mask now {:02X}", before, before | kAllPowers, c,
              c ? int(base[c + 0x24]) : -1);
  return true;
}
std::string PowersText() {
  uint8_t* base = SwsBase(); const uint32_t s = SaveBlock(), c = Rider(); char b[160];
  if (!s) return "not available yet";
  if (c) std::snprintf(b, sizeof(b), "save %02X, rider %02X, focus %.1f", Rd32(base, s + 8) & 0xFF, int(base[c + 0x24]), RdF(base, c + 0x1C));
  else std::snprintf(b, sizeof(b), "save %02X, rider not seen yet (earn or spend focus once)", Rd32(base, s + 8) & 0xFF);
  return b;
}
std::string PowersOwnedText() {   // for the menu: how many of the four the save has
  uint8_t* base = SwsBase(); const uint32_t sb = SaveBlock();
  if (!sb) return "not available yet";
  int n = 0;
  for (uint32_t m = Rd32(base, sb + 8) & kAllPowers; m; m &= m - 1) ++n;
  return std::to_string(n) + " of 4";
}

void UnlockEverything() {
  MoneySet(9999999.0f);
  const LockInfo r = Locks(true, true);
  REXLOG_INFO("sws cheats: unlock everything - {} of {} items were locked", r.locked, r.slots);
  g_keep_powers = true;
  g_pass_items = true;        // "is this item unlocked" and "is this mountain available" always answer yes
  g_pass_mountains = true;
  GivePowers();
}

struct PadState { WORD buttons = 0; BYTE lt = 0, rt = 0; SHORT lx = 0, ly = 0; bool ok = false; };
PadState ReadPad() {
  struct XState { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
  using Fn = DWORD(WINAPI*)(DWORD, XState*);
  static Fn get = [] {
    for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"})
      if (HMODULE m = LoadLibraryA(dll)) if (auto f = GetProcAddress(m, "XInputGetState")) return reinterpret_cast<Fn>(f);
    return Fn(nullptr);
  }();
  PadState p;
  if (!get) return p;
  for (DWORD i = 0; i < 4; ++i) {
    XState s{};
    if (get(i, &s) != 0) continue;
    p.buttons |= s.buttons; p.ok = true;
    if (s.lt > p.lt) p.lt = s.lt;
    if (s.rt > p.rt) p.rt = s.rt;
    if (std::abs(int(s.lx)) > std::abs(int(p.lx))) p.lx = s.lx;
    if (std::abs(int(s.ly)) > std::abs(int(p.ly))) p.ly = s.ly;
  }
  return p;
}
// One word per pad: bits 0-15 the XInput buttons, 16 LT, 17 RT, 18-21 left stick up / down / left / right.
uint32_t PadBits(const PadState& p) {
  uint32_t b = p.buttons;
  if (p.lt > 60) b |= 1u << 16;
  if (p.rt > 60) b |= 1u << 17;
  if (p.ly > 16000) b |= 1u << 18;
  if (p.ly < -16000) b |= 1u << 19;
  if (p.lx < -16000) b |= 1u << 20;
  if (p.lx > 16000) b |= 1u << 21;
  return b;
}
std::string PadText(uint32_t b) {
  static const struct { uint32_t bit; const char* name; } k[] = {
    {0x4000, "X"}, {0x1000, "A"}, {0x2000, "B"}, {0x8000, "Y"}, {1u << 16, "LT"}, {1u << 17, "RT"}, {0x0100, "LB"}, {0x0200, "RB"},
    {1u << 18, "LS up"}, {1u << 19, "LS down"}, {1u << 20, "LS left"}, {1u << 21, "LS right"}, {0x0040, "L3"}, {0x0080, "R3"},
    {0x0001, "D-up"}, {0x0002, "D-down"}, {0x0004, "D-left"}, {0x0008, "D-right"}, {0x0010, "Start"}, {0x0020, "Back"}};
  std::string t;
  for (const auto& e : k) if (b & e.bit) { if (!t.empty()) t += " + "; t += e.name; }
  return t.empty() ? "nothing" : t;
}

// ---- button names and remapping ----
// Names by position: the bottom face button is A on Xbox, Cross on PlayStation and B on Switch.
const char* const kInName[3][kPadIns] = {
  {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "L3", "R3", "Back"},
  {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3", "R3", "Share"},
  {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "L-stick click", "R-stick click", "Minus"}};
const char* const kLabelSet[3] = {"Xbox", "PlayStation", "Switch"};
const char* StartName() { return g_labels.load() == 1 ? "Options" : g_labels.load() == 2 ? "Plus" : "Start"; }
const char* InName(int i) { return kInName[std::clamp(g_labels.load(), 0, 2)][i]; }
// The physical button that sends game button g (the first one, if several do); kPadIns if none.
int PhysFor(int g) { for (int p = 0; p < kPadIns; ++p) if (g_pmap[p].load() == g) return p; return kPadIns; }
const char* PhysName(int g) { const int p = PhysFor(g); return p < kPadIns ? InName(p) : "(none)"; }

struct Preset { const char* name; uint8_t map[kPadIns]; };
const Preset kPresets[] = {
  {"Standard", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}},
  {"A and B swapped", {1, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10}},
  {"X and Y swapped", {0, 1, 3, 2, 4, 5, 6, 7, 8, 9, 10}},
  {"Bumpers and triggers swapped", {0, 1, 2, 3, 6, 7, 4, 5, 8, 9, 10}},
};
int CurrentPreset() {
  for (int i = 0; i < int(std::size(kPresets)); ++i) {
    bool same = true;
    for (int p = 0; p < kPadIns; ++p) same = same && g_pmap[p].load() == kPresets[i].map[p];
    if (same) return i;
  }
  return -1;
}
void RemapChanged() { g_remap_on = CurrentPreset() != 0; }
void SetPreset(int i) { for (int p = 0; p < kPadIns; ++p) g_pmap[p] = kPresets[i].map[p]; RemapChanged(); }
std::string PresetText() {
  const int i = CurrentPreset();
  if (i < 0) return "Custom";
  if (i == 1 && g_labels.load() == 1) return "Cross and Circle swapped";
  if (i == 2 && g_labels.load() == 1) return "Square and Triangle swapped";
  if (i == 3 && g_labels.load() == 1) return "L1/R1 and L2/R2 swapped";
  if (i == 3 && g_labels.load() == 2) return "L/R and ZL/ZR swapped";
  if ((i == 1 || i == 2) && g_labels.load() == 2) return i == 1 ? "B and A swapped" : "Y and X swapped";
  return kPresets[i].name;
}
std::string RemapString() { std::string r; for (int p = 0; p < kPadIns; ++p) r += char('a' + g_pmap[p].load()); return r; }
void RemapFromString(const std::string& v) {
  if (v.size() != size_t(kPadIns)) return;
  for (char c : v) if (c < 'a' || c >= 'a' + kPadIns) return;
  for (int p = 0; p < kPadIns; ++p) g_pmap[p] = uint8_t(v[p] - 'a');
  RemapChanged();
}
// Called from the SetFocus hook (game thread) for the local rider: cur = focus now, want = what the game is about to set.
void FocusUse(float cur, float want) {
  static double win_t = 0.0, last_log = -1.0e9; static float win_sum = 0.0f;
  const double t = SwsNow(); const float d = want - cur;
  if (!std::isfinite(d)) return;
  win_sum += d;
  if (t - win_t >= 0.5) { g_use_rate = win_sum / float(t - win_t); win_sum = 0.0f; win_t = t; }
  // WRONG idea, removed: "focus drops = a power is used". The game takes 200 off every ~3.8 s whatever is held
  // (run_20261206_094644.log), so drops say nothing about the buttons. FocusEvent() below watches the events instead.
  if (g_dev_log && d < -0.5f && t - last_log >= 30.0) { last_log = t; REXLOG_INFO("sws focus: -{:.1f} tick (have {:.1f})", -d, cur); }
}
// Called from the event-pool hooks: the game is about to raise a focus event. Remember and log what is held.
void FocusEvent(int kind) {
  static std::atomic<double> last_t[3]; static std::atomic<uint32_t> last_pad[3];
  ++g_evt_count[kind];
  if (!g_hud.load() && !g_dev_log) return;           // nobody is looking: no pad read, no log line
  const double t = SwsNow();
  if (t - last_t[kind].load() < 0.2) return;         // at most 5 pad reads a second per kind
  const uint32_t pad = PadBits(ReadPad());
  const bool same = pad == last_pad[kind].load() && t - last_t[kind].load() < 5.0;
  last_t[kind] = t; last_pad[kind] = pad;
  g_evt_kind = kind; g_evt_pad = pad; g_evt_t = t;
  if (!same && g_dev_log) REXLOG_INFO("sws focus event: {} (#{}) while holding [{}]", kEvtName[kind], g_evt_count[kind].load(), PadText(pad));
}

// ---- engine objects ----
constexpr uint32_t kHashBoard = 0xB85C1DF5;        // BoardComponent: the rider's board physics
constexpr uint32_t kHashNpcBhv = 0x8E1D3852, kHashPlayerBhv = 0xD30C012A, kHashCharBhv = 0x6A68DE19;   // SWNPCBehavior, SWPlayerBehavior, SWCharacterBehavior
constexpr uint32_t kHashTarget = 0xB7A18863;       // TargetComponent
constexpr uint32_t kBoardVel = 0x450;              // BoardComponent: velocity, 4 floats
constexpr uint32_t kBoardTuningPtr = 0x8325E270;   // -> board tuning block: +0x70 top speed
constexpr uint32_t kEventQueuePtr = 0x8325DCEC;    // -> the event queue sub_822B3858 posts to
// TypeInfo of a reflected engine object: vtable slot 5 is "lis r3; addi r3; blr" returning it. +0x20 name, +0x28 type hash.
uint32_t TiOf(uint8_t* base, uint32_t obj) {
  if (!Readable(base, obj, 4)) return 0;
  const uint32_t vt = Rd32(base, obj);
  if (!Readable(base, vt, 0x18)) return 0;
  const uint32_t g = Rd32(base, vt + 0x14);
  if (!Readable(base, g, 12)) return 0;
  const uint32_t w0 = Rd32(base, g), w1 = Rd32(base, g + 4), w2 = Rd32(base, g + 8);
  if ((w0 >> 26) != 15 || (w1 >> 26) != 14 || w2 != 0x4E800020u) return 0;
  const uint32_t ti = ((w0 & 0xFFFF) << 16) + uint32_t(int32_t(int16_t(w1 & 0xFFFF)));
  return Readable(base, ti, 0x30) ? ti : 0;
}
// Type hash of an object. Vtables are static, so the answer is kept per vtable.
uint32_t HashOf(uint8_t* base, uint32_t obj) {
  static std::mutex mu; static std::unordered_map<uint32_t, uint32_t> cache;
  if (!Readable(base, obj, 4)) return 0;
  const uint32_t vt = Rd32(base, obj);
  { std::lock_guard<std::mutex> lk(mu); const auto it = cache.find(vt); if (it != cache.end()) return it->second; }
  const uint32_t ti = TiOf(base, obj); const uint32_t h = ti ? Rd32(base, ti + 0x28) : 0;
  { std::lock_guard<std::mutex> lk(mu); if (cache.size() < 4096) cache[vt] = h; }
  return h;
}
// The components of an entity this file cares about (entity+0x80 pointer array, count in the top 14 bits of +0x84).
struct Comps { uint32_t board = 0, behaviour = 0, target = 0, count = 0; };
Comps Scan(uint8_t* base, uint32_t entity) {
  Comps c;
  if (!Readable(base, entity, 0x120)) return c;
  const uint32_t arr = Rd32(base, entity + 0x80); const uint32_t n = Rd32(base, entity + 0x84) >> 18;
  if (!n || n > 96 || !Readable(base, arr, n * 4)) return c;
  c.count = n;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t o = Rd32(base, arr + i * 4); const uint32_t h = HashOf(base, o);
    if (h == kHashBoard) { if (!c.board) c.board = o; }
    else if (h == kHashNpcBhv || h == kHashPlayerBhv || h == kHashCharBhv) { if (!c.behaviour) c.behaviour = o; }
    else if (h == kHashTarget) { if (!c.target) c.target = o; }
  }
  return c;
}
void Vec3(uint8_t* base, uint32_t a, float* v) { v[0] = RdF(base, a); v[1] = RdF(base, a + 4); v[2] = RdF(base, a + 8); }
float Len3(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
float BoardTopSpeed(uint8_t* base) {
  const uint32_t tun = Readable(base, kBoardTuningPtr, 4) ? Rd32(base, kBoardTuningPtr) : 0;
  const float f = Readable(base, tun, 0x80) ? RdF(base, tun + 0x70) : 0.0f;
  return (std::isfinite(f) && f > 5.0f && f < 500.0f) ? f : 0.0f;
}

// ---- uphill boost ----
struct RiderPhys {            // touched only from the game thread that runs the FocusComponent sync
  uint32_t fc = 0, entity = 0, board = 0;
  bool listed = false, checked = false;
};
RiderPhys g_rp;
// Runs when the game syncs the local rider's FocusComponent (only when its amount or mask changed). Finds the rider's board.
void RiderPhysTick(uint8_t* base, uint32_t fc) {
  const uint32_t entity = Rd32(base, fc + 8);
  if (!Readable(base, entity, 0x120)) return;
  if (fc != g_rp.fc || entity != g_rp.entity) { g_rp = RiderPhys{}; g_rp.fc = fc; g_rp.entity = entity; g_boost_state = 0; g_rider_board = 0; }
  if (!g_rp.listed) {
    g_rp.listed = true;
    const Comps c = Scan(base, entity);
    g_rp.board = c.board;
    g_rider_board = c.board;
    g_boost_state = c.board ? 3 : 1;
    REXLOG_INFO("sws boost: rider entity {:08X} ({} components), BoardComponent {:08X}, behaviour {:08X}, game top speed {:.1f} m/s, transform proxy {:08X}",
                entity, c.count, c.board, c.behaviour, BoardTopSpeed(base), Rd32(base, entity + 0x50));
  }
  const uint32_t bc = g_rp.board;
  if (g_rp.checked || !bc || !Readable(base, bc, 0x4E0)) return;
  float v[3]; Vec3(base, bc + kBoardVel, v);
  const float sp = Len3(v);
  if (!std::isfinite(sp) || sp < 3.0f || sp > 300.0f) return;
  g_rp.checked = true;                  // once: does the velocity the game publishes agree with the one being changed?
  const uint32_t h64 = Rd32(base, fc + 0x64);
  const uint32_t ctxp = Readable(base, h64, 12) ? Rd32(base, h64) : 0;
  if (Readable(base, ctxp + 0x720, 16)) {
    float pub[3]; Vec3(base, ctxp + 0x720, pub);
    const float d[3] = {pub[0] - v[0], pub[1] - v[1], pub[2] - v[2]};
    REXLOG_INFO("sws boost: board velocity ({:.2f}, {:.2f}, {:.2f}) = {:.1f} m/s; the game publishes ({:.2f}, {:.2f}, {:.2f}): {}",
                v[0], v[1], v[2], sp, pub[0], pub[1], pub[2], Len3(d) < 0.1f * sp + 0.3f ? "they agree" : "they DIFFER");
  }
}
// The way an entity faces: row 1 of its world matrix (what Power Shove uses as its direction, sub_8288F370).
bool Facing(PPCContext& ctx, uint8_t* base, uint32_t entity, float* f) {
  uint32_t m = entity + 0x10;
  if (const uint32_t proxy = Rd32(base, entity + 0x50)) {            // the game's own way: sub_82514EC0(proxy) -> matrix
    const uint64_t r1 = ctx.r1.u64, r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64, lr = ctx.lr; const double f1 = ctx.f1.f64;
    ctx.r1.u64 = (uint64_t(ctx.r1.u32) - 0x400) & ~0xFull;
    ctx.r3.u64 = proxy;
    __imp__sub_82514EC0(ctx, base);
    m = ctx.r3.u32;
    ctx.r1.u64 = r1; ctx.r3.u64 = r3; ctx.r4.u64 = r4; ctx.r5.u64 = r5; ctx.r6.u64 = r6; ctx.lr = lr; ctx.f1.f64 = f1;
  }
  if (!Readable(base, m, 0x40)) return false;
  Vec3(base, m + 0x10, f);
  const float l = Len3(f);
  if (!std::isfinite(l) || l < 0.9f || l > 1.1f) return false;
  f[0] /= l; f[1] /= l; f[2] /= l;
  return true;
}
struct BoardBoost {           // touched only from the thread that updates the local rider's board
  double t_last = 0, t_pad = 0, t_log = 0;
  bool ls_up = false, pushing = false, faced_logged = false, climb = false;
  float last_dir[3] = {0, 0, 0}, push_dir[3] = {0, 0, 0};
  float lx = 0, head[2] = {0, 0}, hand = 1.0f;   // stick left / right (-1..1), held heading (horizontal unit vector), which side is "right"
  double t_climb = 0;
  float sp_start = 0; double t_start = 0;
};
BoardBoost g_bb;
// Runs right before the game updates the local rider's board (every physics step).
void BoardTick(PPCContext& ctx, uint8_t* base, uint32_t bc) {
  const uint32_t fc = Rider();
  if (!fc || !Readable(base, bc, 0x4E0)) return;
  const uint32_t entity = Rd32(base, fc + 8);
  if (!entity || Rd32(base, bc + 8) != entity) return;               // not (or no longer) the local rider's board
  BoardBoost& b = g_bb;
  const double t = SwsNow();
  const double dt = std::min(0.05, std::max(0.0, t - b.t_last));
  b.t_last = t;
  float v[3]; Vec3(base, bc + kBoardVel, v);
  const float sp = Len3(v);
  if (!std::isfinite(sp) || sp > 300.0f) return;
  g_rider_speed = sp;
  if (sp > 4.0f) { b.last_dir[0] = v[0] / sp; b.last_dir[1] = v[1] / sp; b.last_dir[2] = v[2] / sp; }   // direction of travel
  const int mode = g_boost.load();
  if (!mode) { b.pushing = false; b.climb = false; g_boost_climbing = false; return; }   // boost off: no pad read, nothing written
  if (t - b.t_pad >= 0.03) {
    b.t_pad = t; const PadState p = ReadPad();
    b.ls_up = p.ok && p.ly > 16000;
    const float x = p.ok ? float(p.lx) / 32767.0f : 0.0f;
    b.lx = std::fabs(x) < 0.25f ? 0.0f : (x > 0 ? (x - 0.25f) : (x + 0.25f)) / 0.75f;
  }
  if (!base[fc + 0x25] || !b.ls_up) {                                 // Focus off, or stick not forward
    if (b.pushing) REXLOG_INFO("sws boost: stopped after {:.1f} s: {:.1f} -> {:.1f} m/s{}", t - b.t_start, b.sp_start, sp, b.climb ? " (was holding the heading uphill)" : "");
    b.pushing = false; b.climb = false; g_boost_climbing = false;
    return;
  }
  float dir[3] = {b.last_dir[0], b.last_dir[1], b.last_dir[2]};
  bool faced = false;
  if (sp <= 4.0f) {                                                   // slow or standing: the way the rider faces
    float f[3];
    if (Facing(ctx, base, entity, f)) {
      dir[0] = f[0]; dir[1] = f[1]; dir[2] = f[2]; faced = true;
      if (!b.faced_logged) { b.faced_logged = true; REXLOG_INFO("sws boost: rider faces ({:.2f}, {:.2f}, {:.2f}); last direction of travel ({:.2f}, {:.2f}, {:.2f})", f[0], f[1], f[2], b.last_dir[0], b.last_dir[1], b.last_dir[2]); }
    }
  }
  // One continuous boost never turns round: if the hill wins for a moment the push stays the way it started.
  if (b.pushing && sp < 8.0f && dir[0] * b.push_dir[0] + dir[1] * b.push_dir[1] + dir[2] * b.push_dir[2] < 0.0f) { dir[0] = b.push_dir[0]; dir[1] = b.push_dir[1]; dir[2] = b.push_dir[2]; faced = false; }
  if (Len3(dir) < 0.5f) return;
  if (!b.pushing) { b.pushing = true; b.t_start = t; b.sp_start = sp; }
  // Heading hold. Going up, gravity bends every traverse back downhill and the push used to follow it round. Once the
  // boost is climbing the heading is kept: the stick turns it, and the horizontal velocity is turned onto it.
  const float up_part = sp > 1.0f ? v[2] / sp : dir[2];
  const float dh = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1]);
  if (!g_boost_hold.load()) { b.climb = false; }
  else if (!b.climb && up_part > 0.03f && dh > 0.2f) {
    b.climb = true; b.t_climb = t;
    b.head[0] = dir[0] / dh; b.head[1] = dir[1] / dh;
    // Which side is the rider's right: (heading x up) compared with row 0 of the entity matrix (Z is up).
    float r0[3], r1[3]; Vec3(base, entity + 0x10, r0); Vec3(base, entity + 0x20, r1);
    const float side = r1[1] * r0[0] - r1[0] * r0[1];
    b.hand = (Rd32(base, entity + 0x50) == 0 && std::isfinite(side) && side < 0.0f) ? -1.0f : 1.0f;
    REXLOG_INFO("sws boost: climbing - heading held at ({:.2f}, {:.2f}), speed {:.1f} m/s, right-side sign {}", b.head[0], b.head[1], sp, int(b.hand));
  } else if (b.climb && up_part < -0.20f && t - b.t_climb > 0.5) {
    b.climb = false;
    REXLOG_INFO("sws boost: over the top after {:.1f} s - heading released", t - b.t_climb);
  }
  g_boost_climbing = b.climb;
  if (b.climb) {
    const float turn = 1.3f * b.lx * float(dt) * b.hand;             // up to 75 degrees a second
    const float hx = b.head[0] + b.head[1] * turn, hy = b.head[1] - b.head[0] * turn;   // right of (x, y) is (y, -x)
    const float hl = std::sqrt(hx * hx + hy * hy);
    if (hl > 0.5f) { b.head[0] = hx / hl; b.head[1] = hy / hl; }
    const float vh = std::sqrt(v[0] * v[0] + v[1] * v[1]);
    if (vh > 0.5f) {                                                  // turn the horizontal velocity onto the heading, keep its size
      const float k = std::min(1.0f, 6.0f * float(dt));
      float nx = v[0] / vh + (b.head[0] - v[0] / vh) * k, ny = v[1] / vh + (b.head[1] - v[1] / vh) * k;
      const float nl = std::sqrt(nx * nx + ny * ny);
      if (nl > 0.2f) { nx /= nl; ny /= nl; } else { nx = b.head[0]; ny = b.head[1]; }
      v[0] = nx * vh; v[1] = ny * vh;
      WrF(base, bc + kBoardVel, v[0]); WrF(base, bc + kBoardVel + 4, v[1]);
    }
    const float uz = std::max(0.0f, std::min(0.9f, up_part)), hz = std::sqrt(1.0f - uz * uz);
    dir[0] = b.head[0] * hz; dir[1] = b.head[1] * hz; dir[2] = uz; faced = false;
  }
  b.push_dir[0] = dir[0]; b.push_dir[1] = dir[1]; b.push_dir[2] = dir[2];
  const float accel = mode == 2 ? 40.0f : 20.0f;                      // m/s^2; gravity along a 45 degree slope is 7
  float cap = mode == 2 ? 45.0f : 30.0f;                              // m/s
  const float top = BoardTopSpeed(base);
  if (top > 0.0f) cap = std::min(cap, 0.97f * top);                   // above the game's top speed it would only be scaled back down
  if (sp < cap) {
    const float dv = accel * float(dt);
    WrF(base, bc + kBoardVel, v[0] + dir[0] * dv); WrF(base, bc + kBoardVel + 4, v[1] + dir[1] * dv); WrF(base, bc + kBoardVel + 8, v[2] + dir[2] * dv);
    ++g_boost_pushes;
  }
  if (t - b.t_log >= 1.0) {
    b.t_log = t;
    REXLOG_INFO("sws boost: pushing {:.1f} s, speed {:.1f} m/s (cap {:.1f}), direction ({:.2f}, {:.2f}, {:.2f}){}, step {:.0f} ms", t - b.t_start, sp, cap, dir[0], dir[1], dir[2],
                b.climb ? (b.lx != 0.0f ? " = held heading, stick turning it" : " = held heading") : faced ? " = the way the rider faces" : "", dt * 1000.0);
  }
}
std::string BoostText() {
  static const char* mode[] = {"Off", "On", "Strong"};
  static const char* state[] = {"rider not seen yet", "rider has no BoardComponent (see log)", "", "ready"};
  char b[128]; std::snprintf(b, sizeof(b), "%s   (%s, now %.0f m/s, %u pushes)", mode[g_boost.load() % 3], state[g_boost_state.load() & 3], g_rider_speed.load(), g_boost_pushes.load());
  return b;
}

// ---- other riders: how many, and Force Push ----
struct Kick {
  uint32_t entity = 0, board = 0, push = 0;
  float v[3] = {0, 0, 0}, pos0[3] = {0, 0, 0};
  double hold_until = 0, t0 = 0;
  bool log = false, logged_a = false, logged_b = false;
};
struct Herd {                 // touched only inside the herder hook, under g_herd_mu
  uint32_t mgr = 0, orig = 0, written = 0, ticks = 0, resets = 0, last_live = 0;
  double t_empty_log = -1.0e9;
  double t_log = 0, t_push = -1.0e9, t_nofocus = -1.0e9, t_reset_log = -1.0e9;
  std::vector<Kick> kicks;
};
Herd g_herd; std::mutex g_herd_mu;
constexpr uint32_t kPool0 = 0x54;                  // SWNPCHerderManager: three pools of 0x20 bytes from here
// Runs before the game's update: keep pool 0's wanted count at (what the game set) x (the menu's multiplier).
void HerderBefore(uint8_t* base, uint32_t mgr) {
  Herd& h = g_herd;
  const uint32_t cur = Rd32(base, mgr + kPool0);
  auto live = [&](uint32_t p) { return Rd32(base, mgr + kPool0 + 0x10 + p * 0x20) >> 18; };
  const double t = SwsNow();
  bool say = false;
  if (mgr != h.mgr || cur != h.written) {            // a new manager, or the game set a new number
    const bool fresh = mgr != h.mgr;
    if (fresh) { h.kicks.clear(); h.resets = 0; }
    h.mgr = mgr; h.orig = cur; ++h.resets;
    say = fresh || t - h.t_reset_log >= 10.0;         // if the game rewrites its number every update this would flood the log
    if (say) {
      h.t_reset_log = t;
      REXLOG_INFO("sws riders: herder {:08X}: the game wants {} / {} / {} in its three pools (out there {} / {} / {}, enabled {} / {} / {}); number set {} times", mgr,
                  cur, Rd32(base, mgr + kPool0 + 0x20), Rd32(base, mgr + kPool0 + 0x40), live(0), live(1), live(2),
                  int(base[mgr + kPool0 + 0x1C]), int(base[mgr + kPool0 + 0x3C]), int(base[mgr + kPool0 + 0x5C]), h.resets);
    }
  }
  uint32_t want = h.orig;
  const int mult = g_riders.load();
  if (h.orig >= 1 && h.orig <= 100 && mult >= 2 && mult <= 3) want = h.orig * uint32_t(mult);
  if (cur != want) {
    Wr32(base, mgr + kPool0, want);
    if (say || cur == h.written) REXLOG_INFO("sws riders: riders wanted {} -> {} (the game's {} x {})", cur, want, h.orig, mult);
  }
  h.written = want;
  g_herd_orig = h.orig; g_herd_target = want; g_herd_live = live(0);
}
// World position of an entity through the game's own getter. out: 16 bytes of 16-aligned guest scratch.
bool GuestPos(PPCContext& ctx, uint8_t* base, uint32_t out, uint32_t entity, float* p) {
  ctx.r3.u64 = out; ctx.r4.u64 = entity;
  __imp__sub_822E7860(ctx, base);
  Vec3(base, out, p);
  return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}
// *dst = the handle of entity, exactly as the game does it (take a reference, assign, drop ours).
void SetHandle(PPCContext& ctx, uint8_t* base, uint32_t tmp, uint32_t dst, uint32_t entity) {
  ctx.r3.u64 = tmp; ctx.r4.u64 = entity;
  __imp__sub_822E7C88(ctx, base);
  const uint32_t h = Rd32(base, tmp);
  ctx.r3.u64 = dst; ctx.r4.u64 = h;
  __imp__sub_822E80C0(ctx, base);
  ctx.r3.u64 = h;
  __imp__sub_821C1378(ctx, base);
}
// Queue a DamageEvent of type 2 (snowball hit) from `from` on `to`, direction dir. Same fields as sub_8298D8C0 fills.
bool SendHit(PPCContext& ctx, uint8_t* base, uint32_t tmp, uint32_t from, uint32_t to, uint32_t receiver, const float* dir) {
  const uint32_t q = Readable(base, kEventQueuePtr, 4) ? Rd32(base, kEventQueuePtr) : 0;
  if (!Readable(base, q, 0x20) || !Readable(base, receiver, 8)) return false;
  __imp__sub_827C7248(ctx, base);
  const uint32_t ev = ctx.r3.u32;
  if (!Readable(base, ev, 0x30)) return false;
  SetHandle(ctx, base, tmp, ev + 0xC, from);
  Wr32(base, ev + 0x20, 2);
  WrF(base, ev + 0x10, dir[0]); WrF(base, ev + 0x14, dir[1]); WrF(base, ev + 0x18, dir[2]); WrF(base, ev + 0x1C, 0.0f);
  SetHandle(ctx, base, tmp, ev + 0x24, to);
  ctx.r3.u64 = q; ctx.r4.u64 = ev; ctx.r5.u64 = receiver;
  __imp__sub_822B3858(ctx, base);
  return true;
}
struct Member { uint32_t entity; int pool; };
// Members of the three pools whose entity exists (state 3 and 4 are the ones the game itself does not touch).
void Members(uint8_t* base, uint32_t mgr, uint32_t skip, std::vector<Member>* out) {
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t arr = Rd32(base, mgr + kPool0 + 0xC + p * 0x20); const uint32_t n = Rd32(base, mgr + kPool0 + 0x10 + p * 0x20) >> 18;
    if (!n || n > 256 || !Readable(base, arr, n * 4)) continue;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t m = Rd32(base, arr + i * 4);
      if (!Readable(base, m, 0x40) || Rd32(base, m + 0x14) > 2) continue;
      const uint32_t e = Rd32(base, m + 0x2C);
      if (e && e != skip && Readable(base, e, 0x120)) out->push_back(Member{e, int(p)});
    }
  }
}
void DoPush(PPCContext& ctx, uint8_t* base, uint32_t scratch, uint32_t me, const std::vector<Member>& live, double t) {
  Herd& h = g_herd;
  const bool strong = g_push_power.load() == 2;
  const float radius = strong ? 45.0f : 30.0f, out_speed = strong ? 32.0f : 20.0f, up_speed = strong ? 14.0f : 9.0f;   // m, m/s, m/s
  float mp[3];
  if (!GuestPos(ctx, base, scratch, me, mp)) return;
  const uint32_t n = ++g_push_count;
  uint32_t seen = 0, hit = 0, kicked = 0, events = 0; float nearest = 1.0e9f;
  for (const Member& m : live) {
    if (hit >= 32) break;
    float p[3];
    if (!GuestPos(ctx, base, scratch + 0x10, m.entity, p)) continue;
    const float d[3] = {p[0] - mp[0], p[1] - mp[1], p[2] - mp[2]};
    const float dist = Len3(d);
    if (dist < nearest) nearest = dist;
    if (dist > radius) continue;
    ++seen;
    float away[3] = {d[0], d[1], 0.0f};                              // the world is Z-up
    float al = Len3(away);
    if (al < 0.2f) { away[0] = 1.0f; away[1] = 0.0f; al = 1.0f; }
    away[0] /= al; away[1] /= al;
    const float fall = 1.0f - 0.5f * dist / radius;                    // nearer = harder
    const Comps c = Scan(base, m.entity);
    uint32_t receiver = (c.behaviour && Readable(base, c.behaviour, 0x2D0)) ? Rd32(base, c.behaviour + 0x2CC) : 0;
    if (c.target && Readable(base, c.target, 0x28)) receiver = Rd32(base, c.target + 0x24);
    Kick k; k.entity = m.entity; k.push = n; k.t0 = t; k.hold_until = t + 0.25; k.log = n <= 4 && seen <= 6;
    k.pos0[0] = p[0]; k.pos0[1] = p[1]; k.pos0[2] = p[2];
    k.v[0] = away[0] * out_speed * fall; k.v[1] = away[1] * out_speed * fall; k.v[2] = up_speed * fall;
    float was = -1.0f;
    if (c.board && Readable(base, c.board, 0x4E0)) {
      float v0[3]; Vec3(base, c.board + kBoardVel, v0); was = Len3(v0);
      k.board = c.board;
      WrF(base, c.board + kBoardVel, k.v[0]); WrF(base, c.board + kBoardVel + 4, k.v[1]); WrF(base, c.board + kBoardVel + 8, k.v[2]);
      ++kicked;
    }
    const bool sent = receiver && SendHit(ctx, base, scratch + 0x20, me, m.entity, receiver, away);
    if (sent) ++events;
    if (sent || k.board) ++hit;
    if (k.log) REXLOG_INFO("sws push:   rider {:08X} (pool {}) {:.1f} m away: BoardComponent {:08X} (was doing {:.1f} m/s, set to {:.1f}), behaviour {:08X}, hit event {}",
                           m.entity, m.pool, dist, c.board, was, Len3(k.v), c.behaviour, sent ? "sent" : "NOT sent (no receiver)");
    h.kicks.push_back(k);
  }
  h.t_push = t; g_push_t = t; g_push_seen = seen; g_push_hit = hit;
  REXLOG_INFO("sws push #{}: {} members known, {} within {:.0f} m (nearest {:.1f} m), {} pushed: {} velocities set, {} hit events sent. Player at ({:.1f}, {:.1f}, {:.1f})",
              n, live.size(), seen, radius, nearest < 1.0e8f ? nearest : -1.0f, hit, kicked, events, mp[0], mp[1], mp[2]);
}
// Runs after the game's update, on the same thread: a requested push, and the follow-up of earlier ones.
void HerderAfter(PPCContext& ctx, uint8_t* base, uint32_t mgr) {
  Herd& h = g_herd; const double t = SwsNow();
  ++h.ticks;
  if (t - h.t_log >= 60.0) {
    if (h.t_log > 0.0) REXLOG_INFO("sws riders: {} out there, {} wanted (the game's {} x {}), {:.0f} herder updates a second", g_herd_live.load(), g_herd_target.load(),
                                   g_herd_orig.load(), g_riders.load(), h.ticks / (t - h.t_log));
    h.t_log = t; h.ticks = 0;
  }
  {   // riders gone, or a big change in one update: record the manager's switches (what they mean is not all known yet)
    const uint32_t live = Rd32(base, mgr + kPool0 + 0x10) >> 18, want = Rd32(base, mgr + kPool0);
    const bool emptied = !live && h.last_live, jump = live + 6 < h.last_live || live > h.last_live + 6;
    if (g_dev_log && (emptied || jump || (!live && want && t - h.t_empty_log >= 10.0))) {
      if (!live) h.t_empty_log = t;
      const uint32_t g = Readable(base, 0x8325DAF0, 4) ? Rd32(base, 0x8325DAF0) : 0;
      REXLOG_INFO("sws riders: {} -> {} out there ({} wanted). Manager flags b4..ba {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X}, f4 {}, 1c0 {}, 1e0 {}, radii {:.0f} {:.0f} {:.0f}, no-crowds switch {}, spawned this update {}",
                  h.last_live, live, want, int(base[mgr + 0xB4]), int(base[mgr + 0xB5]), int(base[mgr + 0xB6]), int(base[mgr + 0xB7]), int(base[mgr + 0xB8]), int(base[mgr + 0xB9]),
                  int(base[mgr + 0xBA]), Rd32(base, mgr + 0xF4), int(base[mgr + 0x1C0]), int(base[mgr + 0x1E0]), RdF(base, mgr + 0x38), RdF(base, mgr + 0x3C), RdF(base, mgr + 0x40),
                  Readable(base, g, 0x24) ? int(base[g + 0x21]) : -1, Rd32(base, mgr + kPool0 + 8));
    }
    h.last_live = live;
  }
  const bool asked = g_push_power.load() && t - g_push_req.load() < 0.5 && t - h.t_push >= 1.0;
  if (!asked && h.kicks.empty()) return;
  const uint32_t fc = Rider();
  const uint32_t me = fc ? Rd32(base, fc + 8) : 0;
  std::vector<Member> live; Members(base, mgr, me, &live);
  const uint64_t sp = ctx.r1.u64;
  ctx.r1.u64 = (uint64_t(ctx.r1.u32) - 0x800) & ~0xFull;              // guest stack below the caller's frame: calls and scratch
  const uint32_t scratch = ctx.r1.u32 + 0x100;
  if (asked) {
    g_push_req = -1.0e9;
    if (!me || !Readable(base, me, 0x120)) REXLOG_INFO("sws push: asked for, but the local rider is not known yet");
    else if (!base[fc + 0x25]) { ++g_push_nofocus; if (t - h.t_nofocus > 5.0) { h.t_nofocus = t; REXLOG_INFO("sws push: asked for with Focus off - nothing done"); } }
    else DoPush(ctx, base, scratch, me, live, t);
  }
  for (Kick& k : h.kicks) {
    bool alive = false;
    for (const Member& m : live) if (m.entity == k.entity) { alive = true; break; }
    if (!alive) { k.logged_a = k.logged_b = true; continue; }
    if (t < k.hold_until) {                                            // hold the velocity for a moment so one lost write does not undo it
      if (k.board && Readable(base, k.board, 0x4E0) && Rd32(base, k.board + 8) == k.entity) { WrF(base, k.board + kBoardVel, k.v[0]); WrF(base, k.board + kBoardVel + 4, k.v[1]); WrF(base, k.board + kBoardVel + 8, k.v[2]); }
      continue;
    }
    const bool second = t >= k.hold_until + 1.0;
    if (k.log && (!k.logged_a || (second && !k.logged_b))) {
      float p[3]; float sp_now = -1.0f;
      if (k.board && Readable(base, k.board, 0x4E0)) { float v[3]; Vec3(base, k.board + kBoardVel, v); sp_now = Len3(v); }
      if (GuestPos(ctx, base, scratch + 0x10, k.entity, p)) {
        const float d[3] = {p[0] - k.pos0[0], p[1] - k.pos0[1], p[2] - k.pos0[2]};
        REXLOG_INFO("sws push:   rider {:08X} {:.2f} s later: moved {:.1f} m ({:.1f} m up), now doing {:.1f} m/s", k.entity, t - k.t0, Len3(d), d[2], sp_now);
      }
    }
    k.logged_a = true;
    if (second) k.logged_b = true;
  }
  h.kicks.erase(std::remove_if(h.kicks.begin(), h.kicks.end(), [](const Kick& k) { return k.logged_b; }), h.kicks.end());
  ctx.r1.u64 = sp; ctx.r3.u64 = mgr;
}
std::string RidersText() {
  static const char* mode[] = {"normal", "normal", "2x", "3x"};
  char b[128]; const uint32_t want = g_herd_target.load();
  if (!want && !g_herd_orig.load()) std::snprintf(b, sizeof(b), "%s   (shown once you are on a mountain)", mode[g_riders.load() & 3]);
  else std::snprintf(b, sizeof(b), "%s   (the game wants %u, asking for %u, %u out there)", mode[g_riders.load() & 3], g_herd_orig.load(), want, g_herd_live.load());
  return b;
}
std::string PushText() {
  static const char* mode[] = {"Off", "On", "Strong"};
  char b[128]; const uint32_t n = g_push_count.load();
  if (!n) std::snprintf(b, sizeof(b), "%s   (not used yet)", mode[g_push_power.load() % 3]);
  else std::snprintf(b, sizeof(b), "%s   (%u pushes, the last one hit %u of %u in range)", mode[g_push_power.load() % 3], n, g_push_hit.load(), g_push_seen.load());
  return b;
}

// ---- settings file (next to sws.exe) ----
struct Setting { const char* key; std::atomic<bool>* flag; };
const Setting kSettings[] = {{"keep_powers", &g_keep_powers}, {"full_focus", &g_full_focus}, {"pass_items", &g_pass_items},
                             {"pass_mountains", &g_pass_mountains}, {"pass_requirements", &g_pass_requirements},
                             {"no_oob", &g_no_oob}, {"no_death", &g_no_death}, {"boost_hold", &g_boost_hold},
                             {"fps_show", &g_fps_show}, {"mute", &g_mute}, {"mute_bg", &g_mute_bg}, {"letterbox", &g_letterbox},
                             {"mnk_mouse", &g_mnk_mouse}};
std::string SettingsPath() {
  char exe[MAX_PATH] = {}; GetModuleFileNameA(nullptr, exe, MAX_PATH);
  std::string p = exe; const size_t cut = p.find_last_of("\\/");
  return (cut == std::string::npos ? std::string() : p.substr(0, cut + 1)) + "sws_cheats.cfg";
}
void SettingsLoad() {
  std::ifstream f(SettingsPath()); std::string line; int n = 0;
  while (std::getline(f, line)) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = line.substr(0, eq); const int v = std::atoi(line.c_str() + eq + 1);
    if (k == "remap") { RemapFromString(line.substr(eq + 1)); ++n; continue; }
    if (k == "labels") { g_labels = (v >= 0 && v <= 2) ? v : 0; ++n; continue; }
    if (k == "hud") { g_hud = (v >= 0 && v <= 4) ? v : 0; ++n; continue; }
    if (k == "boost") { g_boost = (v >= 0 && v <= 2) ? v : 0; ++n; continue; }
    if (k == "riders") { g_riders = (v >= 1 && v <= 3) ? v : 1; ++n; continue; }
    if (k == "push") { g_push_power = (v >= 0 && v <= 2) ? v : 0; ++n; continue; }
    if (k == "fps") { g_fps_limit = v == 2 ? 0 : 120; ++n; continue; }   // builds before the numbers: original / double / unlimited
    if (k == "fps_limit") { g_fps_limit = std::find(std::begin(kFpsLimits), std::end(kFpsLimits), v) != std::end(kFpsLimits) ? v : 120; ++n; continue; }
    if (k == "shaders") { g_shader_overlay = (v >= 0 && v <= 2) ? v : 1; ++n; continue; }
    if (k == "mnk_sens") { g_mnk_sens = (v >= 0 && v < int(std::size(kMouseSens))) ? v : 2; ++n; continue; }
    for (const auto& s : kSettings) if (k == s.key) { *s.flag = v != 0; ++n; }
  }
  if (n) REXLOG_INFO("sws cheats: {} settings loaded from {}", n, SettingsPath());
}
void SettingsSave() {
  std::ofstream f(SettingsPath(), std::ios::trunc);
  if (!f) return;
  for (const auto& s : kSettings) f << s.key << '=' << (s.flag->load() ? 1 : 0) << '\n';
  f << "hud=" << g_hud.load() << '\n';
  f << "boost=" << g_boost.load() << '\n';
  f << "riders=" << g_riders.load() << '\n';
  f << "push=" << g_push_power.load() << '\n';
  f << "fps_limit=" << g_fps_limit.load() << '\n';
  f << "shaders=" << g_shader_overlay.load() << '\n';
  f << "mnk_sens=" << g_mnk_sens.load() << '\n';
  f << "remap=" << RemapString() << '\n';
  f << "labels=" << g_labels.load() << '\n';
}
bool Foreground() { DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); return pid == GetCurrentProcessId(); }

struct Item {
  std::string label;                       // header line when run is empty
  std::function<void()> run;
  std::function<std::string()> state;      // value shown on the row (up to "   (") and in full in the panel; may be empty
  std::string desc;                        // what it does, shown on the right
  std::string ini = {};                    // setup.ini keys (with spaces between) read only at start: tagged once changed
};
std::string OnOff(const std::atomic<bool>& b) { return b.load() ? "On" : "Off"; }
std::string OnOffSeen(const std::atomic<bool>& b, const std::atomic<uint32_t>& seen, const std::atomic<uint32_t>& was_false) {
  if (!g_dev_log) return OnOff(b);
  char t[96]; std::snprintf(t, sizeof(t), "%s   (asked %u times, game said no %u times)", b.load() ? "On " : "Off", seen.load(), was_false.load());
  return t;
}
std::string OnOffBlocked(const std::atomic<bool>& b, const std::atomic<uint32_t>& seen, const std::atomic<uint32_t>& blocked) {
  if (!g_dev_log) return OnOff(b);
  char t[96]; std::snprintf(t, sizeof(t), "%s   (game asked %u times, %u ignored)", b.load() ? "On " : "Off", seen.load(), blocked.load());
  return t;
}
std::string ShaderOverlayText() {
  static const char* k[] = {"Off", "While compiling", "Always"};
  return k[g_shader_overlay.load() % 3];
}

// Shader build status from the GPU plugin (tools\Patch-SdkShaderStatus.ps1 exports it). Looked up once; an SDK without
// that edit just has no indicator.
using PipelineStatusFn = int (*)(uint64_t*);
PipelineStatusFn PipelineStatus() {
  static const PipelineStatusFn fn = [] {
    for (const char* m : {"rexgpu-xenos.dll", "rexruntime.dll"}) {
      if (HMODULE h = GetModuleHandleA(m)) {
        if (FARPROC p = GetProcAddress(h, "sws_pipeline_status")) return reinterpret_cast<PipelineStatusFn>(p);
      }
    }
    return PipelineStatusFn(nullptr);
  }();
  return fn;
}

// The game's own frame rate over the last half second and its longest frame (tools\Patch-SdkGraphics.ps1 exports it).
using FrameStatsFn = int (*)(float*, float*);
bool FrameStats(float* fps, float* worst) {
  static const FrameStatsFn fn = [] {
    HMODULE h = GetModuleHandleA("rexgpu-xenos.dll");
    return h ? reinterpret_cast<FrameStatsFn>(GetProcAddress(h, "sws_frame_stats")) : FrameStatsFn(nullptr);
  }();
  return fn && fn(fps, worst) != 0;
}
void ApplyLive();
std::string FpsLimitText() {
  const int limit = g_fps_limit.load();
  const std::string name = limit ? std::to_string(limit) + " FPS" : "Unlimited";
  float fps = 0.0f, worst = 0.0f;
  if (!FrameStats(&fps, &worst)) return name;
  char t[64]; std::snprintf(t, sizeof(t), "%s   (now %.0f)", name.c_str(), fps);
  return t;
}
void FpsNext() {
  const auto* it = std::find(std::begin(kFpsLimits), std::end(kFpsLimits), g_fps_limit.load());
  g_fps_limit = (it == std::end(kFpsLimits) || it + 1 == std::end(kFpsLimits)) ? kFpsLimits[0] : it[1];
  ApplyLive();
}

std::string HudText() {
  static const char* k[] = {"Off", "Top left", "Top right", "Bottom left", "Bottom right"};
  return k[g_hud.load() % 5];
}

// ---- unattended: SWS_CHEAT / SWS_STATUS ----
struct AutoCheat { bool respect = false, money = false, unlock = false, powers = false, powers_done = false, any = false; double next = 0; int status_every = 0; double next_status = 0; };
AutoCheat g_auto;
void AutoParse() {
  if (const char* s = std::getenv("SWS_CHEAT"); s && s[0]) {
    const std::string v = std::string(",") + s + ",";
    g_auto.money = v.find(",money,") != std::string::npos;
    g_auto.respect = v.find(",respect,") != std::string::npos;
    g_auto.unlock = v.find(",unlock,") != std::string::npos;
    g_auto.powers = v.find(",powers,") != std::string::npos;
    if (v.find(",focus,") != std::string::npos) g_full_focus = true;
    if (v.find(",req,") != std::string::npos) g_pass_requirements = true;
    // Base game + (the launchers' "unlock everything" start option) adds these two: together with req they open the
    // Target Limited Edition's mountain on a new save (seen 2026-12-21: unlock + items + mtn + req showed it).
    if (v.find(",items,") != std::string::npos) g_pass_items = true;
    if (v.find(",mtn,") != std::string::npos) g_pass_mountains = true;
    if (v.find(",oob,") != std::string::npos) g_no_oob = true;
    if (v.find(",nodeath,") != std::string::npos) g_no_death = true;
    if (v.find(",hud,") != std::string::npos) g_hud = 2;
    if (g_auto.powers) g_keep_powers = true;
    g_auto.any = true;
    REXLOG_INFO("sws cheats: SWS_CHEAT={}", s);
  }
  if (const char* x = std::getenv("SWS_XMA_DIAG"); x && x[0]) g_dev_log = true;
  if (const char* s = std::getenv("SWS_STATUS"); s && s[0]) { g_dev_log = true; g_auto.status_every = std::atoi(s); if (g_auto.status_every < 1) g_auto.status_every = 5; }
}
void AutoTick() {
  const double t = SwsNow();
  // Not before the first rider: until then the save may still be loading, and nothing of it may be touched.
  if (g_auto.any && g_started && t >= g_auto.next) {
    g_auto.next = t + 1.0;
    // Base game + keeps its state instead of applying it once: the first build did it at the title screen, one second
    // after start, and loading the save then put the locks and the money back (run_20261221_003532.log). So every
    // second: unlock again whatever is locked, and top the money up when it is low. Focus powers are kept by
    // g_keep_powers, which re-applies them whenever the game updates them.
    if (g_auto.money) {
      float cur = 0;
      if (MoneyAddr(&cur) && cur < 1000000.0f) MoneySet(1234567.0f);
    }
    if (g_auto.respect) {   // 1,000,000 respect: Shaun gives the Target board at the Target Chalet
      uint32_t r = 0;
      if (RespectAddr(&r) && r < 1000000u) RespectSet(1000000u);
    }
    if (g_auto.unlock) {
      const LockInfo r = Locks(false, false);
      if (r.ok && r.locked) { Locks(true, false); REXLOG_INFO("sws cheats: Base game + unlocked {} of {} items", r.locked, r.slots); }
    }
    if (g_auto.powers && !g_auto.powers_done && Rider() && SaveBlock() && GivePowers()) g_auto.powers_done = true;
  }
  if (g_auto.status_every && t >= g_auto.next_status) {
    g_auto.next_status = t + g_auto.status_every;
    REXLOG_INFO("sws status t={:.0f} respect=[{}] money=[{}] locks=[{}] powers=[{}] syncs={} req={}/{} items={}/{} mtn={}/{} oob={}/{} kill={}/{}", t,
                RespectText(), MoneyText(), LocksText(), PowersText(), g_focus_syncs.load(), g_false_requirements.load(), g_seen_requirements.load(),
                g_false_items.load(), g_seen_items.load(), g_false_mountains.load(), g_seen_mountains.load(), g_oob_blocked.load(),
                g_oob_seen.load(), g_death_blocked.load(), g_death_seen.load());
    REXLOG_INFO("sws status riders: {} out there, {} wanted (game {} x {})   force pushes {} (last hit {} of {}, {} asked with Focus off)   uphill boost pushes {}",
                g_herd_live.load(), g_herd_target.load(), g_herd_orig.load(), g_riders.load(), g_push_count.load(), g_push_hit.load(), g_push_seen.load(),
                g_push_nofocus.load(), g_boost_pushes.load());
    REXLOG_INFO("sws status ragdoll components created: {} (controlled: {})   bail events: {}   rider speed {:.1f} m/s", g_ragdolls.load(), g_ctl_ragdolls.load(),
                g_bails.load(), g_rider_speed.load());
    REXLOG_INFO("sws status content packages named by the engine: saves={} dlc={} publisher={}   focus events: toggle={} activation={} ability={}",
                g_mounts[0].load(), g_mounts[1].load(), g_mounts[2].load(), g_evt_count[0].load(), g_evt_count[1].load(), g_evt_count[2].load());
  }
}

// Quit from the menu: close the game's window the way its close button does, so the runtime shuts down normally.
BOOL CALLBACK CloseOwnWindow(HWND h, LPARAM pid) {
  DWORD p = 0;
  GetWindowThreadProcessId(h, &p);
  if (p == DWORD(pid) && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) PostMessageW(h, WM_CLOSE, 0, 0);
  return TRUE;
}
void QuitGame() {
  SettingsSave();
  REXLOG_INFO("sws: quit from the recomp menu");
  EnumWindows(CloseOwnWindow, LPARAM(GetCurrentProcessId()));
}

// Fonts for the menu, loaded by SwsConfigureFonts (the SDK's OnConfigureFonts hook) from Windows' own fonts: Impact is
// the closest to the game's stencil capitals, Segoe UI Semibold reads well at a distance. Baked large; drawn at any
// smaller size. The SDK's ProggyTiny stays the default font for its own overlays. nullptr = fall back to the current font.
ImFont* g_font_text = nullptr;
ImFont* g_font_display = nullptr;
ImFont* TextFont() { return g_font_text ? g_font_text : ImGui::GetFont(); }
ImFont* DisplayFont() { return g_font_display ? g_font_display : TextFont(); }
ImVec2 TextSize(ImFont* f, float size, const char* t) { return f->CalcTextSizeA(size, FLT_MAX, 0.0f, t); }

// ---- the menu's look: the game's own menus (white snowy panel, black brush strokes, stencil capitals, pad badges) ----
constexpr ImU32 kInk = IM_COL32(16, 16, 16, 255), kPaper = IM_COL32(238, 238, 236, 248), kSmoke = IM_COL32(95, 95, 95, 255);
constexpr ImU32 kPadA = IM_COL32(76, 175, 60, 255), kPadB = IM_COL32(214, 44, 40, 255);

// A black brush stroke: a bar with a ragged dry-brush tail on the right.
void Brush(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col) {
  const float h = b.y - a.y, tail = h * 0.9f;
  dl->AddRectFilled(a, ImVec2(b.x - tail, b.y), col);
  for (int k = 0; k < 5; ++k) {   // bristles
    const float y0 = a.y + h * (0.02f + 0.2f * k), y1 = y0 + h * 0.18f;
    const float len = tail * (0.55f + 0.45f * float((k * 7 + 3) % 5) / 4.0f);
    dl->AddTriangleFilled(ImVec2(b.x - tail, y0), ImVec2(b.x - tail + len, (y0 + y1) * 0.5f), ImVec2(b.x - tail, y1), col);
  }
  dl->AddRectFilled(ImVec2(b.x - tail, a.y + h * 0.1f), ImVec2(b.x - tail * 0.6f, b.y - h * 0.1f), col);
}

// A round pad badge with its letter, like the game's button prompts.
void Badge(ImDrawList* dl, ImVec2 c, float r, ImU32 col, const char* letter) {
  dl->AddCircleFilled(c, r, IM_COL32(235, 235, 235, 255));
  dl->AddCircleFilled(c, r * 0.84f, col);
  const float fs = r * 1.25f;
  const ImVec2 ts = TextSize(DisplayFont(), fs, letter);
  dl->AddText(DisplayFont(), fs, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), IM_COL32_WHITE, letter);
}

// A badge for face button i (kInA..kInY by position) in the chosen controller's style.
void PadBadge(ImDrawList* dl, ImVec2 c, float r, int i) {
  const int set = std::clamp(g_labels.load(), 0, 2);
  if (set == 0) {   // Xbox: coloured letter badges
    static const ImU32 col[4] = {IM_COL32(76, 175, 60, 255), IM_COL32(214, 44, 40, 255), IM_COL32(40, 110, 220, 255), IM_COL32(235, 180, 20, 255)};
    Badge(dl, c, r, col[i & 3], kInName[0][i & 3]);
    return;
  }
  if (set == 2) { Badge(dl, c, r, IM_COL32(40, 40, 44, 255), kInName[2][i & 3]); return; }   // Switch: dark badge, its letters
  // PlayStation: dark badge with the shape drawn in
  dl->AddCircleFilled(c, r, IM_COL32(235, 235, 235, 255));
  dl->AddCircleFilled(c, r * 0.84f, IM_COL32(40, 40, 44, 255));
  const float a = r * 0.42f, t = std::max(1.5f, r * 0.13f);
  switch (i & 3) {
    case kInA: {   // cross
      const ImU32 k = IM_COL32(120, 160, 235, 255);
      dl->AddLine(ImVec2(c.x - a, c.y - a), ImVec2(c.x + a, c.y + a), k, t);
      dl->AddLine(ImVec2(c.x - a, c.y + a), ImVec2(c.x + a, c.y - a), k, t);
      break;
    }
    case kInB: dl->AddCircle(c, a * 1.05f, IM_COL32(235, 90, 90, 255), 0, t); break;                           // circle
    case kInX: dl->AddRect(ImVec2(c.x - a * 0.9f, c.y - a * 0.9f), ImVec2(c.x + a * 0.9f, c.y + a * 0.9f),
                           IM_COL32(225, 130, 200, 255), 0.0f, 0, t); break;                                       // square
    default: dl->AddTriangle(ImVec2(c.x, c.y - a * 1.05f), ImVec2(c.x + a, c.y + a * 0.75f), ImVec2(c.x - a, c.y + a * 0.75f),
                             IM_COL32(90, 210, 160, 255), t); break;                                               // triangle
  }
}

// ---- settings the in-game menu shares with SWS-Setup.exe (%LOCALAPPDATA%\SWSBR\setup.ini): used at the next start ----
std::string LauncherIniPath() {
  char b[MAX_PATH] = {};
  const DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", b, MAX_PATH);
  return (n && n < MAX_PATH) ? std::string(b) + "\\SWSBR\\setup.ini" : std::string();
}
std::string IniGet(const char* key, const char* def) {
  std::ifstream f(LauncherIniPath()); std::string line; const std::string k = std::string(key) + "=";
  while (std::getline(f, line)) if (line.rfind(k, 0) == 0) return line.substr(k.size());
  return def;
}
void IniSet(const char* key, const std::string& value) {
  const std::string path = LauncherIniPath();
  if (path.empty()) return;
  std::vector<std::string> lines; bool found = false; const std::string k = std::string(key) + "=";
  {
    std::ifstream f(path); std::string line;
    while (std::getline(f, line)) { if (line.rfind(k, 0) == 0) { line = k + value; found = true; } lines.push_back(line); }
  }
  if (!found) lines.push_back(k + value);
  CreateDirectoryA(path.substr(0, path.find_last_of('\\')).c_str(), nullptr);
  std::ofstream o(path, std::ios::trunc);
  for (const auto& l : lines) o << l << '\n';
}
// Cycles a setup.ini value through `order` (the first entry is the default).
void IniCycle(const char* key, std::initializer_list<const char*> order) {
  const std::string cur = IniGet(key, *order.begin());
  auto it = std::find_if(order.begin(), order.end(), [&](const char* o) { return cur == o; });
  IniSet(key, (it == order.end() || std::next(it) == order.end()) ? *order.begin() : *std::next(it));
}
std::string PictureText() {
  const std::string p = IniGet("picture", "sharp");
  if (p == "fast") return "Fast - 720p";
  if (p == "ultra") return "Ultra - 4K";
  if (p == "extreme") return "Extreme - 5K";
  return "Sharp - 1440p";
}
// One-press graphics presets: they set the VIDEO rows below them.
struct GfxPreset { const char* name; const char* picture; const char* aa; const char* upscale; const char* aniso; };
constexpr GfxPreset kGfx[] = {
  {"Balanced", "sharp", "fxaa", "bilinear", "5"},
  {"High", "ultra", "fxaa", "cas", "5"},
  {"Maximum", "extreme", "fxaa", "cas", "5"},
  {"Performance", "fast", "fxaa", "fsr", "3"},
};
int GfxCurrent() {
  for (int i = 0; i < int(std::size(kGfx)); ++i)
    if (IniGet("picture", "sharp") == kGfx[i].picture && IniGet("aa", "fxaa") == kGfx[i].aa && IniGet("upscale", "bilinear") == kGfx[i].upscale &&
        IniGet("aniso", "5") == kGfx[i].aniso) return i;
  return -1;
}
std::string GfxText() { const int i = GfxCurrent(); return i < 0 ? "Custom" : kGfx[i].name; }
void GfxNext() {
  const GfxPreset& p = kGfx[(GfxCurrent() + 1) % int(std::size(kGfx))];
  IniSet("picture", p.picture); IniSet("aa", p.aa); IniSet("upscale", p.upscale); IniSet("aniso", p.aniso);
}
std::string AaText() {
  const std::string a = IniGet("aa", "fxaa");
  if (a == "fxaa_extreme") return "FXAA High";
  if (a == "none") return "Off";
  return "FXAA";
}
std::string IniOnOff(const char* key) { return IniGet(key, "0") == "1" ? "On" : "Off"; }
// Settings read only when the game starts: has one of these keys changed since then?
struct StartKey { const char* key; const char* def; std::string value; };
std::vector<StartKey>& StartKeys() {
  static std::vector<StartKey> k = [] {
    std::vector<StartKey> v = {{"picture", "sharp", ""}, {"aa", "fxaa", ""}, {"upscale", "bilinear", ""}, {"aniso", "5", ""},
                               {"tearing", "0", ""}, {"mnk", "0", ""}, {"unlock", "0", ""}};
    for (auto& e : v) e.value = IniGet(e.key, e.def);
    return v;
  }();
  return k;
}
bool RestartNeeded(const std::string& keys) {
  if (keys.empty()) return false;
  for (const auto& e : StartKeys())
    if ((" " + keys + " ").find(" " + std::string(e.key) + " ") != std::string::npos && IniGet(e.key, e.def) != e.value) return true;
  return false;
}

// ---- live SDK settings (rex::cvar), kept in sws_cheats.cfg and re-applied at start ----
// Muted is "mute all", or "mute in the background" while another window is in front; Menu::OnDraw re-checks it.
bool WantMuted() { return g_mute.load() || (g_mute_bg.load() && !Foreground()); }
std::atomic<int> g_muted_now{-1};   // what audio_mute was last set to (-1: not yet)
void ApplyMute() {
  const int want = WantMuted() ? 1 : 0;
  if (g_muted_now.exchange(want) != want) rex::cvar::SetFlagByName("audio_mute", want ? "true" : "false");
}
void ApplyLive() {
  const int fps = g_fps_limit.load();   // sws_vblank_hz: tools\Patch-SdkGraphics.ps1
  rex::cvar::SetFlagByName("sws_vblank_hz", std::to_string(fps ? fps : 60));
  rex::cvar::SetFlagByName("vsync", fps ? "true" : "false");
  rex::cvar::SetFlagByName("present_letterbox", g_letterbox.load() ? "true" : "false");
  rex::cvar::SetFlagByName("mnk_mouse", g_mnk_mouse.load() ? "true" : "false");
  rex::cvar::SetFlagByName("mnk_sensitivity", std::to_string(kMouseSens[g_mnk_sens.load() % int(std::size(kMouseSens))]));
  g_muted_now = -1;
  ApplyMute();
}

// Opens a folder in Explorer (behind the game window).
std::string ParentDir(const std::string& p) { const size_t c = p.find_last_of("\\/"); return c == std::string::npos ? std::string() : p.substr(0, c); }
void OpenFolder(const std::string& dir) {
  if (dir.empty() || GetFileAttributesA(dir.c_str()) == INVALID_FILE_ATTRIBUTES) { REXLOG_WARN("sws: folder not found: '{}'", dir); return; }
  const std::string cmd = "explorer.exe \"" + dir + "\"";
  WinExec(cmd.c_str(), SW_SHOWNORMAL);
}
std::string UpscaleText() {
  const std::string u = IniGet("upscale", "bilinear");
  return u == "cas" ? "AMD CAS" : u == "fsr" ? "AMD FSR" : "Standard";
}
std::string AnisoText() {
  const std::string a = IniGet("aniso", "5");
  return a == "4" ? "8x" : a == "3" ? "4x" : a == "0" ? "Off" : "16x";
}
std::string MouseSensText() {
  char b[32]; std::snprintf(b, sizeof(b), "%.2gx", kMouseSens[g_mnk_sens.load() % int(std::size(kMouseSens))]); return b;
}

class Menu final : public rex::ui::ImGuiDialog {
 public:
  // The CONTROLS tab. Rebuilt when the button names change (the rows are named after the buttons).
  static std::vector<Item> ControlsItems() {
    const char* next = " Applies the next time you start the game from SWS-Setup.exe or its desktop shortcut.";
    std::vector<Item> v = {
      {"BUTTONS", nullptr, nullptr, ""},
      {"Button names", [] { g_labels = (g_labels.load() + 1) % 3; g_rebuild_controls = true; }, [] { return std::string(kLabelSet[std::clamp(g_labels.load(), 0, 2)]); },
       "Which controller's button names this menu and the power controls use: Xbox, PlayStation or Switch. Named by "
       "position: the bottom face button is A on Xbox, Cross on PlayStation and B on Switch. The game's own prompts stay Xbox."},
      {"Button layout", [] { const int i = CurrentPreset(); SetPreset(i < 0 ? 0 : (i + 1) % int(std::size(kPresets))); }, PresetText,
       "Quick layouts: standard, the bottom and right face buttons swapped (Nintendo style), the left and top face buttons "
       "swapped, or bumpers and triggers swapped. From Custom, this goes back to standard. Takes effect immediately."},
    };
    for (int p = 0; p < kPadIns; ++p) {
      v.push_back({std::string("Press ") + InName(p),
                   [p] { g_pmap[p] = uint8_t((g_pmap[p].load() + 1) % kPadIns); RemapChanged(); },
                   [p] { return std::string("acts as ") + InName(g_pmap[p].load()); },
                   std::string("What the game gets when you press ") + InName(p) + ". Use again to step through the game's "
                   "buttons. Takes effect immediately. " + StartName() + " and the d-pad are never remapped, so " + StartName() + " + " +
                   kInName[std::clamp(g_labels.load(), 0, 2)][kInBack] +
                   " always opens this menu, and this menu always uses your real buttons."});
    }
    const std::vector<Item> rest = {
      {"KEYBOARD AND MOUSE", nullptr, nullptr, ""},
      {"Input device", [] { IniSet("mnk", IniGet("mnk", "0") == "1" ? "0" : "1"); }, [] { return std::string(IniGet("mnk", "0") == "1" ? "Keyboard + mouse" : "Controller"); },
       std::string("What you play with: a controller, or keyboard and mouse in its place.") + next, "mnk"},
      {"Mouse look", [] { g_mnk_mouse = !g_mnk_mouse; ApplyLive(); }, [] { return OnOff(g_mnk_mouse); },
       "With keyboard and mouse: the mouse works as the right stick (camera). Off: the right stick comes from keys only. "
       "Takes effect immediately."},
      {"Mouse sensitivity", [] { g_mnk_sens = (g_mnk_sens.load() + 1) % int(std::size(kMouseSens)); ApplyLive(); }, MouseSensText,
       "How far the camera turns for a mouse movement. Takes effect immediately."},
      {"ON SCREEN", nullptr, nullptr, ""},
      {"Show power buttons", [] { g_hud = (g_hud.load() + 1) % 5; }, HudText,
       "Shows the focus-power buttons in a corner of the screen. Use again to move it to another corner, or turn it off."},
        };
    v.insert(v.end(), rest.begin(), rest.end());
    return v;
  }

  explicit Menu(rex::ui::ImGuiDrawer* d) : ImGuiDialog(d) {
    StartKeys();   // remember what the game was started with
    const char* next = " Applies the next time you start the game from SWS-Setup.exe or its desktop shortcut.";
    // Game settings first, cheats last.
    tabs_.push_back({"GAME", {
      {"PLAY", nullptr, nullptr, ""},
      {"Base game +", [] { IniSet("unlock", IniGet("unlock", "0") == "1" ? "0" : "1"); }, [] { return IniOnOff("unlock"); },
       std::string("Everything unlocked and kept unlocked: every item in the shops, all focus powers, money topped up "
                   "to $1,234,567, and every unlock, mountain and requirement check passes. Total respect is raised to "
                   "1,000,000. On the Target disc this opens the Target mountain (through Alaska), and Shaun gives "
                   "the Target board at the Target Chalet. Shop items still have to be bought. Skips the game's normal "
                   "progression.") + next, "unlock"},
      {"FOLDERS", nullptr, nullptr, ""},
      {"Open the saves folder", [] { OpenFolder(rex::cvar::GetFlagByName("user_data_root")); }, nullptr,
       "Opens the folder with your saves and profile in Windows Explorer (behind the game). Copy it to back up your "
       "progress."},
      {"Open the logs folder", [] { OpenFolder(ParentDir(rex::cvar::GetFlagByName("log_file"))); }, nullptr,
       "Opens the folder with the game's logs in Windows Explorer (behind the game). The newest run_*.log is the one "
       "to send when something goes wrong."},
      {"GAME", nullptr, nullptr, ""},
      {"Quit the game", [] { QuitGame(); }, nullptr,
       "Closes the game. These settings are saved; save your progress in the game first."},
    }});
    tabs_.push_back({"VIDEO", {
      {"PICTURE", nullptr, nullptr, ""},
      {"Graphics preset", [] { GfxNext(); }, GfxText,
       std::string("Sets the rows below in one go. Balanced: 1440p. High: 4K with sharpening. Maximum: 5K shrunk to your "
                   "screen, with sharpening, for very fast cards. Performance: 720p with AMD FSR.") + next, "picture aa upscale aniso"},
      {"Resolution", [] { IniCycle("picture", {"sharp", "ultra", "extreme", "fast"}); }, PictureText,
       std::string("Suggested graphics cards. Fast (720p, the console's own): GTX 1060 or RX 580. Sharp (1440p): RTX 2060 "
                   "or RX 6600. Ultra (4K): RTX 4070 or RX 7800 XT. Extreme (5K shrunk to your screen, the steadiest "
                   "edges and shadows): RTX 5070 Ti or RX 9070 XT.") + next, "picture"},
      {"Anti-aliasing", [] { IniCycle("aa", {"fxaa", "fxaa_extreme", "none"}); }, AaText,
       std::string("Smooths jagged edges on the final picture. FXAA High smooths more but softens the image a little.") + next, "aa"},
      {"Upscaling / sharpening", [] { IniCycle("upscale", {"bilinear", "cas", "fsr"}); }, UpscaleText,
       std::string("How the finished picture is fitted to your screen. Standard is plain scaling. AMD CAS sharpens it. "
                   "AMD FSR upscales with sharpening, which helps most when the resolution is lower than your screen's.") + next, "upscale"},
      {"Anisotropic filtering", [] { IniCycle("aniso", {"5", "4", "3", "0"}); }, AnisoText,
       std::string("Keeps slopes and the snow sharp into the distance. 16x looks best; lower it only "
                   "on a slow graphics card.") + next, "aniso"},
      {"FRAME RATE", nullptr, nullptr, ""},
      {"Frame rate limit", [] { FpsNext(); }, FpsLimitText,
       "The most frames per second the game may run at. 120 is the default, because a late frame shows less than at 60. "
       "60 is the console's own rate. Takes effect immediately. Your PC may not reach the high numbers. If the game runs "
       "at the wrong speed, or tricks and landings feel wrong, go back to 60."},
      {"Show FPS", [] { g_fps_show = !g_fps_show; }, [] { return OnOff(g_fps_show); },
       "Shows the frame rate and the longest frame of the last half second in the top right corner. Smooth play is a "
       "steady number with a short longest frame."},
      {"DISPLAY", nullptr, nullptr, ""},
      {"V-sync", [] { IniSet("tearing", IniGet("tearing", "0") == "1" ? "0" : "1"); }, [] { return std::string(IniGet("tearing", "0") == "1" ? "Off" : "On"); },
       std::string("Shows only whole frames, so the picture doesn't tear when it moves sideways. It doesn't slow the game down: "
                   "the speed is set by Frame rate limit above. Turn it off only if your screen has G-Sync or FreeSync "
                   "turned on.") + next, "tearing"},
      {"Aspect ratio", [] { g_letterbox = !g_letterbox; ApplyLive(); }, [] { return std::string(g_letterbox ? "16:9" : "Stretch to fill"); },
       "16:9 keeps the game's own shape, with black bars on screens of another shape. Stretch to fill "
       "uses the whole screen. Takes effect immediately."},
      {"ON SCREEN", nullptr, nullptr, ""},
      {"Show shader compiling", [] { g_shader_overlay = (g_shader_overlay.load() + 1) % 3; }, ShaderOverlayText,
       "Off / while compiling / always. A banner in the bottom-left corner while the game compiles new graphics shaders. "
       "They are kept for next time, so this happens less and less."},
    }});
    tabs_.push_back({"AUDIO", {
      {"SOUND", nullptr, nullptr, ""},
      {"Mute all sound", [] { g_mute = !g_mute; ApplyLive(); }, [] { return OnOff(g_mute); },
       "Silences the game. Takes effect immediately. For music and effects volume, use the game's own audio options."},
      {"Mute in background", [] { g_mute_bg = !g_mute_bg; ApplyLive(); }, [] { return OnOff(g_mute_bg); },
       "Silences the game while another window is in front, and brings the sound back when you return to it."},
    }});
    controls_tab_ = int(tabs_.size());
    tabs_.push_back({"CONTROLS", ControlsItems()});
    tabs_.push_back({"CHEATS", {
      {"EVERYTHING", nullptr, nullptr, ""},
      {"Unlock everything", [] { UnlockEverything(); }, nullptr,
       "Sets your money to $9,999,999, unlocks all 13 locked items, gives all four focus powers and makes every item and "
       "mountain available. Use it while you are on a mountain with your save loaded."},
      {"RESPECT", nullptr, nullptr, ""},
      {"Set respect to 1,000,000", [] { RespectSet(1000000u); }, RespectText,
       "Sets your total respect to 1,000,000. That is what Shaun asks for before he gives you the Target board: then "
       "go to the Target Chalet on the Target mountain (reached through Alaska). Respect you earn keeps adding on top."},
      {"Add 100,000 respect", [] { RespectAdd(100000u); }, RespectText, "Adds 100,000 to your total respect."},
      {"MONEY", nullptr, nullptr, ""},
      {"Add $10,000", [] { MoneyAdd(10000.0f); }, MoneyText, "Adds $10,000 to the money you have now."},
      {"Add $100,000", [] { MoneyAdd(100000.0f); }, MoneyText, "Adds $100,000 to the money you have now."},
      {"Set to $9,999,999", [] { MoneySet(9999999.0f); }, MoneyText, "Sets your money to $9,999,999."},
      {"FOCUS POWERS", nullptr, nullptr, ""},
      {"Give all focus powers now", [] { GivePowers(); }, PowersOwnedText,
       "Gives you all four focus powers (Power Shove, Speed Boost, Big Air and the fourth) on your save and on your rider."},
      {"Keep all focus powers", [] { g_keep_powers = !g_keep_powers; if (g_keep_powers) GivePowers(); }, [] { return OnOff(g_keep_powers); },
       "Gives the focus powers back whenever the game updates them, so they stay after loading or changing mountain."},
      {"Focus meter always full", [] { g_full_focus = !g_full_focus; }, [] { return OnOff(g_full_focus); },
       "Keeps the focus meter full, so you can use powers as often as you like."},
      {"Speed Boost uphill", [] { g_boost = (g_boost.load() + 1) % 3; }, BoostText,
       "Off / on / strong. With Focus on, pushing the left stick forward adds speed, even going uphill."},
      {"Keep heading uphill", [] { g_boost_hold = !g_boost_hold; }, [] { return OnOff(g_boost_hold); },
       "While a Speed Boost carries you uphill, keeps your direction instead of letting gravity turn you downhill. "
       "The left stick turns."},
      {"Force Push", [] { g_push_power = (g_push_power.load() + 1) % 3; }, PushText,
       "Off / on / strong. With Focus on, a short click of the right stick (or F7) knocks nearby riders away, like a "
       "snowball hit."},
      {"OTHER RIDERS", nullptr, nullptr, ""},
      {"Riders on the mountain", [] { g_riders = g_riders.load() % 3 + 1; }, RidersText,
       "Normal / 2x / 3x as many free riders as the game would normally put on the mountain."},
      {"BOUNDARIES", nullptr, nullptr, ""},
      {"No out-of-bounds timer", [] { g_no_oob = !g_no_oob; }, [] { return OnOffBlocked(g_no_oob, g_oob_seen, g_oob_blocked); },
       "In challenges, leaving the course no longer starts the countdown that ends the challenge."},
      {"No forced respawn", [] { g_no_death = !g_no_death; }, [] { return OnOffBlocked(g_no_death, g_death_seen, g_death_blocked); },
       "Untested. Ignores the game's requests to make you fall and respawn (pits, leaving the world)."},
      {"UNLOCKS", nullptr, nullptr, ""},
      {"Unlock all items", [] { const LockInfo r = Locks(true, true); REXLOG_INFO("sws cheats: unlock all - {} of {} were locked", r.locked, r.slots); }, LocksText,
       "Unlocks the 13 items the game keeps locked (boards, outfits and gear) on the save you have loaded."},
      {"All items available", [] { g_pass_items = !g_pass_items; }, [] { return OnOffSeen(g_pass_items, g_seen_items, g_false_items); },
       "Every item counts as unlocked in the shops, even if your save says it is locked."},
      {"All mountains open", [] { g_pass_mountains = !g_pass_mountains; }, [] { return OnOffSeen(g_pass_mountains, g_seen_mountains, g_false_mountains); },
       "Experimental. Every mountain counts as unlocked. May skip progression: use a save "
       "you don't mind changing."},
      {"Skip requirements", [] { g_pass_requirements = !g_pass_requirements; }, [] { return OnOffSeen(g_pass_requirements, g_seen_requirements, g_false_requirements); },
       "Experimental. Every challenge and story requirement counts as met. Together with the "
       "other two this opened the Target mountain. May skip progression: use a save you don't mind changing."},
    }});
    // Developer runs only (tools\run.ps1): this item stops every thread for a moment to read its stack.
    if (g_dev_log) {
      tabs_.back().items.push_back({"DIAGNOSTICS", nullptr, nullptr, ""});
      tabs_.back().items.push_back({"Mark: the music just stopped", [] { REXLOG_INFO("sws MARK music-stopped t={:.1f}", SwsNow()); SwsXmaSnapshot("mark"); BsDumpThreads("music"); }, nullptr,
                                "Writes a marker and every thread's stack to the log."});
    }
    sel_.assign(tabs_.size(), 0);
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    (void)io;
    AutoTick();
    constexpr WORD kUp = 0x0001, kDown = 0x0002, kStart = 0x0010, kBack = 0x0020, kL3 = 0x0040, kR3 = 0x0080,
                   kLB = 0x0100, kRB = 0x0200, kA = 0x1000, kB = 0x2000;
    const bool fg = Foreground();
    PadState pad = fg ? ReadPad() : PadState{};
    const WORD now = pad.buttons, pressed = now & ~prev_, released = prev_ & ~now;
    prev_ = now;
    auto key = [&](int vk) { bool d = fg && (GetAsyncKeyState(vk) & 0x8000); bool e = d && !kdown_[vk]; kdown_[vk] = d; return e; };
    const bool k_toggle = key(VK_F9), k_up = key(VK_UP), k_down = key(VK_DOWN), k_ok = key(VK_RETURN), k_esc = key(VK_ESCAPE);
    const bool k_prev = key('Q') || key(VK_PRIOR), k_next = key('E') || key(VK_NEXT) || key(VK_TAB);
    const bool k_push = key(VK_F7);
    bool open = g_open;
    const bool sticks = (now & (kL3 | kR3)) == (kL3 | kR3) && (pressed & (kL3 | kR3));
    const bool start_back = (now & (kStart | kBack)) == (kStart | kBack) && (pressed & (kStart | kBack));
    const bool combo = sticks || start_back;
    if (combo || k_toggle) { open = !open; close_on_b_ = false; }
    if (open && (pressed & kB)) close_on_b_ = true;
    if (open && close_on_b_ && (released & kB)) { open = false; close_on_b_ = false; }
    if (open && k_esc) open = false;
    g_open = open;
    // Force Push: a short click of the right stick on its own (the left stick click never held meanwhile: that is the menu), or F7.
    if (pressed & kR3) { r3_t_ = SwsNow(); r3_alone_ = !(now & kL3); }
    if (now & kL3) r3_alone_ = false;
    if (!open && g_push_power.load() && (k_push || ((released & kR3) && r3_alone_ && SwsNow() - r3_t_ < 0.4))) g_push_req = SwsNow();
    ApplyMute();
    if (g_rebuild_controls.exchange(false) && controls_tab_ >= 0) tabs_[controls_tab_].items = ControlsItems();
    DrawHud();
    DrawFps();
    DrawDlcMessage();
    DrawShaderIndicator();
    if (!open) return;

    const int ntabs = int(tabs_.size());
    if ((pressed & kLB) || k_prev) tab_ = (tab_ + ntabs - 1) % ntabs;
    if ((pressed & kRB) || k_next) tab_ = (tab_ + 1) % ntabs;
    std::vector<Item>& items = tabs_[tab_].items;
    int& sel = sel_[tab_];
    const int n = int(items.size());
    auto selectable = [&](int i) { return i >= 0 && i < n && bool(items[i].run); };
    if (!selectable(sel)) { for (sel = 0; sel < n && !selectable(sel); ++sel) {} }
    const int dy = ((pressed & kDown) || k_down) - ((pressed & kUp) || k_up);
    if (dy) { int s = sel; for (int step = 0; step < n; ++step) { s = (s + n + dy) % n; if (selectable(s)) break; } sel = s; }
    int run = -1;
    if (((pressed & kA) || k_ok) && !combo) run = sel;

    // Full screen, sized from the window: the game's own menus are big and so is this.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float W = vp->WorkSize.x, H = vp->WorkSize.y;
    const float px = std::clamp(H * 0.027f, 15.0f, 64.0f);   // body text height in pixels (29 at 1080p, 58 at 4K)
    ImGui::SetNextWindowPos(vp->WorkPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(vp->WorkSize, ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(kPaper));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kInk));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(W * 0.05f, H * 0.05f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 2.0f));
    if (ImGui::Begin("##swsmenu", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollWithMouse)) {
      ImGui::PushFont(TextFont(), px);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const float fs = px;
      ImFont* disp = DisplayFont();
      const float dfs = px * 1.15f;   // Impact labels: a little bigger than body text
      const ImVec2 o = ImGui::GetCursorScreenPos();
      const float content_w = W * 0.90f, list_w = content_w * 0.56f, gap = content_w * 0.04f, panel_w = content_w - list_w - gap;
      auto dtext = [&](ImDrawList* d, ImVec2 p, ImU32 c, const char* t, float size) { d->AddText(disp, size, p, c, t); };

      // Title and subtitle banner.
      {
        const ImVec2 p = ImGui::GetCursorScreenPos(); const float ts = px * 3.0f;
        dtext(dl, p, kInk, "RECOMP MENU", ts);
        ImGui::Dummy(ImVec2(TextSize(disp, ts, "RECOMP MENU").x, ts * 1.05f));
      }
      {
        const char* sub = "SHAUN WHITE SNOWBOARDING  /  PC";
        const ImVec2 p = ImGui::GetCursorScreenPos(); const float h = dfs * 1.5f, w = TextSize(disp, dfs, sub).x + fs * 3.0f;
        Brush(dl, p, ImVec2(p.x + w, p.y + h), kInk);
        dtext(dl, ImVec2(p.x + fs * 0.6f, p.y + (h - dfs) * 0.5f), IM_COL32_WHITE, sub, dfs);
        ImGui::Dummy(ImVec2(w, h + fs * 0.9f));
      }

      // Tabs: LB [ GAME  VIDEO  AUDIO  CONTROLS  CHEATS ] RB
      {
        const ImVec2 p = ImGui::GetCursorScreenPos(); const float tfs = px * 1.4f, h = tfs * 1.5f;
        float x = p.x;
        auto pill = [&](const char* t) {
          const ImVec2 ts = TextSize(disp, dfs, t);
          dl->AddRectFilled(ImVec2(x, p.y + h * 0.15f), ImVec2(x + ts.x + fs * 0.9f, p.y + h * 0.85f), kSmoke, fs * 0.3f);
          dtext(dl, ImVec2(x + fs * 0.45f, p.y + (h - dfs) * 0.5f), IM_COL32_WHITE, t, dfs);
          x += ts.x + fs * 1.6f;
        };
        pill(kInName[std::clamp(g_labels.load(), 0, 2)][kInLB]);
        for (int i = 0; i < ntabs; ++i) {
          const char* t = tabs_[i].name; const float tw = TextSize(disp, tfs, t).x + fs * 2.6f;
          if (i == tab_) { Brush(dl, ImVec2(x, p.y), ImVec2(x + tw, p.y + h), kInk); dtext(dl, ImVec2(x + fs * 0.7f, p.y + (h - tfs) * 0.5f), IM_COL32_WHITE, t, tfs); }
          else dtext(dl, ImVec2(x + fs * 0.7f, p.y + (h - tfs) * 0.5f), kSmoke, t, tfs);
          x += tw + fs * 0.4f;
        }
        pill(kInName[std::clamp(g_labels.load(), 0, 2)][kInRB]);
        ImGui::Dummy(ImVec2(content_w, h + fs * 0.7f));
      }

      // Left: the options. Scrolls with the selection when the list is taller than the screen.
      const float body_top = ImGui::GetCursorScreenPos().y, footer_h = fs * 2.8f;
      const float body_h = std::max(fs * 4.0f, o.y + (H - H * 0.10f) - body_top - footer_h);
      ImGui::BeginChild("##list", ImVec2(list_w, body_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
      {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        for (int i = 0; i < n; ++i) {
          const Item& it = items[i];
          const ImVec2 p = ImGui::GetCursorScreenPos();
          if (!it.run) {   // section heading: a short black brush banner
            ImGui::Dummy(ImVec2(list_w, fs * 0.45f));
            const ImVec2 q = ImGui::GetCursorScreenPos();
            const float h = dfs * 1.45f, w = TextSize(disp, dfs, it.label.c_str()).x + fs * 2.8f;
            Brush(ldl, q, ImVec2(q.x + w, q.y + h), kInk);
            dtext(ldl, ImVec2(q.x + fs * 0.5f, q.y + (h - dfs) * 0.5f), IM_COL32_WHITE, it.label.c_str(), dfs);
            ImGui::Dummy(ImVec2(w, h + fs * 0.15f));
            continue;
          }
          const float h = fs * 1.6f;
          const std::string id = "##i" + std::to_string(i);
          if (ImGui::InvisibleButton(id.c_str(), ImVec2(list_w - fs, h))) { sel = i; run = i; }
          const bool on = sel == i;
          if (on) {
            Brush(ldl, ImVec2(p.x, p.y), ImVec2(p.x + list_w - fs * 0.2f, p.y + h), kInk);
            if (dy) ImGui::SetScrollHereY(0.4f);
          } else if (ImGui::IsItemHovered()) ldl->AddRectFilled(p, ImVec2(p.x + list_w - fs * 2.0f, p.y + h), IM_COL32(0, 0, 0, 28));
          const float ty = p.y + (h - fs) * 0.5f;
          ldl->AddText(ImVec2(p.x + fs * 0.8f, ty), on ? IM_COL32_WHITE : kInk, it.label.c_str());
          if (RestartNeeded(it.ini)) {   // changed, but only read at start
            const float tfs = fs * 0.62f, tx = p.x + fs * 1.4f + ImGui::CalcTextSize(it.label.c_str()).x;
            const ImVec2 ts = TextSize(TextFont(), tfs, "RESTART NEEDED");
            ldl->AddRectFilled(ImVec2(tx, p.y + h * 0.5f - tfs * 0.75f), ImVec2(tx + ts.x + tfs, p.y + h * 0.5f + tfs * 0.75f), IM_COL32(200, 60, 30, 255), tfs * 0.3f);
            ldl->AddText(TextFont(), tfs, ImVec2(tx + tfs * 0.5f, p.y + (h - tfs) * 0.5f), IM_COL32_WHITE, "RESTART NEEDED");
          }
          if (it.state) {   // short value on the row; the full text is in the panel
            std::string v = it.state();
            const size_t cut = v.find("   (");
            if (cut != std::string::npos) v.resize(cut);
            const float vw = ImGui::CalcTextSize(v.c_str()).x;
            ldl->AddText(ImVec2(p.x + list_w - fs * 3.4f - vw, ty), on ? IM_COL32(215, 215, 215, 255) : kSmoke, v.c_str());
          }
        }
      }
      ImGui::EndChild();

      // Right: what the selected option does.
      ImGui::SameLine(0.0f, gap);
      ImGui::BeginChild("##about", ImVec2(panel_w, body_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
      if (selectable(sel)) {
        const Item& it = items[sel];
        ImDrawList* pdl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        pdl->AddRectFilled(ImVec2(p.x - fs * 0.7f, p.y), ImVec2(p.x - fs * 0.55f, p.y + body_h), kInk);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + panel_w - fs);
        ImGui::PushFont(disp, px * 1.7f);
        ImGui::TextWrapped("%s", it.label.c_str());
        ImGui::PopFont();
        if (it.state) {
          ImGui::Dummy(ImVec2(1.0f, fs * 0.3f));
          ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kSmoke));
          ImGui::TextWrapped("Now: %s", it.state().c_str());
          ImGui::PopStyleColor();
        }
        if (RestartNeeded(it.ini)) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(IM_COL32(200, 60, 30, 255)));
          ImGui::TextWrapped("Restart the game to use this.");
          ImGui::PopStyleColor();
        }
        ImGui::Dummy(ImVec2(1.0f, fs * 0.7f));
        ImGui::TextWrapped("%s", it.desc.c_str());
        ImGui::PopTextWrapPos();
      }
      ImGui::EndChild();

      // Footer: pad prompts.
      {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float r = fs * 0.8f, cy = p.y + fs * 1.3f;
        PadBadge(dl, ImVec2(p.x + r, cy), r, kInA);
        dtext(dl, ImVec2(p.x + r * 2.5f, cy - dfs * 0.5f), kInk, "SELECT", dfs);
        const float bx = p.x + fs * 7.5f;
        PadBadge(dl, ImVec2(bx + r, cy), r, kInB);
        dtext(dl, ImVec2(bx + r * 2.5f, cy - dfs * 0.5f), kInk, "BACK", dfs);
        dl->AddText(ImVec2(p.x + fs * 14.0f, cy - fs * 0.5f), kSmoke,
                    (std::string(kInName[std::clamp(g_labels.load(), 0, 2)][kInLB]) + " / " + kInName[std::clamp(g_labels.load(), 0, 2)][kInRB] +
                     ": tabs     " + StartName() + " + " + InName(kInBack) +
                     ", both sticks or F9: close     Keys: arrows, Enter, Q / E, Esc").c_str());
        ImGui::Dummy(ImVec2(content_w, footer_h));
      }
      ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
    if (run >= 0 && selectable(run)) { items[run].run(); SettingsSave(); }
  }

  // Shown for a few seconds after the game's downloadable content button.
  void DrawDlcMessage() {
    if (SwsNow() - g_dlc_msg_t.load() > 5.0) return;
    const char* text = "Downloadable content isn't available in the PC version.";
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float fs = std::clamp(vp->WorkSize.y * 0.03f, 15.0f, 64.0f);
    ImGui::PushFont(TextFont(), fs);
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::PopFont();
    const ImVec2 p(vp->WorkPos.x + (vp->WorkSize.x - tw) * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.82f);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(p.x - fs, p.y - fs * 0.5f), ImVec2(p.x + tw + fs, p.y + fs * 1.5f), IM_COL32(16, 16, 16, 230));
    dl->AddText(TextFont(), fs, p, IM_COL32_WHITE, text);
  }

  // Frame rate counter, top right of the 16:9 picture.
  void DrawFps() {
    float fps = 0.0f, worst = 0.0f;
    if (!g_fps_show.load() || !FrameStats(&fps, &worst)) return;
    char text[64]; std::snprintf(text, sizeof(text), "%.0f FPS   longest %.0f ms", fps, worst);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float x0 = vp->WorkPos.x, y0 = vp->WorkPos.y, w = vp->WorkSize.x, h = vp->WorkSize.y;
    if (w <= 0.0f || h <= 0.0f) return;
    if (w * 9.0f > h * 16.0f) { const float pw = h * 16.0f / 9.0f; x0 += (w - pw) * 0.5f; w = pw; }
    else { const float ph = w * 9.0f / 16.0f; y0 += (h - ph) * 0.5f; h = ph; }
    const float fs = std::clamp(h * 0.022f, 13.0f, 48.0f), m = fs * 1.5f;
    ImGui::PushFont(TextFont(), fs);
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::PopFont();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 p(x0 + w - m - tw - fs, y0 + m);
    dl->AddRectFilled(p, ImVec2(p.x + tw + fs, p.y + fs * 1.5f), IM_COL32(16, 16, 16, 190));
    dl->AddText(TextFont(), fs, ImVec2(p.x + fs * 0.5f, p.y + fs * 0.25f), IM_COL32_WHITE, text);
  }

  // Bottom-left banner while the GPU builds shaders/pipelines (new effects compile in the background, and the cache keeps
  // them for next time). "While building" stays up a moment after it ends so a burst doesn't flicker.
  void DrawShaderIndicator() {
    const int mode = g_shader_overlay.load();
    if (!mode) return;
    uint64_t created = 0;
    const PipelineStatusFn fn = PipelineStatus();
    const bool busy = fn && fn(&created) != 0;
    const double t = SwsNow();
    if (busy) shader_busy_t_ = t;
    const bool recent = t - shader_busy_t_ < 1.5;
    if (mode == 1 && !recent) return;
    if (!fn && mode == 1) return;

    char text[96];
    if (!fn) std::snprintf(text, sizeof(text), "SHADER STATUS NOT AVAILABLE (REBUILD THE SDK)");
    else if (recent) {
      static const char* dots[] = {"", ".", "..", "..."};
      std::snprintf(text, sizeof(text), "COMPILING SHADERS%-3s  %llu READY", dots[int(t * 3.0) % 4], (unsigned long long)created);
    } else std::snprintf(text, sizeof(text), "SHADERS READY: %llu", (unsigned long long)created);

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float x0 = vp->WorkPos.x, y0 = vp->WorkPos.y, w = vp->WorkSize.x, h = vp->WorkSize.y;
    if (w > 0.0f && h > 0.0f) {   // stay inside the centred 16:9 picture
      if (w * 9.0f > h * 16.0f) { const float pw = h * 16.0f / 9.0f; x0 += (w - pw) * 0.5f; w = pw; }
      else { const float ph = w * 9.0f / 16.0f; y0 += (h - ph) * 0.5f; h = ph; }
    }
    const float fs = std::clamp(vp->WorkSize.y * 0.022f, 13.0f, 48.0f), m = fs * 1.5f;
    ImGui::SetNextWindowPos(ImVec2(x0 + m, y0 + h - m), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground;
    if (ImGui::Begin("##swsshaders", nullptr, flags)) {
      ImGui::PushFont(TextFont(), fs);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float tw = ImGui::CalcTextSize(text).x, bh = fs * 1.6f, bw = tw + fs * 3.2f;
      Brush(dl, p, ImVec2(p.x + bw, p.y + bh), recent ? kInk : IM_COL32(16, 16, 16, 170));
      dl->AddText(ImVec2(p.x + fs * 0.7f, p.y + (bh - fs) * 0.5f), IM_COL32_WHITE, text);
      ImGui::Dummy(ImVec2(bw, bh));
      ImGui::PopFont();
    }
    ImGui::End();
  }

  // Small always-on list of the focus-power controls, shown while a rider exists. No input, no focus.
  void DrawHud() {
    const int where = g_hud.load();
    if (!where) return;
    uint8_t* base = SwsBase(); const uint32_t c = Rider();
    if (!c) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const bool right = where == 2 || where == 4, bottom = where >= 3;
    const float m = 24.0f;
    // The game picture is 16:9 and centred; on a wider (or taller) window the rest is black bars. Keep the box inside the picture.
    float x0 = vp->WorkPos.x, y0 = vp->WorkPos.y, w = vp->WorkSize.x, h = vp->WorkSize.y;
    if (w > 0.0f && h > 0.0f) {
      if (w * 9.0f > h * 16.0f) { const float pw = h * 16.0f / 9.0f; x0 += (w - pw) * 0.5f; w = pw; }
      else { const float ph = w * 9.0f / 16.0f; y0 += (h - ph) * 0.5f; h = ph; }
    }
    ImGui::SetNextWindowPos(ImVec2(x0 + (right ? w - m : m), y0 + (bottom ? h - m : m)), ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowBgAlpha(0.45f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (ImGui::Begin("##swshud", nullptr, flags)) {
      const int mask = base[c + 0x24] & kAllPowers;
      const float focus = RdF(base, c + 0x1C);
      int have = 0; for (int b = 0; b < 4; ++b) have += (mask >> b) & 1;
      ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "FOCUS POWERS  %d/4   focus %.0f", have, focus);
      // The game's X / A / RT / R3, shown as the physical button that sends them (button remapping, CONTROLS tab).
      ImGui::Text("%-7s Focus on / off", PhysName(kInX));                    // confirmed: every FocusToggleEvent had X held
      ImGui::Text("%-7s Power Shove  (Focus on, moving)   ?", PhysName(kInA));
      ImGui::Text("%-7s Big Air  (Focus on: hold, let go at the lip)   ?", PhysName(kInRT));
      if (g_boost_climbing.load()) ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "LS up   Speed Boost: climbing, heading held (stick left / right turns)");
      else ImGui::Text("LS up   Speed Boost  (Focus on)%s", g_boost.load() ? "  + uphill push" : "");
      if (g_push_power.load()) {
        const double since = SwsNow() - g_push_t.load();
        if (since < 2.5) ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%-7s Force Push: hit %u of %u riders in range", PhysName(kInR3), g_push_hit.load(), g_push_seen.load());
        else ImGui::Text("%-7s Force Push  (Focus on: click the right stick)", PhysName(kInR3));
      }
      const double ago = SwsNow() - g_evt_t.load(); const int kind = g_evt_kind.load();
      if (kind >= 0 && ago < 1.0) ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s - held: %s", kEvtName[kind], PadText(g_evt_pad.load()).c_str());
      else if (kind >= 0) ImGui::TextDisabled("last: %s - held: %s", kEvtName[kind], PadText(g_evt_pad.load()).c_str());
      else ImGui::TextDisabled("? = not confirmed. Use a power: this line shows the buttons");
      ImGui::TextDisabled("START+BACK, both sticks or F9: recomp menu");
    }
    ImGui::End();
  }

 private:
  struct Tab { const char* name; std::vector<Item> items; };
  std::vector<Tab> tabs_;
  int controls_tab_ = -1;
  std::vector<int> sel_;
  int tab_ = 0;
  WORD prev_ = 0;
  bool kdown_[256] = {};
  bool close_on_b_ = false;
  double r3_t_ = -1.0e9;
  bool r3_alone_ = false;
  double shader_busy_t_ = -1.0e9;
};

rex::ui::ImGuiDrawer* g_drawer = nullptr;
}  // namespace

// ---- condition hooks (run on game threads; they only read/flip atomics) ----
// They only answer "yes" once a rider has been on a mountain (g_started). At the title screen and while a save is being
// loaded the game asks its own questions with the same conditions, and must get its own answers.
extern "C" REX_FUNC(sub_8290A488) {   // ItemUnlockedConditionClip::Evaluate(this) -> bool
  __imp__sub_8290A488(ctx, base);
  ++g_seen_items;
  if (!(ctx.r3.u32 & 0xFF)) { ++g_false_items; if (g_pass_items && g_started) ctx.r3.u64 = 1; }
}
extern "C" REX_FUNC(sub_829547C8) {   // MountainAvailableConditionClip::Evaluate(this) -> bool
  __imp__sub_829547C8(ctx, base);
  ++g_seen_mountains;
  if (!(ctx.r3.u32 & 0xFF)) { ++g_false_mountains; if (g_pass_mountains && g_started) ctx.r3.u64 = 1; }
}
extern "C" REX_FUNC(sub_8299E5E8) {   // RequirementConditionClip::Evaluate(this) -> bool
  __imp__sub_8299E5E8(ctx, base);
  ++g_seen_requirements;
  if (!(ctx.r3.u32 & 0xFF)) { ++g_false_requirements; if (g_pass_requirements && g_started) ctx.r3.u64 = 1; }
}

// ---- extra content / downloadable content button ----
// sub_82987150(page, id) is the menus' "go to page id". Id 0x12 is not a page: it launches LinkApp.xex, the disc's separate
// Xbox Live program (sub_8290B520), which ends the game (run_20261221_225154.log). Skipping only the launch was not enough:
// the function then hides the current page and finds no page 0x12 to show (blank screen, seen 2026-12-21). So the whole
// change is refused; the current page stays up and active, as it does for id 0xF, the quit question.
extern "C" REX_FUNC(sub_82987150) {
  if (ctx.r4.u32 == 0x12) {
    g_dlc_msg_t = SwsNow();
    REXLOG_INFO("sws: downloadable content button: page change refused, LinkApp.xex not started");
    return;
  }
  __imp__sub_82987150(ctx, base);
}

// ---- focus hooks ----
// sub_827E0B68(FocusComponent* this): for the local rider only, writes this+0x24 / this+0x1C into the save block. A sentinel in
// the save block tells us whether this call was for the local rider; that is how the menu learns which component is the player's.
extern "C" REX_FUNC(sub_827E0B68) {
  const uint32_t self = ctx.r3.u32;
  uint32_t save = Readable(base, kSavePtr, 4) ? Rd32(base, kSavePtr) : 0;
  if (!Readable(base, save, 0x10) || !Readable(base, self, 0x9C)) { __imp__sub_827E0B68(ctx, base); return; }
  if (g_keep_powers && self == g_rider_focus.load()) base[self + 0x24] |= kAllPowers;
  const uint32_t old = Rd32(base, save + 8);
  Wr32(base, save + 8, kSentinel);
  __imp__sub_827E0B68(ctx, base);
  if (Rd32(base, save + 8) != kSentinel) {             // the game wrote it: this is the local rider
    ++g_focus_syncs;
    if (!g_started.exchange(true)) REXLOG_INFO("sws cheats: first rider, cheats may act now (respect {}, money {})", RespectText(), MoneyText());
    RiderPhysTick(base, self);
    if (g_rider_focus.exchange(self) != self) REXLOG_INFO("sws cheats: local rider FocusComponent {:08X}, mask {:02X}", self, int(base[self + 0x24]));
    if (g_keep_powers && (base[self + 0x24] & kAllPowers) != kAllPowers) {
      base[self + 0x24] |= kAllPowers; base[self + 0x98] = 1;
      Wr32(base, save + 8, uint32_t(base[self + 0x24]));
    }
  } else {
    Wr32(base, save + 8, old == kSentinel ? 0 : old);
  }
}
// sub_827E0028(FocusComponent* this, f1 = new amount). "Always full": ask for a very large amount for the local rider and let the
// game's own clamp bring it down to the maximum.
extern "C" REX_FUNC(sub_827E0028) {
  const uint32_t self = ctx.r3.u32;
  if (self && self == g_rider_focus.load() && Readable(base, self, 0x24)) {
    FocusUse(RdF(base, self + 0x1C), float(ctx.f1.f64));   // which buttons are held when the game spends focus
    if (g_full_focus) ctx.f1.f64 = 1.0e6;
  }
  __imp__sub_827E0028(ctx, base);
}

// The three focus events come out of per-class pools; these getters run right before the game fills and sends one.
extern "C" REX_FUNC(sub_827C8DC0) { __imp__sub_827C8DC0(ctx, base); FocusEvent(0); }
extern "C" REX_FUNC(sub_827C8EC8) { __imp__sub_827C8EC8(ctx, base); FocusEvent(1); }
extern "C" REX_FUNC(sub_827C72D0) { __imp__sub_827C72D0(ctx, base); FocusEvent(2); }

// ---- DLC diagnostics ----
// sub_821FCCC0(this): formats the mount name of a content package: "SAV%08X" (this+4 == 1), "DLC%08X" (2), "PUB%08X" (other).
// A DLC line in the log means the engine found a marketplace package and is mounting it.
extern "C" REX_FUNC(sub_821FCCC0) {
  const uint32_t self = ctx.r3.u32;
  const uint32_t type = Readable(base, self, 8) ? Rd32(base, self + 4) : 0xFFFFFFFFu;
  __imp__sub_821FCCC0(ctx, base);
  const int k = type == 1 ? 0 : type == 2 ? 1 : 2;
  const uint32_t n = ++g_mounts[k];
  if (n <= 6) REXLOG_INFO("sws content: engine is mounting a {} package (type {}, #{})", k == 0 ? "save" : k == 1 ? "DLC" : "publisher", type, n);
}

// ---- out of bounds (challenges) ----
// sub_82943D78(rules* this, bool out, f1, f2): the rider left (out = 1) or re-entered (out = 0) the course of the running
// challenge. With the cheat on every "left" is passed on as "re-entered": the game stops its own countdown and hides its warning.
extern "C" REX_FUNC(sub_82943D78) {
  if (ctx.r4.u32 & 0xFF) {
    const uint32_t n = ++g_oob_seen;
    if (g_no_oob) { ++g_oob_blocked; ctx.r4.u64 = 0; }
    if (n <= 20 || (n % 100) == 0) REXLOG_INFO("sws: challenge out-of-bounds #{} - {}", n, g_no_oob.load() ? "ignored" : "countdown started by the game");
  }
  __imp__sub_82943D78(ctx, base);
}
// sub_82945A98(rules* this), per frame: warning + abort when the countdown at this+0x10 runs out. If a countdown is already
// running when the cheat is switched on, stop it (start == end means "not running") and send the game's own "back in bounds".
extern "C" REX_FUNC(sub_82945A98) {
  const uint32_t self = ctx.r3.u32;
  if (g_no_oob && Readable(base, self, 0x38)) {
    const uint64_t start = Rd64(base, self + 0x10);
    if (start != Rd64(base, self + 0x18)) {
      Wr64(base, self + 0x18, start); Wr64(base, self + 0x20, 0);
      base[self + 0x35] = 0;
      REXLOG_INFO("sws: challenge out-of-bounds countdown stopped");
      if (base[self + 0x34]) {
        base[self + 0x34] = 0;
        ctx.r3.u64 = self; ctx.r4.u64 = 0;
        __imp__sub_82945BF0(ctx, base);
        ctx.r3.u64 = self;
      }
    }
  }
  __imp__sub_82945A98(ctx, base);
}

// ---- kill request ----
// sub_829781F0(behaviour* this): asks for the rider to die (sets the blackboard byte that becomes a DyingEvent). Counted and
// logged so we learn what raises it; dropped when "Ignore kill requests" is on.
extern "C" REX_FUNC(sub_829781F0) {
  const uint32_t n = ++g_death_seen; const bool drop = g_no_death.load();
  if (n <= 30 || (n % 200) == 0) REXLOG_INFO("sws: rider kill request #{} (object {:08X}) - {}", n, ctx.r3.u32, drop ? "ignored" : "passed to the game");
  if (drop) { ++g_death_blocked; return; }
  __imp__sub_829781F0(ctx, base);
}

// ---- board physics ----
// sub_82745468(BoardComponent* this): the board's update, once per physics step, for every rider. For the local rider's
// board the uphill boost adds its bit of speed right before the game applies its own forces.
extern "C" REX_FUNC(sub_82745468) {
  const uint32_t self = ctx.r3.u32;
  if (self && self == g_rider_board.load()) BoardTick(ctx, base, self);
  __imp__sub_82745468(ctx, base);
}

// ---- ragdoll / bail diagnostics (2026-12-06: does this game ever build a ragdoll, and when does it raise a bail?) ----
// The local rider has no RagdollComponent among its 26 components, but the classes and the rider code that looks one up
// (sub_8284A290) are in the image. These three hooks only count and log.
extern "C" REX_FUNC(sub_825550C8) {
  const uint32_t self = ctx.r3.u32;
  __imp__sub_825550C8(ctx, base);
  const uint32_t n = ++g_ragdolls;
  if (g_dev_log && (n <= 10 || (n % 100) == 0)) REXLOG_INFO("sws ragdoll: RagdollComponent #{} constructed at {:08X}", n, self);
}
extern "C" REX_FUNC(sub_827A09E0) {
  const uint32_t self = ctx.r3.u32;
  __imp__sub_827A09E0(ctx, base);
  const uint32_t n = ++g_ctl_ragdolls;
  if (g_dev_log && (n <= 10 || (n % 100) == 0)) REXLOG_INFO("sws ragdoll: ControlledRagdollComponent #{} constructed at {:08X}", n, self);
}
extern "C" REX_FUNC(sub_827C8218) {
  __imp__sub_827C8218(ctx, base);
  static std::atomic<double> last{-1.0e9};
  const uint32_t n = ++g_bails; const double t = SwsNow();
  if (g_dev_log && (n <= 20 || t - last.load() >= 1.0)) { last = t; REXLOG_INFO("sws bail: BailingEvent #{} raised (any rider); local rider at {:.1f} m/s", n, g_rider_speed.load()); }
}

// ---- other riders ----
// sub_828DC848(SWNPCHerderManager* this): the update that spawns and removes the other riders. Before it: the rider count.
// After it, on the same thread and with the member list it just maintained: Force Push.
extern "C" REX_FUNC(sub_828DC848) {
  const uint32_t mgr = ctx.r3.u32;
  std::unique_lock<std::mutex> lk(g_herd_mu, std::try_to_lock);
  if (!lk.owns_lock() || !Readable(base, mgr, 0x220)) { __imp__sub_828DC848(ctx, base); return; }
  HerderBefore(base, mgr);
  __imp__sub_828DC848(ctx, base);
  HerderAfter(ctx, base, mgr);
}

bool SwsMenuOpen() { return g_open.load(); }

// The game's main thread ended: quit from the game's own menu, or the window is already closing. The SDK would now take
// everything apart piece by piece, which corrupted the heap (exit code 0xC0000374, run_20261221_225154.log). Close the
// window instead, the same clean way out as this menu's Quit: ReXApp::OnClosing flushes the log and ends the process.
void SwsGuestExited() {
  SettingsSave();
  REXLOG_INFO("sws: the game ended, closing the window");
  EnumWindows(CloseOwnWindow, LPARAM(GetCurrentProcessId()));
  Sleep(10000);   // the process is gone long before this; if no window took the message, the SDK's own way out follows
}

// Button remapping for the pad hook (sws_auto.cpp): the game's XINPUT_STATE buttons and triggers, rewritten in place.
void SwsRemapPad(uint16_t& buttons, uint8_t& lt, uint8_t& rt) {
  if (!g_remap_on.load(std::memory_order_relaxed)) return;
  uint8_t level[kPadIns];
  for (int i = 0; i < kPadIns; ++i) level[i] = i == kInLT ? lt : i == kInRT ? rt : (buttons & kInBit[i]) ? 255 : 0;
  uint16_t out = buttons; uint8_t olt = 0, ort = 0;
  for (int i = 0; i < kPadIns; ++i) out &= uint16_t(~kInBit[i]);
  for (int p = 0; p < kPadIns; ++p) {
    const int g = g_pmap[p].load(std::memory_order_relaxed); const uint8_t v = level[p];
    if (g == kInLT) olt = std::max(olt, v);
    else if (g == kInRT) ort = std::max(ort, v);
    else if (g < kPadIns && v > 30) out |= kInBit[g];
  }
  buttons = out; lt = olt; rt = ort;
}
// The SDK's OnConfigureFonts hook (sws_app.h): Windows' Impact and Segoe UI Semibold for the menu, baked large.
void SwsConfigureFonts(ImFontAtlas* atlas) {
  char win[MAX_PATH] = {};
  if (!GetWindowsDirectoryA(win, MAX_PATH)) return;
  const std::string dir = std::string(win) + "\\Fonts\\";
  static const ImWchar ranges[] = {0x0020, 0x00FF, 0};
  auto load = [&](std::initializer_list<const char*> names, float size) -> ImFont* {
    for (const char* name : names) {
      const std::string path = dir + name;
      if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
      ImFontConfig cfg;
      cfg.OversampleH = 2; cfg.OversampleV = 1;
      if (ImFont* f = atlas->AddFontFromFileTTF(path.c_str(), size, &cfg, ranges)) return f;
    }
    return nullptr;
  };
  g_font_text = load({"seguisb.ttf", "segoeui.ttf", "arial.ttf"}, 48.0f);
  g_font_display = load({"impact.ttf", "arialbd.ttf"}, 64.0f);
  REXLOG_INFO("sws: menu fonts {} / {}", g_font_text ? "Segoe UI" : "built-in", g_font_display ? "Impact" : "built-in");
}

void SwsCreateMenu(rex::ui::ImGuiDrawer* drawer) {
  g_drawer = drawer;
  SettingsLoad();
  ApplyLive();
  AutoParse();
  new Menu(drawer);   // registers itself with the drawer, lives for the session
  REXLOG_INFO("sws: cheat menu ready - F9 or L3+R3");
}
void SwsInstallMenuInputGate() {
  auto* rt = rex::Runtime::instance();
  auto* in = rt ? static_cast<rex::input::InputSystem*>(rt->input_system()) : nullptr;
  if (!in || !g_drawer) { REXLOG_WARN("sws: menu input gate not installed"); return; }
  in->SetActiveCallbacks([] { return !g_open.load(); },
                         [] { return !g_open.load() && !g_drawer->GetIO().WantCaptureMouse; });
  REXLOG_INFO("sws: menu input gate installed");
}
