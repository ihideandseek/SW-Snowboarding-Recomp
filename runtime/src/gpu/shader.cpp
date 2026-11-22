// Xenos shader microcode -> HLSL translator.
//
// The microcode encoding and the instruction semantics follow the documentation in the Xenia project
// (BSD-3-Clause, src/xenia/gpu/ucode.h). Shaders without loops, calls or jumps become straight-line HLSL;
// shaders with them are emitted as a small control-flow state machine (switch on the CF index in a loop).
#include "shader.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <vector>

namespace gpu::shader {
namespace {

// ---- control flow -------------------------------------------------------------------------------------
enum Cf : uint32_t {
    kNop = 0, kExec = 1, kExecEnd = 2, kCondExec = 3, kCondExecEnd = 4, kCondExecPred = 5, kCondExecPredEnd = 6,
    kLoopStart = 7, kLoopEnd = 8, kCondCall = 9, kReturn = 10, kCondJmp = 11, kAlloc = 12,
    kCondExecPredClean = 13, kCondExecPredCleanEnd = 14, kMarkVsFetchDone = 15,
};

struct CfInstr {
    uint32_t w0, w1;  // w1 holds the upper 16 bits
    uint32_t op() const { return (w1 >> 12) & 0xF; }
    // exec family
    uint32_t address() const { return w0 & 0xFFF; }
    uint32_t count() const { return (w0 >> 12) & 7; }
    uint32_t sequence() const { return (w0 >> 16) & 0xFFF; }
    uint32_t bool_address() const { return (w1 >> 2) & 0xFF; }  // cond exec
    bool condition() const { return (w1 >> 10) & 1; }          // cond exec / pred / call / jmp / loop end
    // loop / call / jmp
    uint32_t target() const { return w0 & 0x1FFF; }
    bool is_repeat() const { return (w0 >> 13) & 1; }
    uint32_t loop_id() const { return (w0 >> 16) & 0x1F; }
    bool predicated_break() const { return (w0 >> 21) & 1; }
    bool unconditional() const { return (w0 >> 13) & 1; }
    bool predicated() const { return (w0 >> 14) & 1; }
};

bool is_exec(uint32_t op) {
    return op == kExec || op == kExecEnd || op == kCondExec || op == kCondExecEnd || op == kCondExecPred ||
           op == kCondExecPredEnd || op == kCondExecPredClean || op == kCondExecPredCleanEnd;
}
bool is_end(uint32_t op) {
    return op == kExecEnd || op == kCondExecEnd || op == kCondExecPredEnd || op == kCondExecPredCleanEnd;
}

const char kComp[] = "xyzw";

std::string fmt(const char* f, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

std::string flt(float v) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.9g", v);
    std::string s = buf;
    if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
    return s;
}

const char* kPrelude = R"(
cbuffer XeFloat : register(b0) { float4 xe_c[256]; };
cbuffer XeSys : register(b1) {
  uint4 xe_bools[2];
  uint4 xe_loops[8];
  float4 xe_ndc_scale;
  float4 xe_ndc_offset;
  int xe_base_index; int xe_param_gen; uint xe_alpha_func; float xe_alpha_ref;
  uint xe_vte_flags; uint xe_color_exp_bias; float xe_pos_scale; uint xe_pad0;
  uint4 xe_vfetch[96];
  uint4 xe_tex_info[32];
  float4 xe_tex_size[32];
};
static float4 r[64];
static float ps;
static bool p0;
static int a0;
static int aL;
static float xe_lod;
uint xe_bool(uint i) { return (xe_bools[i >> 7][(i >> 5) & 3] >> (i & 31)) & 1; }
uint xe_loop(uint i) { return xe_loops[i >> 2][i & 3]; }
float xe_m(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }
float4 xe_m4(float4 a, float4 b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }
float xe_dp4(float4 a, float4 b) { float4 m = xe_m4(a, b); return (m.x + m.y) + (m.z + m.w); }
float xe_dp3(float4 a, float4 b) { float4 m = xe_m4(a, b); return (m.x + m.y) + m.z; }
uint xe_swap(uint v, uint e) {
  if (e == 1) return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
  if (e == 2) return (v << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
  if (e == 3) return (v << 16) | (v >> 16);
  return v;
}
uint xe_ubf(uint v, uint off, uint w) { return w >= 32 ? v : (v >> off) & ((1u << w) - 1u); }
int xe_ibf(uint v, uint off, uint w) { return w >= 32 ? int(v) : (int(v << (32 - off - w)) >> (32 - w)); }
float xe_srgb(float c) { return c <= 0.04045 ? c / 12.92 : pow(abs((c + 0.055) / 1.055), 2.4); }
float4 xe_tex_post(float4 v, uint slot) {
  uint info = xe_tex_info[slot].x;
  [unroll] for (uint i = 0; i < 4; i++) {
    uint sgn = (info >> (12 + i * 2)) & 3;
    if (sgn == 2) v[i] = v[i] * 2.0 - 1.0;
    else if (sgn == 3) v[i] = xe_srgb(v[i]);
  }
  float c[6] = {v.x, v.y, v.z, v.w, 0.0, 1.0};
  float4 o = float4(c[min(info & 7, 5)], c[min((info >> 3) & 7, 5)], c[min((info >> 6) & 7, 5)], c[min((info >> 9) & 7, 5)]);
  int e = int(xe_tex_info[slot].y);
  if (e != 0) o *= exp2(float(e));
  return o;
}
float3 xe_cube_dir(float3 c) {
  float s = c.x * 2.0 - 3.0, t = c.y * 2.0 - 3.0;
  uint f = uint(clamp(c.z + 0.5, 0.0, 5.0));
  if (f == 0) return float3(1.0, -t, -s);
  if (f == 1) return float3(-1.0, -t, s);
  if (f == 2) return float3(s, 1.0, t);
  if (f == 3) return float3(s, -1.0, -t);
  if (f == 4) return float3(s, -t, 1.0);
  return float3(-s, -t, -1.0);
}
)";

struct VfetchFormat {
    uint32_t words;
    uint32_t comps;
};

class Translator {
public:
    Translator(const uint32_t* d, uint32_t n, Stage s) : dw_(d), n_(n), stage_(s) {}

    Translated run() {
        for (auto& v : out_.tex_sampler) v = -1;
        parse_cf();
        out_.complex_flow = complex_;
        std::string body;
        if (!complex_) emit_straight(body);
        else emit_state_machine(body);
        if (!error_.empty()) {
            out_.error = error_;
            return out_;
        }
        std::string src = kPrelude;
        if (stage_ == Stage::Vertex) {
            src += "ByteAddressBuffer xe_vmem : register(t0);\n";
            src += "static float4 xe_opos;\nstatic float4 xe_oint[16];\nstatic float4 xe_opts;\nstatic int xe_vfa;\n";
        } else {
            src += "static float4 xe_ocol[4];\nstatic float xe_odepth;\n";
        }
        for (uint32_t slot = 0; slot < 32; slot++) {
            if (!(out_.tex_used & (1u << slot))) continue;
            static const char* types[] = {"Texture2D", "Texture2D", "Texture3D", "TextureCube"};
            src += fmt("%s<float4> xe_t%u : register(t%u);\nSamplerState xe_s%u : register(s%d);\n",
                       types[out_.tex_dim[slot]], slot, slot + 1, slot, out_.tex_sampler[slot]);
        }
        src += "void xe_body() {\n" + body + "}\n";
        if (stage_ == Stage::Vertex) {
            src += R"(
struct XeVSOut { float4 pos : SV_Position; float4 t[16] : TEXCOORD0; };
XeVSOut main(uint vid : SV_VertexID) {
  [unroll] for (int i = 0; i < 64; i++) r[i] = 0.0;
  [unroll] for (int j = 0; j < 16; j++) xe_oint[j] = 0.0;
  xe_opos = float4(0.0, 0.0, 0.0, 1.0);
  ps = 0.0; p0 = false; a0 = 0; aL = 0; xe_lod = 0.0; xe_vfa = 0;
  r[0].x = float(int(vid) + xe_base_index);
  xe_body();
  float4 p = xe_opos;
  float w = (xe_vte_flags & 1) ? p.w : 1.0 / p.w;
  if (xe_vte_flags & 2) p.xy *= w;
  if (xe_vte_flags & 4) p.z *= w;
  XeVSOut o;
  o.pos = float4(p.xyz * xe_ndc_scale.xyz + xe_ndc_offset.xyz * w, w);
  o.t = xe_oint;
  return o;
}
)";
        } else {
            src += "struct XePSIn { float4 pos : SV_Position; float4 t[16] : TEXCOORD0; bool face : SV_IsFrontFace; };\n";
            src += "struct XePSOut {\n";
            for (int i = 0; i < 4; i++)
                if (out_.color_exports & (1u << i)) src += fmt("  float4 c%d : SV_Target%d;\n", i, i);
            if (out_.writes_depth) src += "  float depth : SV_Depth;\n";
            if (!out_.color_exports && !out_.writes_depth) src += "  float4 c0 : SV_Target0;\n";
            src += "};\n";
            src += R"(
XePSOut main(XePSIn i) {
  [unroll] for (int n = 0; n < 16; n++) r[n] = i.t[n];
  [unroll] for (int m = 16; m < 64; m++) r[m] = 0.0;
  [unroll] for (int k = 0; k < 4; k++) xe_ocol[k] = 0.0;
  xe_odepth = i.pos.z;
  ps = 0.0; p0 = false; a0 = 0; aL = 0; xe_lod = 0.0;
  if (xe_param_gen >= 0) r[xe_param_gen & 63] = float4(floor(i.pos.xy * xe_pos_scale) * float2(i.face ? 1.0 : -1.0, 1.0), 0.0, 0.0);
  xe_body();
  if (xe_alpha_func != 7) {
    float a = xe_ocol[0].a;
    bool apass = (xe_alpha_func == 1 && a < xe_alpha_ref) || (xe_alpha_func == 2 && a == xe_alpha_ref) ||
                (xe_alpha_func == 3 && a <= xe_alpha_ref) || (xe_alpha_func == 4 && a > xe_alpha_ref) ||
                (xe_alpha_func == 5 && a != xe_alpha_ref) || (xe_alpha_func == 6 && a >= xe_alpha_ref);
    if (!apass) discard;
  }
  XePSOut o;
)";
            for (int i = 0; i < 4; i++)
                if (out_.color_exports & (1u << i)) src += fmt("  o.c%d = xe_ocol[%d];\n", i, i);
            if (out_.writes_depth) src += "  o.depth = saturate(xe_odepth);\n";
            if (!out_.color_exports && !out_.writes_depth) src += "  o.c0 = 0.0;\n";
            src += "  return o;\n}\n";
        }
        out_.hlsl = std::move(src);
        out_.ok = true;
        return out_;
    }

private:
    const uint32_t* dw_;
    uint32_t n_;
    Stage stage_;
    Translated out_;
    std::vector<CfInstr> cf_;
    bool complex_ = false;
    std::string error_;
    uint32_t last_vfetch_slot_ = 0;
    bool r0_dirty_ = false;     // r0 (the vertex index) may have been overwritten
    bool cur_vfetch_vid_ = false;  // the current vertex fetch is indexed by the vertex index

    // ---- control flow parsing ----
    void parse_cf() {
        uint32_t bound = n_ / 3;
        for (uint32_t i = 0; i < bound; i++) {
            const uint32_t d0 = dw_[i * 3], d1 = dw_[i * 3 + 1], d2 = dw_[i * 3 + 2];
            const CfInstr a{d0, d1 & 0xFFFF}, b{(d1 >> 16) | (d2 << 16), d2 >> 16};
            for (const CfInstr& c : {a, b}) {
                cf_.push_back(c);
                const uint32_t op = c.op();
                if (is_exec(op) && c.count()) bound = std::min(bound, c.address());
                if (op == kLoopStart || op == kLoopEnd || op == kCondCall || op == kReturn || op == kCondJmp)
                    complex_ = true;
            }
        }
        // drop everything after the last unconditional end in straight-line shaders
        if (!complex_) {
            for (size_t i = 0; i < cf_.size(); i++)
                if (cf_[i].op() == kExecEnd) {
                    cf_.resize(i + 1);
                    break;
                }
        }
    }

    std::string exec_condition(const CfInstr& c) {
        switch (c.op()) {
            case kCondExec: case kCondExecEnd: case kCondExecPredClean: case kCondExecPredCleanEnd:
                return fmt("xe_bool(%u) == %u", c.bool_address(), c.condition() ? 1u : 0u);
            case kCondExecPred: case kCondExecPredEnd:
                return c.condition() ? "p0" : "!p0";
            default:
                return "";
        }
    }

    void emit_straight(std::string& s) {
        for (const CfInstr& c : cf_) {
            const uint32_t op = c.op();
            if (!is_exec(op)) continue;
            const std::string cond = exec_condition(c);
            if (!cond.empty()) s += "  if (" + cond + ") {\n";
            emit_exec(c, s);
            if (is_end(op)) s += "  return;\n";
            if (!cond.empty()) s += "  }\n";
            if (op == kExecEnd) break;
        }
    }

    void emit_state_machine(std::string& s) {
        s += "  int lcount[4], liter[4], laL[4], lstep[4], cs[4];\n  int ld = -1, csp = 0;\n";
        s += "  [loop] for (int pc = 0, guard = 0; pc >= 0 && guard < 65536; guard++) {\n  [forcecase] switch (pc) {\n";
        const int n = int(cf_.size());
        for (int k = 0; k < n; k++) {
            const CfInstr& c = cf_[k];
            const uint32_t op = c.op();
            s += fmt("  case %d: {\n", k);
            const std::string next = fmt("pc = %d;", k + 1 < n ? k + 1 : -1);
            if (is_exec(op)) {
                const std::string cond = exec_condition(c);
                if (!cond.empty()) s += "  if (" + cond + ") {\n";
                emit_exec(c, s);
                if (is_end(op)) s += "  pc = -1; break;\n";
                if (!cond.empty()) s += "  }\n";
                s += "  " + next + " break; }\n";
                continue;
            }
            switch (op) {
                case kLoopStart: {
                    const uint32_t id = c.loop_id();
                    s += fmt("  uint lc = xe_loop(%u); int prev_al = aL;\n", id);
                    s += "  ld = min(ld + 1, 3); lcount[ld] = int(lc & 0xFF); liter[ld] = 0;\n";
                    s += "  lstep[ld] = int(lc << 8) >> 24;\n";
                    s += c.is_repeat() ? "  laL[ld] = prev_al;\n" : "  laL[ld] = int((lc >> 8) & 0xFF);\n";
                    s += "  aL = laL[ld];\n";
                    s += fmt("  if (lcount[ld] == 0) { ld--; aL = ld >= 0 ? laL[max(ld, 0)] : 0; pc = %u; } else %s break; }\n",
                             c.target(), next.c_str());
                    break;
                }
                case kLoopEnd: {
                    s += "  if (ld < 0) { " + next + " break; }\n";
                    s += "  liter[ld]++; laL[ld] += lstep[ld]; aL = laL[ld];\n";
                    std::string brk = c.predicated_break() ? (c.condition() ? "p0" : "!p0") : "false";
                    s += fmt("  if (liter[ld] < lcount[ld] && !(%s)) pc = %u;\n", brk.c_str(), c.target());
                    s += "  else { ld--; aL = ld >= 0 ? laL[max(ld, 0)] : 0; " + next + " }\n  break; }\n";
                    break;
                }
                case kCondCall: {
                    const std::string cond = c.unconditional() ? "true"
                                             : c.predicated()  ? (c.condition() ? "p0" : "!p0")
                                                               : fmt("xe_bool(%u) == %u", c.bool_address(), c.condition() ? 1u : 0u);
                    s += fmt("  if (%s && csp < 4) { cs[csp++] = %d; pc = %u; } else %s break; }\n", cond.c_str(), k + 1,
                             c.target(), next.c_str());
                    break;
                }
                case kReturn:
                    s += "  if (csp > 0) pc = cs[--csp]; else " + next + " break; }\n";
                    break;
                case kCondJmp: {
                    const std::string cond = c.unconditional() ? "true"
                                             : c.predicated()  ? (c.condition() ? "p0" : "!p0")
                                                               : fmt("xe_bool(%u) == %u", c.bool_address(), c.condition() ? 1u : 0u);
                    s += fmt("  if (%s) pc = %u; else %s break; }\n", cond.c_str(), c.target(), next.c_str());
                    break;
                }
                default:
                    s += "  " + next + " break; }\n";
                    break;
            }
        }
        s += "  default: pc = -1; break;\n  }\n  }\n";
    }

    void emit_exec(const CfInstr& c, std::string& s) {
        const uint32_t seq = c.sequence();
        for (uint32_t i = 0; i < c.count(); i++) {
            const uint32_t addr = c.address() + i;
            if ((addr + 1) * 3 > n_) {
                error_ = "instruction address out of range";
                return;
            }
            const uint32_t* w = dw_ + addr * 3;
            if ((seq >> (i * 2)) & 1) emit_fetch(w, s);
            else emit_alu(w, s);
        }
    }

    // ---- operands ----
    std::string temp(uint32_t index, bool relative) const {
        return relative ? fmt("r[(%u + aL) & 63]", index) : fmt("r[%u]", index);
    }

    // src: 1..3 (ALU operand index). Returns the full float4 operand with swizzle and modifiers applied.
    std::string alu_src(const uint32_t* w, int src) const {
        const uint32_t reg = (w[2] >> (8 * (3 - src))) & 0xFF;
        const bool is_temp = (w[2] >> (32 - src)) & 1;  // src1_sel bit 31, src2 30, src3 29
        const uint32_t swz = (w[1] >> (8 * (3 - src))) & 0xFF;
        const bool neg = (w[1] >> (27 - src)) & 1;  // src1 26, src2 25, src3 24
        std::string base;
        bool absval;
        if (is_temp) {
            base = temp(reg & 0x3F, reg & 0x40);
            absval = reg & 0x80;
        } else {
            base = const_ref(w, src, reg);
            absval = (w[0] >> 7) & 1;
        }
        std::string sw = ".";
        for (int j = 0; j < 4; j++) sw += kComp[((swz >> (2 * j)) + j) & 3];
        std::string v = base + sw;
        if (absval) v = "abs(" + v + ")";
        if (neg) v = "(-" + v + ")";
        return v;
    }

    bool const_addressed(const uint32_t* w, int src) const {
        const bool c0 = (w[1] >> 31) & 1, c1 = (w[1] >> 30) & 1;
        const bool t1 = (w[2] >> 31) & 1, t2 = (w[2] >> 30) & 1;
        switch (src) {
            case 1: return c0;
            case 2: return t1 ? c0 : c1;
            default: return (t1 && t2) ? c0 : c1;
        }
    }

    std::string const_ref(const uint32_t* w, int src, uint32_t index) const {
        if (!const_addressed(w, src)) return fmt("xe_c[%u]", index);
        const bool a0rel = (w[1] >> 29) & 1;
        return fmt("xe_c[(%u + %s) & 255]", index, a0rel ? "a0" : "aL");
    }

    // scalar operand components: a = W-swizzled component, b = X-swizzled component of src3
    std::string scalar_comp(const uint32_t* w, int which /* 0 = a, 1 = b */) const {
        const std::string v = alu_src(w, 3);  // full swizzled float4 expression
        return "(" + v + ")." + (which == 0 ? "w" : "x");
    }

    // ---- ALU ----
    void emit_alu(const uint32_t* w, std::string& s) {
        const uint32_t vdst = w[0] & 0x3F;
        const bool vdst_rel = (w[0] >> 6) & 1;
        const uint32_t sdst = (w[0] >> 8) & 0x3F;
        const bool sdst_rel = (w[0] >> 14) & 1;
        const bool exp = (w[0] >> 15) & 1;
        const uint32_t vmask = (w[0] >> 16) & 0xF;
        const uint32_t smask = (w[0] >> 20) & 0xF;
        const bool vclamp = (w[0] >> 24) & 1;
        const bool sclamp = (w[0] >> 25) & 1;
        const uint32_t sop = (w[0] >> 26) & 0x3F;
        const bool pred = (w[1] >> 28) & 1;
        const bool pred_cond = (w[1] >> 27) & 1;
        const uint32_t vop = (w[2] >> 24) & 0x1F;

        s += "  {\n";
        if (pred) s += pred_cond ? "  if (p0) {\n" : "  if (!p0) {\n";
        // vector operation
        static const int kVecOperands[32] = {2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 3, 3, 3, 3, 2,
                                             2, 3, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0};
        const int nvo = kVecOperands[vop];
        std::string a = nvo >= 1 ? alu_src(w, 1) : "0.0", b = nvo >= 2 ? alu_src(w, 2) : "0.0",
                    c = nvo >= 3 ? alu_src(w, 3) : "0.0";
        s += "  float4 va = " + (nvo >= 1 ? a : std::string("0.0")) + ";\n";
        if (nvo >= 2) s += "  float4 vb = " + b + ";\n";
        if (nvo >= 3) s += "  float4 vc = " + c + ";\n";
        std::string ve;  // vector result expression
        std::string vside;  // side effects (predicate, kill, a0) applied after reads
        switch (vop) {
            case 0: ve = "va + vb"; break;
            case 1: ve = "xe_m4(va, vb)"; break;
            case 2: ve = "(va >= vb) ? va : vb"; break;
            case 3: ve = "(va < vb) ? va : vb"; break;
            case 4: ve = "float4(va == vb)"; break;
            case 5: ve = "float4(va > vb)"; break;
            case 6: ve = "float4(va >= vb)"; break;
            case 7: ve = "float4(va != vb)"; break;
            case 8: ve = "frac(va)"; break;
            case 9: ve = "trunc(va)"; break;
            case 10: ve = "floor(va)"; break;
            case 11: ve = "xe_m4(va, vb) + vc"; break;
            case 12: ve = "(va == 0.0) ? vb : vc"; break;
            case 13: ve = "(va >= 0.0) ? vb : vc"; break;
            case 14: ve = "(va > 0.0) ? vb : vc"; break;
            case 15: ve = "xe_dp4(va, vb).xxxx"; break;
            case 16: ve = "xe_dp3(va, vb).xxxx"; break;
            case 17: ve = "(xe_m(va.x, vb.x) + xe_m(va.y, vb.y) + vc.x).xxxx"; break;
            case 18:  // cube: operand is .z_xy
                s += "  float3 cv = float3(va.z, va.w, va.x); float4 cr;\n"
                     "  if (abs(cv.z) >= abs(cv.x) && abs(cv.z) >= abs(cv.y)) cr = float4(-cv.y, cv.z < 0.0 ? -cv.x : cv.x, cv.z, cv.z < 0.0 ? 5.0 : 4.0);\n"
                     "  else if (abs(cv.y) >= abs(cv.x)) cr = float4(cv.y < 0.0 ? -cv.z : cv.z, cv.x, cv.y, cv.y < 0.0 ? 3.0 : 2.0);\n"
                     "  else cr = float4(-cv.y, cv.x < 0.0 ? cv.z : -cv.z, cv.x, cv.x < 0.0 ? 1.0 : 0.0);\n"
                     "  cr.z *= 2.0;\n";
                ve = "cr";
                break;
            case 19:
                ve = "((va.x > va.y && va.x > va.z && va.x > va.w) ? va.x : (va.y > va.z && va.y > va.w) ? va.y : (va.z > va.w) ? va.z : va.w).xxxx";
                break;
            case 20: case 21: case 22: case 23: {
                static const char* ops[] = {"==", "!=", ">", ">="};
                const char* o = ops[vop - 20];
                vside += fmt("  p0 = (va.w == 0.0 && vb.w %s 0.0);\n", o);
                ve = fmt("((va.x == 0.0 && vb.x %s 0.0) ? 0.0 : va.x + 1.0).xxxx", o);
                break;
            }
            case 24: case 25: case 26: case 27: {
                static const char* ops[] = {"==", ">", ">=", "!="};
                const char* o = ops[vop - 24];
                s += fmt("  bool vk = any(va %s vb);\n", o);
                ve = "(vk ? 1.0 : 0.0).xxxx";
                if (stage_ == Stage::Pixel) vside += "  if (vk) discard;\n";
                break;
            }
            case 28: ve = "float4(1.0, xe_m(va.y, vb.y), va.z, vb.w)"; break;
            case 29:
                vside += "  a0 = int(clamp(floor(va.w + 0.5), -256.0, 255.0));\n";
                ve = "(va >= vb) ? va : vb";
                break;
            default: ve = "0.0.xxxx"; break;
        }
        s += "  float4 vr = " + ve + ";\n";
        if (vclamp) s += "  vr = saturate(vr);\n";

        // scalar operation
        std::string se;
        std::string sside;
        bool retain = false;
        auto A = [&] { return scalar_comp(w, 0); };
        auto B = [&] { return scalar_comp(w, 1); };
        switch (sop) {
            case 0: se = A() + " + " + B(); break;
            case 1: se = A() + " + ps"; break;
            case 2: se = "xe_m(" + A() + ", " + B() + ")"; break;
            case 3: se = "xe_m(" + A() + ", ps)"; break;
            case 4:
                s += "  float sa = " + A() + ", sb = " + B() + ";\n";
                se = "(ps == -3.402823466e+38 || isinf(ps) || isnan(ps) || isinf(sb) || isnan(sb) || sb <= 0.0) ? -3.402823466e+38 : xe_m(sa, ps)";
                break;
            case 5: s += "  float sa = " + A() + ", sb = " + B() + ";\n"; se = "sa >= sb ? sa : sb"; break;
            case 6: s += "  float sa = " + A() + ", sb = " + B() + ";\n"; se = "sa < sb ? sa : sb"; break;
            case 7: se = "(" + A() + " == 0.0) ? 1.0 : 0.0"; break;
            case 8: se = "(" + A() + " > 0.0) ? 1.0 : 0.0"; break;
            case 9: se = "(" + A() + " >= 0.0) ? 1.0 : 0.0"; break;
            case 10: se = "(" + A() + " != 0.0) ? 1.0 : 0.0"; break;
            case 11: se = "frac(" + A() + ")"; break;
            case 12: se = "trunc(" + A() + ")"; break;
            case 13: se = "floor(" + A() + ")"; break;
            case 14: se = "exp2(" + A() + ")"; break;
            case 15:
                s += "  float sa = " + A() + "; float st = sa == 1.0 ? 0.0 : log2(sa);\n";
                se = "isinf(st) && st < 0.0 ? -3.402823466e+38 : st";
                break;
            case 16: s += "  float sa = " + A() + ";\n"; se = "sa == 1.0 ? 0.0 : log2(sa)"; break;
            case 17:
                s += "  float sa = " + A() + "; float st = sa == 1.0 ? 1.0 : 1.0 / sa;\n";
                se = "isinf(st) ? (st < 0.0 ? -3.402823466e+38 : 3.402823466e+38) : st";
                break;
            case 18:
                s += "  float sa = " + A() + "; float st = sa == 1.0 ? 1.0 : 1.0 / sa;\n";
                se = "isinf(st) ? (st < 0.0 ? -0.0 : 0.0) : st";
                break;
            case 19: s += "  float sa = " + A() + ";\n"; se = "sa == 1.0 ? 1.0 : 1.0 / sa"; break;
            case 20:
                s += "  float sa = " + A() + "; float st = sa == 1.0 ? 1.0 : rsqrt(sa);\n";
                se = "isinf(st) ? (st < 0.0 ? -3.402823466e+38 : 3.402823466e+38) : st";
                break;
            case 21:
                s += "  float sa = " + A() + "; float st = sa == 1.0 ? 1.0 : rsqrt(sa);\n";
                se = "isinf(st) ? (st < 0.0 ? -0.0 : 0.0) : st";
                break;
            case 22: s += "  float sa = " + A() + ";\n"; se = "sa == 1.0 ? 1.0 : rsqrt(sa)"; break;
            case 23:
                s += "  float sa = " + A() + ", sb = " + B() + ";\n";
                sside += "  a0 = int(clamp(floor(sa + 0.5), -256.0, 255.0));\n";
                se = "sa >= sb ? sa : sb";
                break;
            case 24:
                s += "  float sa = " + A() + ", sb = " + B() + ";\n";
                sside += "  a0 = int(clamp(floor(sa), -256.0, 255.0));\n";
                se = "sa >= sb ? sa : sb";
                break;
            case 25: se = A() + " - " + B(); break;
            case 26: se = A() + " - ps"; break;
            case 27: case 28: case 29: case 30: {
                static const char* ops[] = {"==", "!=", ">", ">="};
                s += "  float sa = " + A() + "; bool sp = sa " + ops[sop - 27] + " 0.0;\n";
                sside += "  p0 = sp;\n";
                se = "sp ? 0.0 : 1.0";
                break;
            }
            case 31:
                s += "  float sa = " + A() + "; bool sp = sa == 1.0;\n";
                sside += "  p0 = sp;\n";
                se = "sp ? 0.0 : (sa == 0.0 ? 1.0 : sa)";
                break;
            case 32:
                s += "  float sa = " + A() + "; bool sp = sa - 1.0 <= 0.0;\n";
                sside += "  p0 = sp;\n";
                se = "sp ? 0.0 : sa - 1.0";
                break;
            case 33:
                sside += "  p0 = false;\n";
                se = "3.402823466e+38";
                break;
            case 34:
                s += "  float sa = " + A() + "; bool sp = sa == 0.0;\n";
                sside += "  p0 = sp;\n";
                se = "sp ? 0.0 : sa";
                break;
            case 35: case 36: case 37: case 38: case 39: {
                static const char* ops[] = {"== 0.0", "> 0.0", ">= 0.0", "!= 0.0", "== 1.0"};
                s += "  bool sk = " + A() + " " + ops[sop - 35] + ";\n";
                if (stage_ == Stage::Pixel) sside += "  if (sk) discard;\n";
                se = "sk ? 1.0 : 0.0";
                break;
            }
            case 40: se = "sqrt(" + A() + ")"; break;
            case 42: case 43: case 44: case 45: case 46: case 47: {
                // constant (src3 register, W swizzle) op temp register (index from instruction bits, X swizzle)
                const uint32_t src3_swz = w[1] & 0xFF;
                const uint32_t treg = (sop & 1) | (((w[2] >> 29) & 1) << 1) | (src3_swz & 0x3C);
                const bool neg = (w[1] >> 24) & 1;
                const bool absc = (w[0] >> 7) & 1;
                const uint32_t creg = w[2] & 0xFF;
                std::string cv = const_ref(w, 3, creg) + "." + kComp[((src3_swz >> 6) + 3) & 3];
                std::string tv = fmt("r[%u].", treg) + kComp[(src3_swz + 0) & 3];
                if (absc) cv = "abs(" + cv + ")", tv = "abs(" + tv + ")";
                if (neg) cv = "(-" + cv + ")", tv = "(-" + tv + ")";
                const char* op = sop <= 43 ? nullptr : sop <= 45 ? "+" : "-";
                se = op ? (cv + " " + op + " " + tv) : ("xe_m(" + cv + ", " + tv + ")");
                break;
            }
            case 48: se = "sin(" + A() + ")"; break;
            case 49: se = "cos(" + A() + ")"; break;
            case 50: se = "ps"; retain = true; break;
            default: se = "0.0"; break;
        }
        s += "  float sr = " + se + ";\n";
        if (sclamp) s += "  sr = saturate(sr);\n";
        // side effects after all reads
        s += vside + sside;
        if (!retain) s += "  ps = sr;\n";

        // writes
        if (exp) {
            std::string target;
            const uint32_t reg = vdst;
            if (stage_ == Stage::Vertex) {
                if (reg < 16) target = fmt("xe_oint[%u]", reg);
                else if (reg == 62) target = "xe_opos";
                else if (reg == 63) target = "xe_opts";
            } else {
                if (reg < 4) {
                    target = fmt("xe_ocol[%u]", reg);
                    out_.color_exports |= 1u << reg;
                } else if (reg == 61) {
                    target = "xe_odepth";
                    out_.writes_depth = true;
                }
            }
            if (!target.empty()) {
                const bool scalar_target = target == "xe_odepth";
                for (int j = 0; j < 4; j++) {
                    const bool vm = (vmask >> j) & 1, sm = (smask >> j) & 1;
                    std::string val;
                    if (vm && sm) val = "1.0";
                    else if (vm) val = fmt("vr.%c", kComp[j]);
                    else if (sm) val = "sr";
                    else if (sdst_rel) val = "0.0";
                    else continue;
                    if (scalar_target) {
                        if (j == 0) s += "  " + target + " = " + val + ";\n";
                    } else {
                        s += fmt("  %s.%c = %s;\n", target.c_str(), kComp[j], val.c_str());
                    }
                }
            }
        } else {
            if (vmask) {
                std::string m;
                for (int j = 0; j < 4; j++)
                    if (vmask & (1u << j)) m += kComp[j];
                s += "  " + temp(vdst, vdst_rel) + "." + m + " = vr." + m + ";\n";
                if (vdst == 0 || vdst_rel) r0_dirty_ = true;
            }
            if (smask) {
                std::string m;
                for (int j = 0; j < 4; j++)
                    if (smask & (1u << j)) m += kComp[j];
                s += "  " + temp(sdst, sdst_rel) + "." + m + " = sr.";
                if (sdst == 0 || sdst_rel) r0_dirty_ = true;
                for (size_t j = 0; j < m.size(); j++) s += 'x';
                s += ";\n";
            }
        }
        if (pred) s += "  }\n";
        s += "  }\n";
    }

    // ---- fetch ----
    static VfetchFormat vformat(uint32_t f) {
        switch (f) {
            case 6: case 7: case 16: case 17: return {1, f == 6 || f == 7 ? 4u : 3u};
            case 25: return {1, 2};
            case 26: return {2, 4};
            case 31: return {1, 2};
            case 32: return {2, 4};
            case 33: return {1, 1};
            case 34: return {2, 2};
            case 35: return {4, 4};
            case 36: return {1, 1};
            case 37: return {2, 2};
            case 38: return {4, 4};
            case 57: return {3, 3};
            default: return {1, 1};
        }
    }

    void emit_fetch(const uint32_t* w, std::string& s) {
        const uint32_t op = w[0] & 0x1F;
        const uint32_t src = (w[0] >> 5) & 0x3F;
        const bool src_rel = (w[0] >> 11) & 1;
        const uint32_t dst = (w[0] >> 12) & 0x3F;
        const bool dst_rel = (w[0] >> 18) & 1;
        const uint32_t dst_swz = w[1] & 0xFFF;
        const bool pred = (w[1] >> 31) & 1;
        const bool pred_cond = (w[2] >> 31) & 1;
        s += "  {\n";
        if (pred) s += pred_cond ? "  if (p0) {\n" : "  if (!p0) {\n";
        bool write = true;
        if (op == 0) {
            if (stage_ != Stage::Vertex) {
                write = false;
            } else {
                emit_vfetch(w, src, src_rel, s);
            }
        } else if (op == 1) {
            emit_tfetch(w, src, src_rel, s);
        } else if (op == 24) {  // setTexLOD
            const uint32_t sw = (w[0] >> 26) & 0x3F;
            s += fmt("  xe_lod = %s.%c;\n", temp(src, src_rel).c_str(), kComp[sw & 3]);
            write = false;
        } else if (op == 25 || op == 26) {
            write = false;
        } else {
            s += "  float4 f = 0.0;\n";
        }
        if (write) {
            for (int j = 0; j < 4; j++) {
                const uint32_t sel = (dst_swz >> (3 * j)) & 7;
                if (sel == 7 || sel == 6) continue;
                std::string v = sel < 4 ? fmt("f.%c", kComp[sel]) : sel == 4 ? "0.0" : "1.0";
                s += fmt("  %s.%c = %s;\n", temp(dst, dst_rel).c_str(), kComp[j], v.c_str());
            }
            if (dst == 0 || dst_rel) r0_dirty_ = true;
        }
        if (pred) s += "  }\n";
        s += "  }\n";
    }

    void emit_vfetch(const uint32_t* w, uint32_t src, bool src_rel, std::string& s) {
        const uint32_t slot = ((w[0] >> 20) & 0x1F) * 3 + ((w[0] >> 25) & 3);
        const uint32_t src_swz = (w[0] >> 30) & 3;
        const bool is_signed = (w[1] >> 12) & 1;
        const bool normalized = !((w[1] >> 13) & 1);
        const bool rounded = (w[1] >> 15) & 1;
        const uint32_t format = (w[1] >> 16) & 0x3F;
        const int32_t exp_adjust = int32_t(w[1] << 2) >> 26;
        const bool mini = (w[1] >> 30) & 1;
        const uint32_t stride = w[2] & 0xFF;
        const int32_t offset = int32_t(w[2] << 1) >> 9;
        uint32_t use_slot = slot;
        if (!mini) {
            last_vfetch_slot_ = slot;
            cur_vfetch_vid_ = src == 0 && !src_rel && src_swz == 0 && !r0_dirty_;
            s += fmt("  float vidx = floor(%s.%c%s);\n", temp(src, src_rel).c_str(), kComp[src_swz], rounded ? " + 0.5" : "");
            s += fmt("  xe_vfa = int(vidx) * %u;\n", stride * 4);
        } else {
            use_slot = last_vfetch_slot_;
        }
        out_.vfetch_used[use_slot >> 5] |= 1u << (use_slot & 31);
        const VfetchFormat vf = vformat(format);
        {
            uint16_t& st = out_.vfetch_stride[use_slot];
            const int32_t end = offset * 4 + int32_t(vf.words * 4);
            if (!cur_vfetch_vid_ || offset < 0 || !stride || (st && st != stride * 4))
                out_.vfetch_any[use_slot >> 5] |= 1u << (use_slot & 31);
            st = uint16_t(stride * 4);
            out_.vfetch_end[use_slot] = uint16_t(std::max<int32_t>(out_.vfetch_end[use_slot], end));
        }
        s += fmt("  uint4 vfc = xe_vfetch[%u];\n", use_slot);
        s += fmt("  int vrel = xe_vfa + %d;\n", offset * 4);
        s += "  uint4 vw = 0;\n";
        s += fmt("  if (vrel >= 0 && uint(vrel) + %u <= vfc.z) {\n", vf.words * 4);
        static const char* loads[] = {"", "uint4(xe_vmem.Load(a), 0, 0, 0)", "uint4(xe_vmem.Load2(a), 0, 0)",
                                      "uint4(xe_vmem.Load3(a), 0)", "xe_vmem.Load4(a)"};
        s += fmt("    uint a = vfc.x + uint(vrel); vw = %s;\n", loads[vf.words]);
        s += "    vw = uint4(xe_swap(vw.x, vfc.y), xe_swap(vw.y, vfc.y), xe_swap(vw.z, vfc.y), xe_swap(vw.w, vfc.y));\n  }\n";
        // unpack
        uint32_t widths[4] = {}, offs[4] = {}, wsel[4] = {};
        bool packed = true;
        switch (format) {
            case 6: widths[0] = widths[1] = widths[2] = widths[3] = 8; offs[1] = 8; offs[2] = 16; offs[3] = 24; break;
            case 7: widths[0] = widths[1] = widths[2] = 10; widths[3] = 2; offs[1] = 10; offs[2] = 20; offs[3] = 30; break;
            case 16: widths[0] = widths[1] = 11; widths[2] = 10; offs[1] = 11; offs[2] = 22; break;
            case 17: widths[0] = 10; widths[1] = widths[2] = 11; offs[1] = 10; offs[2] = 21; break;
            case 25: widths[0] = widths[1] = 16; offs[1] = 16; break;
            case 26: widths[0] = widths[1] = widths[2] = widths[3] = 16; offs[1] = offs[3] = 16; wsel[2] = wsel[3] = 1; break;
            default: packed = false; break;
        }
        s += "  float4 f = float4(0.0, 0.0, 0.0, 1.0);\n";
        if (packed) {
            for (uint32_t j = 0; j < vf.comps; j++) {
                const std::string word = fmt("vw.%c", kComp[wsel[j]]);
                if (is_signed) {
                    s += fmt("  f.%c = float(xe_ibf(%s, %u, %u));\n", kComp[j], word.c_str(), offs[j], widths[j]);
                    if (normalized && widths[j] > 2)
                        s += fmt("  f.%c = max(f.%c * %s, -1.0);\n", kComp[j], kComp[j],
                                 flt(1.0f / float((1u << (widths[j] - 1)) - 1)).c_str());
                    else if (normalized)
                        s += fmt("  f.%c = max(f.%c, -1.0);\n", kComp[j], kComp[j]);
                } else {
                    s += fmt("  f.%c = float(xe_ubf(%s, %u, %u));\n", kComp[j], word.c_str(), offs[j], widths[j]);
                    if (normalized)
                        s += fmt("  f.%c *= %s;\n", kComp[j], flt(1.0f / float((1ull << widths[j]) - 1)).c_str());
                }
            }
        } else {
            switch (format) {
                case 31:
                    s += "  f.xy = f16tof32(uint2(vw.x & 0xFFFF, vw.x >> 16));\n";
                    break;
                case 32:
                    s += "  f = f16tof32(uint4(vw.x & 0xFFFF, vw.x >> 16, vw.y & 0xFFFF, vw.y >> 16));\n";
                    break;
                case 33: case 34: case 35: {
                    for (uint32_t j = 0; j < vf.comps; j++) {
                        if (is_signed) s += fmt("  f.%c = float(int(vw.%c));\n", kComp[j], kComp[j]);
                        else s += fmt("  f.%c = float(vw.%c);\n", kComp[j], kComp[j]);
                        if (normalized)
                            s += fmt("  f.%c *= %s;\n", kComp[j], is_signed ? "4.656612875e-10" : "2.328306437e-10");
                    }
                    break;
                }
                case 36: case 37: case 38: case 57:
                    for (uint32_t j = 0; j < vf.comps; j++) s += fmt("  f.%c = asfloat(vw.%c);\n", kComp[j], kComp[j]);
                    break;
                default:
                    break;
            }
        }
        if (exp_adjust) s += fmt("  f.xyz *= %s; f.w *= %s;\n", flt(ldexpf(1.0f, exp_adjust)).c_str(),
                                 vf.comps == 4 ? flt(ldexpf(1.0f, exp_adjust)).c_str() : "1.0");
    }

    void emit_tfetch(const uint32_t* w, uint32_t src, bool src_rel, std::string& s) {
        const uint32_t slot = (w[0] >> 20) & 0x1F;
        const bool denorm = (w[0] >> 25) & 1;
        const uint32_t src_swz = (w[0] >> 26) & 0x3F;
        const bool use_reg_lod = (w[1] >> 29) & 1;
        const bool use_comp_lod = (w[1] >> 28) & 1;
        const int32_t lod_bias = int32_t(w[2] << 23) >> 25;  // bits 2..8
        const uint32_t dim = (w[2] >> 14) & 3;
        const int32_t offx = int32_t(w[2] << 11) >> 27, offy = int32_t(w[2] << 6) >> 27;
        (void)offx;
        (void)offy;
        if (!(out_.tex_used & (1u << slot))) {
            out_.tex_used |= 1u << slot;
            out_.tex_dim[slot] = uint8_t(dim);
            out_.tex_sampler[slot] = int8_t(out_.sampler_count++);
        }
        // a slot sampled with different dimensions in one shader keeps the first declaration
        const uint32_t decl_dim = out_.tex_dim[slot];
        std::string coord = temp(src, src_rel) + ".";
        for (int j = 0; j < 3; j++) coord += kComp[(src_swz >> (2 * j)) & 3];
        s += "  float3 tc = " + coord + ";\n";
        if (denorm && decl_dim != 3) s += fmt("  tc /= max(xe_tex_size[%u].xyz, 1.0);\n", slot);
        std::string uv;
        switch (decl_dim) {
            case 0: uv = "float2(tc.x, 0.5)"; break;
            case 1: uv = "tc.xy"; break;
            case 2: uv = "tc.xyz"; break;
            default: uv = "xe_cube_dir(tc)"; break;
        }
        const std::string bias = fmt("(asfloat(xe_tex_info[%u].z) + %s)", slot, flt(float(lod_bias) / 16.0f).c_str());
        const bool can_grad = stage_ == Stage::Pixel && !complex_;
        std::string sample;
        const std::string t = fmt("xe_t%u", slot), sm = fmt("xe_s%u", slot);
        if (use_reg_lod || !use_comp_lod || !can_grad)
            sample = t + ".SampleLevel(" + sm + ", " + uv + ", " + (use_reg_lod ? "xe_lod" : "0.0") + " + " + bias + ")";
        else
            sample = t + ".SampleBias(" + sm + ", " + uv + ", " + bias + ")";
        s += "  float4 f = xe_tex_post(" + sample + fmt(", %u);\n", slot);
    }
};

}  // namespace

Translated translate(const uint32_t* dwords, uint32_t count, Stage stage) {
    Translator t(dwords, count, stage);
    return t.run();
}

}  // namespace gpu::shader
