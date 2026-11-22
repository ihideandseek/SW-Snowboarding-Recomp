"""PowerPC -> C++ translation of individual instructions.

Conventions (see runtime/include/ppc/ppc_context.h):
  ctx.r[n].{u64,s64,u32,s32}  GPRs          ctx.f[n].{f64,u64}  FPRs
  ctx.v[n] (PPCVRegister)     VRs, stored with host byte order = reversed guest byte order,
                              so guest word element i lives in host lane 3-i.
  ctx.cr[n].{lt,gt,eq,so}     CR fields      ctx.xer.{so,ov,ca}  ctx.lr ctx.ctr ctx.fpscr
  base                        host pointer to guest address 0
"""


def R(n):
    return "ctx.r[%d]" % n


def F(n):
    return "ctx.f[%d]" % n


def V(n):
    return "ctx.v[%d]" % n


def ra0(n):
    return "0" if n == 0 else "%s.u32" % R(n)


def mask64(mb, me):
    """IBM mask from bit mb to me (64-bit numbering)."""
    x = (0xFFFFFFFFFFFFFFFF >> mb)
    y = (0xFFFFFFFFFFFFFFFF << (63 - me)) & 0xFFFFFFFFFFFFFFFF
    return (x & y) if mb <= me else (x | y)


def cr0(dest_expr):
    return "ctx.cr[0].compare<int32_t>(%s, 0, ctx.xer);" % dest_expr


def cond_expr(bo, bi):
    """C expression for a bc condition (also performs the CTR decrement as a side effect)."""
    parts = []
    pre = []
    if not bo & 0x04:
        pre.append("--ctx.ctr.u64;")
        parts.append("ctx.ctr.u32 %s 0" % ("==" if bo & 0x02 else "!="))
    if not bo & 0x10:
        fld, bit = bi // 4, ("lt", "gt", "eq", "so")[bi % 4]
        parts.append("%sctx.cr[%d].%s" % ("" if bo & 0x08 else "!", fld, bit))
    return pre, (" && ".join(parts) if parts else "true")


CRBITS = ("lt", "gt", "eq", "so")


def crb(n):
    return "ctx.cr[%d].%s" % (n // 4, CRBITS[n % 4])


class Emitter:
    """Emits the body of one function."""

    def __init__(self, img, func, funcs, ref_fn):
        self.img = img
        self.func = func
        self.funcs = funcs
        self.ref = ref_fn  # callback(name) -> registers an external symbol use
        self.out = []
        self.unimpl = {}

    def w(self, s):
        self.out.append("\t" + s)

    def call(self, target, next_addr):
        name = self.img.thunks.get(target)
        if name:
            sym = "__imp__" + name
        elif target in self.funcs:
            sym = self.funcs[target].name
        else:
            sym = None
        if sym:
            self.ref(sym)
            return "ctx.lr = 0x%X; %s(ctx, base);" % (next_addr, sym)
        return "ctx.lr = 0x%X; PPC_CALL_INDIRECT_FUNC(0x%X);" % (next_addr, target)

    def tail(self, target):
        name = self.img.thunks.get(target)
        if name:
            self.ref("__imp__" + name)
            return "__imp__%s(ctx, base); return;" % name
        if target in self.funcs:
            sym = self.funcs[target].name
            self.ref(sym)
            return "%s(ctx, base); return;" % sym
        return "PPC_CALL_INDIRECT_FUNC(0x%X); return;" % target

    # ------------------------------------------------------------------------------------------
    def emit(self, a, d):
        n = d.name
        h = getattr(self, "i_" + n.replace(".", "_dot"), None)
        if h is not None:
            return h(a, d)
        g = GENERIC.get(n)
        if g is not None:
            return g(self, a, d)
        self.unimpl[n] = self.unimpl.get(n, 0) + 1
        self.w("PPC_UNIMPLEMENTED(0x%X, \"%s\");" % (a, n))

    # --- branches -----------------------------------------------------------------------------
    def i_b(self, a, d):
        t = d.LI if d.AA else (a + d.LI) & 0xFFFFFFFF
        if d.LK:
            self.w(self.call(t, a + 4))
        elif self.func.start <= t < self.func.end and t in self.func.labels:
            self.w("goto loc_%X;" % t)
        else:
            self.w(self.tail(t))

    def i_bc(self, a, d):
        t = d.BD if d.AA else (a + d.BD) & 0xFFFFFFFF
        pre, c = cond_expr(d.BO, d.BI)
        for p in pre:
            self.w(p)
        if d.LK:
            self.w("if (%s) { %s }" % (c, self.call(t, a + 4)))
        elif self.func.start <= t < self.func.end and t in self.func.labels:
            self.w("if (%s) goto loc_%X;" % (c, t))
        else:
            self.w("if (%s) { %s }" % (c, self.tail(t)))

    def i_bclr(self, a, d):
        pre, c = cond_expr(d.BO, d.BI)
        for p in pre:
            self.w(p)
        if d.LK:
            self.w("if (%s) { uint32_t t = ctx.lr; ctx.lr = 0x%X; PPC_CALL_INDIRECT_FUNC(t); }" % (c, a + 4))
        elif c == "true":
            self.w("return;")
        else:
            self.w("if (%s) return;" % c)

    def i_bcctr(self, a, d):
        pre, c = cond_expr(d.BO | 0x04, d.BI)  # bcctr never decrements CTR
        guard = "" if c == "true" else "if (%s) " % c
        if d.LK:
            self.w("%s{ ctx.lr = 0x%X; PPC_CALL_INDIRECT_FUNC(ctx.ctr.u32); }" % (guard, a + 4))
            return
        targets = self.func.switches.get(a)
        if targets:
            self.w("switch (ctx.ctr.u32) {")
            for t in sorted(set(targets)):
                if t in self.func.labels:
                    self.w("case 0x%X: goto loc_%X;" % (t, t))
                else:
                    self.w("case 0x%X: %s" % (t, self.tail(t)))
            self.w("default: PPC_CALL_INDIRECT_FUNC(ctx.ctr.u32); return;")
            self.w("}")
        else:
            self.w("%s{ PPC_CALL_INDIRECT_FUNC(ctx.ctr.u32); return; }" % guard)

    # --- system -------------------------------------------------------------------------------
    def i_sc(self, a, d):
        self.w("PPC_SYSCALL(0x%X);" % a)

    def _trap(self, a, d, wide, imm):
        to = d.TO
        if to == 31:
            self.w("PPC_TRAP(0x%X);" % a)
            return
        t = "int64_t" if wide else "int32_t"
        ut = "uint64_t" if wide else "uint32_t"
        lhs = "%s.s64" % R(d.rA) if wide else "%s.s32" % R(d.rA)
        rhs = str(d.SIMM) if imm else ("%s.s64" % R(d.rB) if wide else "%s.s32" % R(d.rB))
        conds = []
        if to & 16:
            conds.append("(%s)%s < (%s)%s" % (t, lhs, t, rhs))
        if to & 8:
            conds.append("(%s)%s > (%s)%s" % (t, lhs, t, rhs))
        if to & 4:
            conds.append("%s == %s" % (lhs, rhs))
        if to & 2:
            conds.append("(%s)%s < (%s)%s" % (ut, lhs, ut, rhs))
        if to & 1:
            conds.append("(%s)%s > (%s)%s" % (ut, lhs, ut, rhs))
        if conds:
            self.w("if (%s) PPC_TRAP(0x%X);" % (" || ".join(conds), a))

    def i_twi(self, a, d):
        self._trap(a, d, False, True)

    def i_tdi(self, a, d):
        self._trap(a, d, True, True)

    def i_tw(self, a, d):
        self._trap(a, d, False, False)

    def i_td(self, a, d):
        self._trap(a, d, True, False)

    def i_mfspr(self, a, d):
        spr = d.SPR
        if spr == 8:
            self.w("%s.u64 = ctx.lr;" % R(d.rD))
        elif spr == 9:
            self.w("%s.u64 = ctx.ctr.u64;" % R(d.rD))
        elif spr == 1:
            self.w("%s.u64 = ctx.xer.get();" % R(d.rD))
        elif spr in (268, 269):
            self.w("%s.u64 = PPC_MFTB(%d);" % (R(d.rD), spr))
        elif spr == 256:
            self.w("%s.u64 = ctx.vrsave;" % R(d.rD))
        else:
            self.w("%s.u64 = PPC_MFSPR(%d);" % (R(d.rD), spr))

    def i_mftb(self, a, d):
        self.w("%s.u64 = PPC_MFTB(%d);" % (R(d.rD), d.SPR))

    def i_mtspr(self, a, d):
        spr = d.SPR
        if spr == 8:
            self.w("ctx.lr = %s.u32;" % R(d.rD))
        elif spr == 9:
            self.w("ctx.ctr.u64 = %s.u64;" % R(d.rD))
        elif spr == 1:
            self.w("ctx.xer.set(%s.u32);" % R(d.rD))
        elif spr == 256:
            self.w("ctx.vrsave = %s.u32;" % R(d.rD))
        else:
            self.w("PPC_MTSPR(%d, %s.u64);" % (spr, R(d.rD)))

    def i_mfmsr(self, a, d):
        self.w("%s.u64 = ctx.msr;" % R(d.rD))

    def i_mtmsrd(self, a, d):
        self.w("ctx.msr = (ctx.msr & ~0x8000ull) | (%s.u64 & 0x8000ull);" % R(d.rS))

    i_mtmsr = i_mtmsrd

    def i_mfcr(self, a, d):
        self.w("%s.u64 = ctx.getcr();" % R(d.rD))

    def i_mtcrf(self, a, d):
        self.w("ctx.setcr(%s.u32, 0x%X);" % (R(d.rS), d.CRM))

    def i_mcrf(self, a, d):
        self.w("ctx.cr[%d] = ctx.cr[%d];" % (d.crfD, d.crfS))

    def _crop(self, d, expr):
        self.w("%s = %s;" % (crb(d.crbD), expr.format(a=crb(d.crbA), b=crb(d.crbB))))

    def i_crand(self, a, d):
        self._crop(d, "{a} & {b}")

    def i_cror(self, a, d):
        self._crop(d, "{a} | {b}")

    def i_crxor(self, a, d):
        self._crop(d, "{a} ^ {b}")

    def i_crnand(self, a, d):
        self._crop(d, "!({a} & {b})")

    def i_crnor(self, a, d):
        self._crop(d, "!({a} | {b})")

    def i_creqv(self, a, d):
        self._crop(d, "!({a} ^ {b})")

    def i_crandc(self, a, d):
        self._crop(d, "{a} & !{b}")

    def i_crorc(self, a, d):
        self._crop(d, "{a} | !{b}")

    def _nop(self, a, d):
        pass

    i_isync = i_eieio = i_dcbt = i_dcbtst = i_dcbf = i_dcbst = i_icbi = i_dcbi = _nop

    def i_sync(self, a, d):
        self.w("PPC_MEMORY_BARRIER();")

    def i_dcbz(self, a, d):
        size = 128 if (d.word >> 21) & 1 else 32
        self.w("ea = (%s + %s.u32) & ~%du; memset(base + ea, 0, %d);" % (ra0(d.rA), R(d.rB), size - 1, size))

    # --- integer arithmetic -------------------------------------------------------------------
    def i_addi(self, a, d):
        if d.rA == 0:
            self.w("%s.s64 = %d;" % (R(d.rD), d.SIMM))
        else:
            self.w("%s.s64 = %s.s64 + %d;" % (R(d.rD), R(d.rA), d.SIMM))

    def i_addis(self, a, d):
        v = d.SIMM << 16
        if d.rA == 0:
            self.w("%s.s64 = %d;" % (R(d.rD), v))
        else:
            self.w("%s.s64 = %s.s64 + %d;" % (R(d.rD), R(d.rA), v))

    def i_addic(self, a, d, rc=False):
        self.w("ctx.xer.ca = %s.u32 > %du;" % (R(d.rA), (~d.SIMM) & 0xFFFFFFFF))
        self.w("%s.s64 = %s.s64 + %d;" % (R(d.rD), R(d.rA), d.SIMM))
        if rc:
            self.w(cr0("%s.s32" % R(d.rD)))

    def i_addic_dot(self, a, d):
        self.i_addic(a, d, True)

    def i_subfic(self, a, d):
        self.w("ctx.xer.ca = %s.u32 <= %du;" % (R(d.rA), d.SIMM & 0xFFFFFFFF))
        self.w("%s.s64 = %d - %s.s64;" % (R(d.rD), d.SIMM, R(d.rA)))

    def i_mulli(self, a, d):
        self.w("%s.s64 = %s.s64 * %d;" % (R(d.rD), R(d.rA), d.SIMM))

    def _rc(self, d, reg_field="rD"):
        if d.f.get("Rc"):
            self.w(cr0("%s.s32" % R(d.f[reg_field])))

    def _xo(self, a, d, expr, pre=None):
        if pre:
            self.w(pre)
        self.w("%s = %s;" % (expr[0].format(D=R(d.rD)), expr[1].format(A=R(d.rA), B=R(d.rB))))
        self._rc(d)

    def i_add(self, a, d):
        self._xo(a, d, ("{D}.u64", "{A}.u64 + {B}.u64"))

    def i_subf(self, a, d):
        self._xo(a, d, ("{D}.s64", "{B}.s64 - {A}.s64"))

    def i_neg(self, a, d):
        self.w("%s.s64 = -%s.s64;" % (R(d.rD), R(d.rA)))
        self._rc(d)

    def i_addc(self, a, d):
        self.w("ctx.xer.ca = %s.u32 > ~%s.u32;" % (R(d.rB), R(d.rA)))
        self._xo(a, d, ("{D}.u64", "{A}.u64 + {B}.u64"))

    def i_subfc(self, a, d):
        self.w("ctx.xer.ca = %s.u32 >= %s.u32;" % (R(d.rB), R(d.rA)))
        self._xo(a, d, ("{D}.s64", "{B}.s64 - {A}.s64"))

    def i_adde(self, a, d):
        self.w("temp.u8 = (%s.u32 + %s.u32 < %s.u32) | (%s.u32 + %s.u32 + ctx.xer.ca < ctx.xer.ca);" %
               (R(d.rA), R(d.rB), R(d.rA), R(d.rA), R(d.rB)))
        self.w("%s.u64 = %s.u64 + %s.u64 + ctx.xer.ca;" % (R(d.rD), R(d.rA), R(d.rB)))
        self.w("ctx.xer.ca = temp.u8;")
        self._rc(d)

    def i_subfe(self, a, d):
        self.w("temp.u8 = (~%s.u32 + %s.u32 < ~%s.u32) | (~%s.u32 + %s.u32 + ctx.xer.ca < ctx.xer.ca);" %
               (R(d.rA), R(d.rB), R(d.rA), R(d.rA), R(d.rB)))
        self.w("%s.u64 = ~%s.u64 + %s.u64 + ctx.xer.ca;" % (R(d.rD), R(d.rA), R(d.rB)))
        self.w("ctx.xer.ca = temp.u8;")
        self._rc(d)

    def i_addze(self, a, d):
        self.w("temp.s64 = %s.s64 + ctx.xer.ca;" % R(d.rA))
        self.w("ctx.xer.ca = temp.u32 < %s.u32;" % R(d.rA))
        self.w("%s.s64 = temp.s64;" % R(d.rD))
        self._rc(d)

    def i_subfze(self, a, d):
        self.w("temp.s64 = ~%s.s64 + ctx.xer.ca;" % R(d.rA))
        self.w("ctx.xer.ca = temp.u32 < ~%s.u32;" % R(d.rA))
        self.w("%s.s64 = temp.s64;" % R(d.rD))
        self._rc(d)

    def i_addme(self, a, d):
        self.w("temp.s64 = %s.s64 + ctx.xer.ca - 1;" % R(d.rA))
        self.w("ctx.xer.ca = (%s.u32 != 0) || ctx.xer.ca;" % R(d.rA))
        self.w("%s.s64 = temp.s64;" % R(d.rD))
        self._rc(d)

    def i_subfme(self, a, d):
        self.w("temp.s64 = ~%s.s64 + ctx.xer.ca - 1;" % R(d.rA))
        self.w("ctx.xer.ca = (~%s.u32 != 0) || ctx.xer.ca;" % R(d.rA))
        self.w("%s.s64 = temp.s64;" % R(d.rD))
        self._rc(d)

    def i_mullw(self, a, d):
        self._xo(a, d, ("{D}.s64", "int64_t({A}.s32) * int64_t({B}.s32)"))

    def i_mulld(self, a, d):
        self._xo(a, d, ("{D}.s64", "{A}.s64 * {B}.s64"))

    def i_mulhw(self, a, d):
        self._xo(a, d, ("{D}.s64", "(int64_t({A}.s32) * int64_t({B}.s32)) >> 32"))

    def i_mulhwu(self, a, d):
        self._xo(a, d, ("{D}.u64", "(uint64_t({A}.u32) * uint64_t({B}.u32)) >> 32"))

    def i_mulhd(self, a, d):
        self._xo(a, d, ("{D}.s64", "__mulh({A}.s64, {B}.s64)"))

    def i_mulhdu(self, a, d):
        self._xo(a, d, ("{D}.u64", "__umulh({A}.u64, {B}.u64)"))

    def i_divw(self, a, d):
        self._xo(a, d, ("{D}.s32", "ppc_divw({A}.s32, {B}.s32)"))
        self.w("%s.u64 = %s.u32;" % (R(d.rD), R(d.rD)))

    def i_divwu(self, a, d):
        self._xo(a, d, ("{D}.u64", "{B}.u32 ? {A}.u32 / {B}.u32 : 0u"))

    def i_divd(self, a, d):
        self._xo(a, d, ("{D}.s64", "ppc_divd({A}.s64, {B}.s64)"))

    def i_divdu(self, a, d):
        self._xo(a, d, ("{D}.u64", "{B}.u64 ? {A}.u64 / {B}.u64 : 0ull"))

    # --- logical ------------------------------------------------------------------------------
    def _log(self, d, expr):
        self.w("%s.u64 = %s;" % (R(d.rA), expr.format(S=R(d.rS), B=R(d.rB))))
        if d.f.get("Rc"):
            self.w(cr0("%s.s32" % R(d.rA)))

    def i_and(self, a, d):
        self._log(d, "{S}.u64 & {B}.u64")

    def i_andc(self, a, d):
        self._log(d, "{S}.u64 & ~{B}.u64")

    def i_or(self, a, d):
        if d.rS == d.rB:
            self._log(d, "{S}.u64")
        else:
            self._log(d, "{S}.u64 | {B}.u64")

    def i_orc(self, a, d):
        self._log(d, "{S}.u64 | ~{B}.u64")

    def i_xor(self, a, d):
        self._log(d, "{S}.u64 ^ {B}.u64")

    def i_nor(self, a, d):
        self._log(d, "~({S}.u64 | {B}.u64)")

    def i_nand(self, a, d):
        self._log(d, "~({S}.u64 & {B}.u64)")

    def i_eqv(self, a, d):
        self._log(d, "~({S}.u64 ^ {B}.u64)")

    def i_ori(self, a, d):
        if d.UIMM == 0 and d.rS == d.rA:
            return  # nop
        self.w("%s.u64 = %s.u64 | %du;" % (R(d.rA), R(d.rS), d.UIMM))

    def i_oris(self, a, d):
        self.w("%s.u64 = %s.u64 | %du;" % (R(d.rA), R(d.rS), d.UIMM << 16))

    def i_xori(self, a, d):
        self.w("%s.u64 = %s.u64 ^ %du;" % (R(d.rA), R(d.rS), d.UIMM))

    def i_xoris(self, a, d):
        self.w("%s.u64 = %s.u64 ^ %du;" % (R(d.rA), R(d.rS), d.UIMM << 16))

    def i_andi_dot(self, a, d):
        self.w("%s.u64 = %s.u64 & %du;" % (R(d.rA), R(d.rS), d.UIMM))
        self.w(cr0("%s.s32" % R(d.rA)))

    def i_andis_dot(self, a, d):
        self.w("%s.u64 = %s.u64 & %du;" % (R(d.rA), R(d.rS), d.UIMM << 16))
        self.w(cr0("%s.s32" % R(d.rA)))

    def i_extsb(self, a, d):
        self._log(d, "(uint64_t)(int64_t){S}.s8")

    def i_extsh(self, a, d):
        self._log(d, "(uint64_t)(int64_t){S}.s16")

    def i_extsw(self, a, d):
        self._log(d, "(uint64_t)(int64_t){S}.s32")

    def i_cntlzw(self, a, d):
        self._log(d, "ppc_cntlzw({S}.u32)")

    def i_cntlzd(self, a, d):
        self._log(d, "ppc_cntlzd({S}.u64)")

    # --- shifts / rotates ---------------------------------------------------------------------
    def i_slw(self, a, d):
        self._log(d, "{B}.u8 & 0x20 ? 0 : (uint64_t)({S}.u32 << ({B}.u8 & 0x1F))")

    def i_srw(self, a, d):
        self._log(d, "{B}.u8 & 0x20 ? 0 : (uint64_t)({S}.u32 >> ({B}.u8 & 0x1F))")

    def i_sld(self, a, d):
        self._log(d, "{B}.u8 & 0x40 ? 0 : ({S}.u64 << ({B}.u8 & 0x3F))")

    def i_srd(self, a, d):
        self._log(d, "{B}.u8 & 0x40 ? 0 : ({S}.u64 >> ({B}.u8 & 0x3F))")

    def i_sraw(self, a, d):
        self.w("temp.u32 = %s.u32 & 0x3F;" % R(d.rB))
        self.w("if (temp.u32 > 0x1F) temp.u32 = 0x1F;")
        self.w("ctx.xer.ca = (%s.s32 < 0) & (((%s.s32 >> temp.u32) << temp.u32) != %s.s32);" %
               (R(d.rS), R(d.rS), R(d.rS)))
        self.w("%s.s64 = %s.s32 >> temp.u32;" % (R(d.rA), R(d.rS)))
        self._rc(d, "rA")

    def i_srawi(self, a, d):
        sh = d.SH
        if sh == 0:
            self.w("ctx.xer.ca = 0;")
            self.w("%s.s64 = %s.s32;" % (R(d.rA), R(d.rS)))
        else:
            self.w("ctx.xer.ca = (%s.s32 < 0) & ((%s.u32 & 0x%X) != 0);" % (R(d.rS), R(d.rS), (1 << sh) - 1))
            self.w("%s.s64 = %s.s32 >> %d;" % (R(d.rA), R(d.rS), sh))
        self._rc(d, "rA")

    def i_srad(self, a, d):
        self.w("temp.u64 = %s.u64 & 0x7F;" % R(d.rB))
        self.w("if (temp.u64 > 0x3F) temp.u64 = 0x3F;")
        self.w("ctx.xer.ca = (%s.s64 < 0) & (((%s.s64 >> temp.u64) << temp.u64) != %s.s64);" %
               (R(d.rS), R(d.rS), R(d.rS)))
        self.w("%s.s64 = %s.s64 >> temp.u64;" % (R(d.rA), R(d.rS)))
        self._rc(d, "rA")

    def i_sradi(self, a, d):
        sh = d.SH
        if sh == 0:
            self.w("ctx.xer.ca = 0;")
            self.w("%s.s64 = %s.s64;" % (R(d.rA), R(d.rS)))
        else:
            self.w("ctx.xer.ca = (%s.s64 < 0) & ((%s.u64 & 0x%Xull) != 0);" % (R(d.rS), R(d.rS), (1 << sh) - 1))
            self.w("%s.s64 = %s.s64 >> %d;" % (R(d.rA), R(d.rS), sh))
        self._rc(d, "rA")

    def i_rlwinm(self, a, d):
        m = mask64(d.MB + 32, d.ME + 32)
        sh = d.SH
        if m >> 32 == 0:
            src = "%s.u32" % R(d.rS)
            rot = src if sh == 0 else "_rotl(%s, %d)" % (src, sh)
            self.w("%s.u64 = %s & 0x%Xu;" % (R(d.rA), rot, m))
        else:
            self.w("%s.u64 = _rotl64(%s.u32 | (%s.u64 << 32), %d) & 0x%Xull;" % (R(d.rA), R(d.rS), R(d.rS), sh, m))
        self._rc(d, "rA")

    def i_rlwnm(self, a, d):
        m = mask64(d.MB + 32, d.ME + 32)
        self.w("%s.u64 = _rotl64(%s.u32 | (%s.u64 << 32), %s.u8 & 0x1F) & 0x%Xull;" %
               (R(d.rA), R(d.rS), R(d.rS), R(d.rB), m))
        self._rc(d, "rA")

    def i_rlwimi(self, a, d):
        m = mask64(d.MB + 32, d.ME + 32)
        self.w("%s.u64 = (_rotl64(%s.u32 | (%s.u64 << 32), %d) & 0x%Xull) | (%s.u64 & 0x%Xull);" %
               (R(d.rA), R(d.rS), R(d.rS), d.SH, m, R(d.rA), (~m) & 0xFFFFFFFFFFFFFFFF))
        self._rc(d, "rA")

    def i_rldicl(self, a, d):
        m = mask64(d.MB, 63)
        self.w("%s.u64 = _rotl64(%s.u64, %d) & 0x%Xull;" % (R(d.rA), R(d.rS), d.SH, m))
        self._rc(d, "rA")

    def i_rldicr(self, a, d):
        m = mask64(0, d.MB)  # MB field holds ME for rldicr
        self.w("%s.u64 = _rotl64(%s.u64, %d) & 0x%Xull;" % (R(d.rA), R(d.rS), d.SH, m))
        self._rc(d, "rA")

    def i_rldic(self, a, d):
        m = mask64(d.MB, 63 - d.SH)
        self.w("%s.u64 = _rotl64(%s.u64, %d) & 0x%Xull;" % (R(d.rA), R(d.rS), d.SH, m))
        self._rc(d, "rA")

    def i_rldimi(self, a, d):
        m = mask64(d.MB, 63 - d.SH)
        self.w("%s.u64 = (_rotl64(%s.u64, %d) & 0x%Xull) | (%s.u64 & 0x%Xull);" %
               (R(d.rA), R(d.rS), d.SH, m, R(d.rA), (~m) & 0xFFFFFFFFFFFFFFFF))
        self._rc(d, "rA")

    def i_rldcl(self, a, d):
        m = mask64(d.MB, 63)
        self.w("%s.u64 = _rotl64(%s.u64, %s.u8 & 0x3F) & 0x%Xull;" % (R(d.rA), R(d.rS), R(d.rB), m))
        self._rc(d, "rA")

    def i_rldcr(self, a, d):
        m = mask64(0, d.MB)
        self.w("%s.u64 = _rotl64(%s.u64, %s.u8 & 0x3F) & 0x%Xull;" % (R(d.rA), R(d.rS), R(d.rB), m))
        self._rc(d, "rA")

    # --- compares -----------------------------------------------------------------------------
    def i_cmpi(self, a, d):
        t, fld = ("int64_t", "s64") if d.L else ("int32_t", "s32")
        self.w("ctx.cr[%d].compare<%s>(%s.%s, %d, ctx.xer);" % (d.crfD, t, R(d.rA), fld, d.SIMM))

    def i_cmpli(self, a, d):
        t, fld = ("uint64_t", "u64") if d.L else ("uint32_t", "u32")
        self.w("ctx.cr[%d].compare<%s>(%s.%s, %du, ctx.xer);" % (d.crfD, t, R(d.rA), fld, d.UIMM))

    def i_cmp(self, a, d):
        t, fld = ("int64_t", "s64") if d.L else ("int32_t", "s32")
        self.w("ctx.cr[%d].compare<%s>(%s.%s, %s.%s, ctx.xer);" % (d.crfD, t, R(d.rA), fld, R(d.rB), fld))

    def i_cmpl(self, a, d):
        t, fld = ("uint64_t", "u64") if d.L else ("uint32_t", "u32")
        self.w("ctx.cr[%d].compare<%s>(%s.%s, %s.%s, ctx.xer);" % (d.crfD, t, R(d.rA), fld, R(d.rB), fld))

    # --- loads / stores -----------------------------------------------------------------------
    def _ea_d(self, d, update):
        if update:
            return "ea = %s.u32 + %d;" % (R(d.rA), d.SIMM)
        return "ea = %s + %d;" % (ra0(d.rA), d.SIMM) if d.rA else "ea = %d;" % (d.SIMM & 0xFFFFFFFF)

    def _ea_x(self, d, update):
        if update:
            return "ea = %s.u32 + %s.u32;" % (R(d.rA), R(d.rB))
        return "ea = %s + %s.u32;" % (ra0(d.rA), R(d.rB))

    def _ld(self, d, form, update, expr, dst):
        self.w(self._ea_d(d, update) if form == "d" else self._ea_x(d, update))
        self.w("%s = %s;" % (dst, expr))
        if update:
            self.w("%s.u32 = ea;" % R(d.rA))

    def _st(self, d, form, update, stmt):
        self.w(self._ea_d(d, update) if form == "d" else self._ea_x(d, update))
        self.w(stmt)
        if update:
            self.w("%s.u32 = ea;" % R(d.rA))

    def i_lmw(self, a, d):
        self.w(self._ea_d(d, False))
        for i, r in enumerate(range(d.rD, 32)):
            self.w("%s.u64 = PPC_LOAD_U32(ea + %d);" % (R(r), i * 4))

    def i_stmw(self, a, d):
        self.w(self._ea_d(d, False))
        for i, r in enumerate(range(d.rD, 32)):
            self.w("PPC_STORE_U32(ea + %d, %s.u32);" % (i * 4, R(r)))

    def i_lwarx(self, a, d):
        self.w(self._ea_x(d, False))
        self.w("ctx.reserved.u32 = *(uint32_t*)(base + ea);")
        self.w("%s.u64 = _byteswap_ulong(ctx.reserved.u32);" % R(d.rD))

    def i_ldarx(self, a, d):
        self.w(self._ea_x(d, False))
        self.w("ctx.reserved.u64 = *(uint64_t*)(base + ea);")
        self.w("%s.u64 = _byteswap_uint64(ctx.reserved.u64);" % R(d.rD))

    def i_stwcx_dot(self, a, d):
        self.w(self._ea_x(d, False))
        self.w("ctx.cr[0].lt = 0; ctx.cr[0].gt = 0; ctx.cr[0].so = ctx.xer.so;")
        self.w("ctx.cr[0].eq = _InterlockedCompareExchange((long volatile*)(base + ea), "
               "(long)_byteswap_ulong(%s.u32), (long)ctx.reserved.s32) == ctx.reserved.s32;" % R(d.rD))

    def i_stdcx_dot(self, a, d):
        self.w(self._ea_x(d, False))
        self.w("ctx.cr[0].lt = 0; ctx.cr[0].gt = 0; ctx.cr[0].so = ctx.xer.so;")
        self.w("ctx.cr[0].eq = _InterlockedCompareExchange64((long long volatile*)(base + ea), "
               "(long long)_byteswap_uint64(%s.u64), (long long)ctx.reserved.s64) == ctx.reserved.s64;" % R(d.rD))

    # --- floating point -----------------------------------------------------------------------
    def i_fcmpu(self, a, d):
        self.w("ctx.cr[%d].compare(%s.f64, %s.f64);" % (d.crfD, F(d.frA), F(d.frB)))

    i_fcmpo = i_fcmpu

    def i_mffs(self, a, d):
        self.w("%s.u64 = ctx.fpscr;" % F(d.frD))

    def i_mtfsf(self, a, d):
        self.w("ctx.set_fpscr(%s.u32, 0x%X);" % (F(d.frB), d.FM))

    def i_mtfsfi(self, a, d):
        self.w("ctx.set_fpscr(0x%Xu << %d, 0x%X);" % (d.IMM, (7 - d.crfD) * 4, 1 << (7 - d.crfD)))

    def i_mtfsb0(self, a, d):
        self.w("ctx.fpscr &= ~(1u << %d);" % (31 - d.crbD))

    def i_mtfsb1(self, a, d):
        self.w("ctx.fpscr |= (1u << %d);" % (31 - d.crbD))

    def i_mcrfs(self, a, d):
        self.w("ctx.cr[%d].set_bits((ctx.fpscr >> %d) & 0xF);" % (d.crfD, (7 - d.crfS) * 4))

    # --- vector compare -----------------------------------------------------------------------
    def _vcmp(self, a, d, expr):
        self.w("%s = %s;" % (V(d.vD), expr.format(A=V(d.vA), B=V(d.vB))))
        if d.f.get("Rc"):
            self.w("ctx.cr[6].set_vcmp(%s);" % V(d.vD))

    # --- vector permutes with element-index translation -----------------------------------------
    def i_vspltw(self, a, d):
        lane = 3 - (d.UIMM & 3)
        self.w("%s.i = _mm_shuffle_epi32(%s.i, 0x%X);" % (V(d.vD), V(d.vB), lane * 0x55))

    def i_vspltw128(self, a, d):
        lane = 3 - (d.IMM & 3)
        self.w("%s.i = _mm_shuffle_epi32(%s.i, 0x%X);" % (V(d.vD), V(d.vB), lane * 0x55))

    def i_vsplth(self, a, d):
        self.w("%s = vsplth(%s, %d);" % (V(d.vD), V(d.vB), 7 - (d.UIMM & 7)))

    def i_vspltb(self, a, d):
        self.w("%s = vspltb(%s, %d);" % (V(d.vD), V(d.vB), 15 - (d.UIMM & 15)))

    def i_vpermwi128(self, a, d):
        p = d.PERM
        sel = [(p >> (6 - 2 * i)) & 3 for i in range(4)]  # guest element i <- vB[sel[i]]
        host = [3 - sel[3 - j] for j in range(4)]  # host lane j
        imm = host[0] | (host[1] << 2) | (host[2] << 4) | (host[3] << 6)
        self.w("%s.i = _mm_shuffle_epi32(%s.i, 0x%X);" % (V(d.vD), V(d.vB), imm))

    def i_vrlimi128(self, a, d):
        rot = d.z & 3
        # rotated guest element i = vB[(i + rot) & 3]; host lane j = guest 3-j
        host = [3 - ((3 - j + rot) & 3) for j in range(4)]
        imm = host[0] | (host[1] << 2) | (host[2] << 4) | (host[3] << 6)
        blend = d.IMM & 0xF  # guest x = bit 3 = host lane 3 ... guest w = bit 0 = host lane 0
        if blend == 0:
            return
        src = "_mm_shuffle_ps(%s.f, %s.f, 0x%X)" % (V(d.vB), V(d.vB), imm) if rot else "%s.f" % V(d.vB)
        if blend == 0xF:
            self.w("%s.f = %s;" % (V(d.vD), src))
        else:
            self.w("%s.f = _mm_blend_ps(%s.f, %s, 0x%X);" % (V(d.vD), V(d.vD), src, blend))

    def i_vsldoi(self, a, d):
        sh = d.SH & 15
        if sh == 0:
            self.w("%s = %s;" % (V(d.vD), V(d.vA)))
        else:
            self.w("%s.i = _mm_alignr_epi8(%s.i, %s.i, %d);" % (V(d.vD), V(d.vA), V(d.vB), 16 - sh))

    i_vsldoi128 = i_vsldoi

    def i_vmrghw(self, a, d):
        self.w("%s.i = _mm_unpackhi_epi32(%s.i, %s.i);" % (V(d.vD), V(d.vB), V(d.vA)))

    i_vmrghw128 = i_vmrghw

    def i_vmrglw(self, a, d):
        self.w("%s.i = _mm_unpacklo_epi32(%s.i, %s.i);" % (V(d.vD), V(d.vB), V(d.vA)))

    i_vmrglw128 = i_vmrglw

    def i_vmrghh(self, a, d):
        self.w("%s.i = _mm_unpackhi_epi16(%s.i, %s.i);" % (V(d.vD), V(d.vB), V(d.vA)))

    def i_vmrglh(self, a, d):
        self.w("%s.i = _mm_unpacklo_epi16(%s.i, %s.i);" % (V(d.vD), V(d.vB), V(d.vA)))

    def i_vmrghb(self, a, d):
        self.w("%s.i = _mm_unpackhi_epi8(%s.i, %s.i);" % (V(d.vD), V(d.vB), V(d.vA)))

    def i_vmrglb(self, a, d):
        self.w("%s.i = _mm_unpacklo_epi8(%s.i, %s.i);" % (V(d.vD), V(d.vB), V(d.vA)))

    def i_vperm(self, a, d):
        self.w("%s = vperm(%s, %s, %s);" % (V(d.vD), V(d.vA), V(d.vB), V(d.vC)))

    i_vperm128 = i_vperm

    def i_vpkd3d128(self, a, d):
        self.w("%s = vpkd3d128(%s, %s, %d, %d, %d);" % (V(d.vD), V(d.vD), V(d.vB), d.IMM >> 2, d.IMM & 3, d.z))

    def i_vupkd3d128(self, a, d):
        self.w("%s = vupkd3d128(%s, %d);" % (V(d.vD), V(d.vB), d.IMM >> 2))

    def i_vspltisw(self, a, d):
        self.w("%s.i = _mm_set1_epi32(%d);" % (V(d.vD), d.SIMM))

    def i_vspltisw128(self, a, d):
        self.w("%s.i = _mm_set1_epi32(%d);" % (V(d.vD), d.IMM))

    def i_vspltish(self, a, d):
        self.w("%s.i = _mm_set1_epi16(%d);" % (V(d.vD), d.SIMM))

    def i_vspltisb(self, a, d):
        self.w("%s.i = _mm_set1_epi8(%d);" % (V(d.vD), d.SIMM))

    def _vconv(self, d, fn, imm):
        self.w("%s = %s(%s, %d);" % (V(d.vD), fn, V(d.vB), imm))

    def i_vcfsx(self, a, d):
        self._vconv(d, "vcfsx", d.UIMM)

    def i_vcfux(self, a, d):
        self._vconv(d, "vcfux", d.UIMM)

    def i_vctsxs(self, a, d):
        self._vconv(d, "vctsxs", d.UIMM)

    def i_vctuxs(self, a, d):
        self._vconv(d, "vctuxs", d.UIMM)

    def i_vcsxwfp128(self, a, d):
        self._vconv(d, "vcfsx", d.IMM)

    def i_vcuxwfp128(self, a, d):
        self._vconv(d, "vcfux", d.IMM)

    def i_vcfpsxws128(self, a, d):
        self._vconv(d, "vctsxs", d.IMM)

    def i_vcfpuxws128(self, a, d):
        self._vconv(d, "vctuxs", d.IMM)

    def i_mfvscr(self, a, d):
        self.w("%s.i = _mm_set_epi32(ctx.vscr, 0, 0, 0);" % V(d.vD))  # word 3 (guest) == host lane 0

    def i_mtvscr(self, a, d):
        self.w("ctx.vscr = %s.u32[0];" % V(d.vB))


# ----------------------------------------------------------------------------------------------
# Table-driven instructions
# ----------------------------------------------------------------------------------------------
GENERIC = {}


def _reg(name):
    def deco(fn):
        for n in name.split():
            GENERIC[n] = fn
        return fn
    return deco


INT_LOADS = {
    "lbz": ("d", False, "PPC_LOAD_U8(ea)", "u64"),
    "lbzu": ("d", True, "PPC_LOAD_U8(ea)", "u64"),
    "lbzx": ("x", False, "PPC_LOAD_U8(ea)", "u64"),
    "lbzux": ("x", True, "PPC_LOAD_U8(ea)", "u64"),
    "lhz": ("d", False, "PPC_LOAD_U16(ea)", "u64"),
    "lhzu": ("d", True, "PPC_LOAD_U16(ea)", "u64"),
    "lhzx": ("x", False, "PPC_LOAD_U16(ea)", "u64"),
    "lhzux": ("x", True, "PPC_LOAD_U16(ea)", "u64"),
    "lha": ("d", False, "(int16_t)PPC_LOAD_U16(ea)", "s64"),
    "lhau": ("d", True, "(int16_t)PPC_LOAD_U16(ea)", "s64"),
    "lhax": ("x", False, "(int16_t)PPC_LOAD_U16(ea)", "s64"),
    "lhaux": ("x", True, "(int16_t)PPC_LOAD_U16(ea)", "s64"),
    "lwz": ("d", False, "PPC_LOAD_U32(ea)", "u64"),
    "lwzu": ("d", True, "PPC_LOAD_U32(ea)", "u64"),
    "lwzx": ("x", False, "PPC_LOAD_U32(ea)", "u64"),
    "lwzux": ("x", True, "PPC_LOAD_U32(ea)", "u64"),
    "lwa": ("d", False, "(int32_t)PPC_LOAD_U32(ea)", "s64"),
    "lwax": ("x", False, "(int32_t)PPC_LOAD_U32(ea)", "s64"),
    "lwaux": ("x", True, "(int32_t)PPC_LOAD_U32(ea)", "s64"),
    "ld": ("d", False, "PPC_LOAD_U64(ea)", "u64"),
    "ldu": ("d", True, "PPC_LOAD_U64(ea)", "u64"),
    "ldx": ("x", False, "PPC_LOAD_U64(ea)", "u64"),
    "ldux": ("x", True, "PPC_LOAD_U64(ea)", "u64"),
    "lwbrx": ("x", False, "_byteswap_ulong(PPC_LOAD_U32(ea))", "u64"),
    "lhbrx": ("x", False, "_byteswap_ushort(PPC_LOAD_U16(ea))", "u64"),
}
INT_STORES = {
    "stb": ("d", False, "PPC_STORE_U8(ea, {S}.u8);"),
    "stbu": ("d", True, "PPC_STORE_U8(ea, {S}.u8);"),
    "stbx": ("x", False, "PPC_STORE_U8(ea, {S}.u8);"),
    "stbux": ("x", True, "PPC_STORE_U8(ea, {S}.u8);"),
    "sth": ("d", False, "PPC_STORE_U16(ea, {S}.u16);"),
    "sthu": ("d", True, "PPC_STORE_U16(ea, {S}.u16);"),
    "sthx": ("x", False, "PPC_STORE_U16(ea, {S}.u16);"),
    "sthux": ("x", True, "PPC_STORE_U16(ea, {S}.u16);"),
    "stw": ("d", False, "PPC_STORE_U32(ea, {S}.u32);"),
    "stwu": ("d", True, "PPC_STORE_U32(ea, {S}.u32);"),
    "stwx": ("x", False, "PPC_STORE_U32(ea, {S}.u32);"),
    "stwux": ("x", True, "PPC_STORE_U32(ea, {S}.u32);"),
    "std": ("d", False, "PPC_STORE_U64(ea, {S}.u64);"),
    "stdu": ("d", True, "PPC_STORE_U64(ea, {S}.u64);"),
    "stdx": ("x", False, "PPC_STORE_U64(ea, {S}.u64);"),
    "stdux": ("x", True, "PPC_STORE_U64(ea, {S}.u64);"),
    "stwbrx": ("x", False, "PPC_STORE_U32(ea, _byteswap_ulong({S}.u32));"),
    "sthbrx": ("x", False, "PPC_STORE_U16(ea, _byteswap_ushort({S}.u16));"),
}
FP_LOADS = {
    "lfs": ("d", False, "{D}.f64 = ppc_u2f(PPC_LOAD_U32(ea));"),
    "lfsu": ("d", True, "{D}.f64 = ppc_u2f(PPC_LOAD_U32(ea));"),
    "lfsx": ("x", False, "{D}.f64 = ppc_u2f(PPC_LOAD_U32(ea));"),
    "lfsux": ("x", True, "{D}.f64 = ppc_u2f(PPC_LOAD_U32(ea));"),
    "lfd": ("d", False, "{D}.u64 = PPC_LOAD_U64(ea);"),
    "lfdu": ("d", True, "{D}.u64 = PPC_LOAD_U64(ea);"),
    "lfdx": ("x", False, "{D}.u64 = PPC_LOAD_U64(ea);"),
    "lfdux": ("x", True, "{D}.u64 = PPC_LOAD_U64(ea);"),
    "stfs": ("d", False, "PPC_STORE_U32(ea, ppc_f2u((float){D}.f64));"),
    "stfsu": ("d", True, "PPC_STORE_U32(ea, ppc_f2u((float){D}.f64));"),
    "stfsx": ("x", False, "PPC_STORE_U32(ea, ppc_f2u((float){D}.f64));"),
    "stfsux": ("x", True, "PPC_STORE_U32(ea, ppc_f2u((float){D}.f64));"),
    "stfd": ("d", False, "PPC_STORE_U64(ea, {D}.u64);"),
    "stfdu": ("d", True, "PPC_STORE_U64(ea, {D}.u64);"),
    "stfdx": ("x", False, "PPC_STORE_U64(ea, {D}.u64);"),
    "stfdux": ("x", True, "PPC_STORE_U64(ea, {D}.u64);"),
    "stfiwx": ("x", False, "PPC_STORE_U32(ea, {D}.u32);"),
}


def _make_int_load(n, spec):
    form, upd, expr, fld = spec

    def fn(self, a, d):
        self._ld(d, form, upd, expr, "%s.%s" % (R(d.rD), fld))
    GENERIC[n] = fn


def _make_int_store(n, spec):
    form, upd, stmt = spec

    def fn(self, a, d):
        self._st(d, form, upd, stmt.format(S=R(d.rD)))
    GENERIC[n] = fn


def _make_fp_mem(n, spec):
    form, upd, stmt = spec

    def fn(self, a, d):
        self._st(d, form, upd, stmt.format(D=F(d.frD) if "frD" in d.f else F(d.rD)))
    GENERIC[n] = fn


for _n, _s in INT_LOADS.items():
    _make_int_load(_n, _s)
for _n, _s in INT_STORES.items():
    _make_int_store(_n, _s)
for _n, _s in FP_LOADS.items():
    _make_fp_mem(_n, _s)

# FP arithmetic: name -> expression (double); single-precision ops wrap in float()
FP_OPS = {
    "fadd": "{A} + {B}", "fsub": "{A} - {B}", "fmul": "{A} * {C}", "fdiv": "{A} / {B}",
    "fmadd": "{A} * {C} + {B}", "fmsub": "{A} * {C} - {B}", "fnmadd": "-({A} * {C} + {B})",
    "fnmsub": "-({A} * {C} - {B})", "fsqrt": "sqrt({B})", "fsel": "{A} >= 0.0 ? {C} : {B}",
    "fre": "1.0 / {B}", "frsqrte": "1.0 / sqrt({B})",
    "fabs": "fabs({B})", "fnabs": "-fabs({B})", "fneg": "-{B}", "fmr": "{B}",
}
FPS_OPS = {"fadds": "fadd", "fsubs": "fsub", "fmuls": "fmul", "fdivs": "fdiv", "fmadds": "fmadd",
           "fmsubs": "fmsub", "fnmadds": "fnmadd", "fnmsubs": "fnmsub", "fsqrts": "fsqrt", "fres": "fre"}


def _make_fp(n, expr, single):
    def fn(self, a, d):
        e = expr.format(A=F(d.f.get("frA", 0)) + ".f64", B=F(d.f.get("frB", 0)) + ".f64", C=F(d.f.get("frC", 0)) + ".f64")
        if n in ("fabs", "fnabs", "fneg", "fmr"):
            # bit-exact sign manipulation
            if n == "fmr":
                self.w("%s.u64 = %s.u64;" % (F(d.frD), F(d.frB)))
            elif n == "fabs":
                self.w("%s.u64 = %s.u64 & ~0x8000000000000000ull;" % (F(d.frD), F(d.frB)))
            elif n == "fnabs":
                self.w("%s.u64 = %s.u64 | 0x8000000000000000ull;" % (F(d.frD), F(d.frB)))
            else:
                self.w("%s.u64 = %s.u64 ^ 0x8000000000000000ull;" % (F(d.frD), F(d.frB)))
        elif single:
            self.w("%s.f64 = double(float(%s));" % (F(d.frD), e))
        else:
            self.w("%s.f64 = %s;" % (F(d.frD), e))
        if d.f.get("Rc"):
            self.w("ctx.cr[1].set_bits(ctx.fpscr >> 28);")
    GENERIC[n] = fn


for _n, _e in FP_OPS.items():
    _make_fp(_n, _e, False)
for _n, _b in FPS_OPS.items():
    _make_fp(_n, FP_OPS[_b], True)


@_reg("frsp")
def _frsp(self, a, d):
    self.w("%s.f64 = double(float(%s.f64));" % (F(d.frD), F(d.frB)))


@_reg("fctiwz")
def _fctiwz(self, a, d):
    self.w("%s.s64 = ppc_fctiwz(%s.f64);" % (F(d.frD), F(d.frB)))


@_reg("fctiw")
def _fctiw(self, a, d):
    self.w("%s.s64 = ppc_fctiw(%s.f64);" % (F(d.frD), F(d.frB)))


@_reg("fctidz")
def _fctidz(self, a, d):
    self.w("%s.s64 = ppc_fctidz(%s.f64);" % (F(d.frD), F(d.frB)))


@_reg("fctid")
def _fctid(self, a, d):
    self.w("%s.s64 = ppc_fctid(%s.f64);" % (F(d.frD), F(d.frB)))


@_reg("fcfid")
def _fcfid(self, a, d):
    self.w("%s.f64 = double(%s.s64);" % (F(d.frD), F(d.frB)))


# --- vector memory ---------------------------------------------------------------------------
VMEM = {
    "lvx": "{D} = vload(base, ea & ~0xF);", "lvxl": "{D} = vload(base, ea & ~0xF);",
    "lvx128": "{D} = vload(base, ea & ~0xF);", "lvxl128": "{D} = vload(base, ea & ~0xF);",
    "stvx": "vstore(base, ea & ~0xF, {D});", "stvxl": "vstore(base, ea & ~0xF, {D});",
    "stvx128": "vstore(base, ea & ~0xF, {D});", "stvxl128": "vstore(base, ea & ~0xF, {D});",
    "lvlx": "{D} = vload_left(base, ea);", "lvlxl": "{D} = vload_left(base, ea);",
    "lvlx128": "{D} = vload_left(base, ea);", "lvlxl128": "{D} = vload_left(base, ea);",
    "lvrx": "{D} = vload_right(base, ea);", "lvrxl": "{D} = vload_right(base, ea);",
    "lvrx128": "{D} = vload_right(base, ea);", "lvrxl128": "{D} = vload_right(base, ea);",
    "stvlx": "vstore_left(base, ea, {D});", "stvlxl": "vstore_left(base, ea, {D});",
    "stvlx128": "vstore_left(base, ea, {D});", "stvlxl128": "vstore_left(base, ea, {D});",
    "stvrx": "vstore_right(base, ea, {D});", "stvrxl": "vstore_right(base, ea, {D});",
    "stvrx128": "vstore_right(base, ea, {D});", "stvrxl128": "vstore_right(base, ea, {D});",
    "lvewx": "{D} = vload(base, ea & ~0xF);", "lvewx128": "{D} = vload(base, ea & ~0xF);",
    "lvehx": "{D} = vload(base, ea & ~0xF);", "lvebx": "{D} = vload(base, ea & ~0xF);",
    "stvewx": "vstore_word(base, ea, {D});", "stvewx128": "vstore_word(base, ea, {D});",
    "stvehx": "vstore_half(base, ea, {D});", "stvebx": "vstore_byte(base, ea, {D});",
    "lvsl": "{D} = vlvsl(ea);", "lvsl128": "{D} = vlvsl(ea);",
    "lvsr": "{D} = vlvsr(ea);", "lvsr128": "{D} = vlvsr(ea);",
}


def _make_vmem(n, stmt):
    def fn(self, a, d):
        self.w("ea = %s + %s.u32;" % (ra0(d.rA), R(d.rB)))
        self.w(stmt.format(D=V(d.vD)))
    GENERIC[n] = fn


for _n, _s in VMEM.items():
    _make_vmem(_n, _s)

# --- vector arithmetic (lane-wise; no index translation needed) -------------------------------
VOPS3 = {
    # name: expression with {A},{B} (PPCVRegister) producing PPCVRegister
    "vaddfp": "vf(_mm_add_ps({A}.f, {B}.f))", "vaddfp128": "vf(_mm_add_ps({A}.f, {B}.f))",
    "vsubfp": "vf(_mm_sub_ps({A}.f, {B}.f))", "vsubfp128": "vf(_mm_sub_ps({A}.f, {B}.f))",
    "vmulfp128": "vf(_mm_mul_ps({A}.f, {B}.f))",
    "vmaxfp": "vf(_mm_max_ps({A}.f, {B}.f))", "vmaxfp128": "vf(_mm_max_ps({A}.f, {B}.f))",
    "vminfp": "vf(_mm_min_ps({A}.f, {B}.f))", "vminfp128": "vf(_mm_min_ps({A}.f, {B}.f))",
    "vand": "vi(_mm_and_si128({A}.i, {B}.i))", "vand128": "vi(_mm_and_si128({A}.i, {B}.i))",
    "vandc": "vi(_mm_andnot_si128({B}.i, {A}.i))", "vandc128": "vi(_mm_andnot_si128({B}.i, {A}.i))",
    "vor": "vi(_mm_or_si128({A}.i, {B}.i))", "vor128": "vi(_mm_or_si128({A}.i, {B}.i))",
    "vxor": "vi(_mm_xor_si128({A}.i, {B}.i))", "vxor128": "vi(_mm_xor_si128({A}.i, {B}.i))",
    "vnor": "vi(_mm_xor_si128(_mm_or_si128({A}.i, {B}.i), _mm_set1_epi32(-1)))",
    "vnor128": "vi(_mm_xor_si128(_mm_or_si128({A}.i, {B}.i), _mm_set1_epi32(-1)))",
    "vaddubm": "vi(_mm_add_epi8({A}.i, {B}.i))", "vadduhm": "vi(_mm_add_epi16({A}.i, {B}.i))",
    "vadduwm": "vi(_mm_add_epi32({A}.i, {B}.i))", "vsububm": "vi(_mm_sub_epi8({A}.i, {B}.i))",
    "vsubuhm": "vi(_mm_sub_epi16({A}.i, {B}.i))", "vsubuwm": "vi(_mm_sub_epi32({A}.i, {B}.i))",
    "vaddubs": "vi(_mm_adds_epu8({A}.i, {B}.i))", "vadduhs": "vi(_mm_adds_epu16({A}.i, {B}.i))",
    "vaddsbs": "vi(_mm_adds_epi8({A}.i, {B}.i))", "vaddshs": "vi(_mm_adds_epi16({A}.i, {B}.i))",
    "vsububs": "vi(_mm_subs_epu8({A}.i, {B}.i))", "vsubuhs": "vi(_mm_subs_epu16({A}.i, {B}.i))",
    "vsubsbs": "vi(_mm_subs_epi8({A}.i, {B}.i))", "vsubshs": "vi(_mm_subs_epi16({A}.i, {B}.i))",
    "vadduws": "vadduws({A}, {B})", "vaddsws": "vaddsws({A}, {B})", "vsubuws": "vsubuws({A}, {B})",
    "vsubsws": "vsubsws({A}, {B})", "vaddcuw": "vaddcuw({A}, {B})", "vsubcuw": "vsubcuw({A}, {B})",
    "vmaxub": "vi(_mm_max_epu8({A}.i, {B}.i))", "vmaxuh": "vi(_mm_max_epu16({A}.i, {B}.i))",
    "vmaxuw": "vi(_mm_max_epu32({A}.i, {B}.i))", "vmaxsb": "vi(_mm_max_epi8({A}.i, {B}.i))",
    "vmaxsh": "vi(_mm_max_epi16({A}.i, {B}.i))", "vmaxsw": "vi(_mm_max_epi32({A}.i, {B}.i))",
    "vminub": "vi(_mm_min_epu8({A}.i, {B}.i))", "vminuh": "vi(_mm_min_epu16({A}.i, {B}.i))",
    "vminuw": "vi(_mm_min_epu32({A}.i, {B}.i))", "vminsb": "vi(_mm_min_epi8({A}.i, {B}.i))",
    "vminsh": "vi(_mm_min_epi16({A}.i, {B}.i))", "vminsw": "vi(_mm_min_epi32({A}.i, {B}.i))",
    "vavgub": "vi(_mm_avg_epu8({A}.i, {B}.i))", "vavguh": "vi(_mm_avg_epu16({A}.i, {B}.i))",
    "vavgsb": "vavgsb({A}, {B})", "vavgsh": "vavgsh({A}, {B})", "vavguw": "vavguw({A}, {B})",
    "vavgsw": "vavgsw({A}, {B})",
    "vslb": "vslb({A}, {B})", "vslh": "vslh({A}, {B})", "vslw": "vslw({A}, {B})", "vslw128": "vslw({A}, {B})",
    "vsrb": "vsrb({A}, {B})", "vsrh": "vsrh({A}, {B})", "vsrw": "vsrw({A}, {B})", "vsrw128": "vsrw({A}, {B})",
    "vsrab": "vsrab({A}, {B})", "vsrah": "vsrah({A}, {B})", "vsraw": "vsraw({A}, {B})",
    "vsraw128": "vsraw({A}, {B})", "vrlb": "vrlb({A}, {B})", "vrlh": "vrlh({A}, {B})",
    "vrlw": "vrlw({A}, {B})", "vrlw128": "vrlw({A}, {B})",
    "vsl": "vsl({A}, {B})", "vsr": "vsr({A}, {B})", "vslo": "vslo({A}, {B})", "vslo128": "vslo({A}, {B})",
    "vsro": "vsro({A}, {B})", "vsro128": "vsro({A}, {B})",
    "vmsum3fp128": "vf(_mm_dp_ps({A}.f, {B}.f, 0xEF))", "vmsum4fp128": "vf(_mm_dp_ps({A}.f, {B}.f, 0xFF))",
    # pack: guest result = pack(A) || pack(B); host lanes reversed so B comes first
    "vpkuhum": "vi(vpk_u16_mod({B}.i, {A}.i))", "vpkuhum128": "vi(vpk_u16_mod({B}.i, {A}.i))",
    "vpkuwum": "vi(vpk_u32_mod({B}.i, {A}.i))", "vpkuwum128": "vi(vpk_u32_mod({B}.i, {A}.i))",
    "vpkuhus": "vi(vpk_u16_us({B}.i, {A}.i))", "vpkuhus128": "vi(vpk_u16_us({B}.i, {A}.i))",
    "vpkuwus": "vi(vpk_u32_us({B}.i, {A}.i))", "vpkuwus128": "vi(vpk_u32_us({B}.i, {A}.i))",
    "vpkshus": "vi(_mm_packus_epi16({B}.i, {A}.i))", "vpkshus128": "vi(_mm_packus_epi16({B}.i, {A}.i))",
    "vpkswus": "vi(_mm_packus_epi32({B}.i, {A}.i))", "vpkswus128": "vi(_mm_packus_epi32({B}.i, {A}.i))",
    "vpkshss": "vi(_mm_packs_epi16({B}.i, {A}.i))", "vpkshss128": "vi(_mm_packs_epi16({B}.i, {A}.i))",
    "vpkswss": "vi(_mm_packs_epi32({B}.i, {A}.i))", "vpkswss128": "vi(_mm_packs_epi32({B}.i, {A}.i))",
    "vpkpx": "vpkpx({A}, {B})",
    "vmuloub": "vmuloub({A}, {B})", "vmulouh": "vmulouh({A}, {B})", "vmulosb": "vmulosb({A}, {B})",
    "vmulosh": "vmulosh({A}, {B})", "vmuleub": "vmuleub({A}, {B})", "vmuleuh": "vmuleuh({A}, {B})",
    "vmulesb": "vmulesb({A}, {B})", "vmulesh": "vmulesh({A}, {B})",
    "vsum4ubs": "vsum4ubs(ctx, {A}, {B})", "vsum4sbs": "vsum4sbs(ctx, {A}, {B})",
    "vsum4shs": "vsum4shs(ctx, {A}, {B})", "vsum2sws": "vsum2sws(ctx, {A}, {B})",
    "vsumsws": "vsumsws(ctx, {A}, {B})",
}
VOPS2 = {
    "vrefp": "vf(_mm_div_ps(_mm_set1_ps(1.0f), {B}.f))", "vrefp128": "vf(_mm_div_ps(_mm_set1_ps(1.0f), {B}.f))",
    "vrsqrtefp": "vf(_mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps({B}.f)))",
    "vrsqrtefp128": "vf(_mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps({B}.f)))",
    "vexptefp": "vexptefp({B})", "vexptefp128": "vexptefp({B})",
    "vlogefp": "vlogefp({B})", "vlogefp128": "vlogefp({B})",
    "vrfin": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC))",
    "vrfin128": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC))",
    "vrfiz": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC))",
    "vrfiz128": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC))",
    "vrfip": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_POS_INF | _MM_FROUND_NO_EXC))",
    "vrfip128": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_POS_INF | _MM_FROUND_NO_EXC))",
    "vrfim": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC))",
    "vrfim128": "vf(_mm_round_ps({B}.f, _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC))",
    # unpack high/low (guest-high half == host-high lanes)
    "vupkhsb": "vi(_mm_cvtepi8_epi16(_mm_unpackhi_epi64({B}.i, {B}.i)))",
    "vupkhsb128": "vi(_mm_cvtepi8_epi16(_mm_unpackhi_epi64({B}.i, {B}.i)))",
    "vupklsb": "vi(_mm_cvtepi8_epi16({B}.i))", "vupklsb128": "vi(_mm_cvtepi8_epi16({B}.i))",
    "vupkhsh": "vi(_mm_cvtepi16_epi32(_mm_unpackhi_epi64({B}.i, {B}.i)))",
    "vupkhsh128": "vi(_mm_cvtepi16_epi32(_mm_unpackhi_epi64({B}.i, {B}.i)))",
    "vupklsh": "vi(_mm_cvtepi16_epi32({B}.i))", "vupklsh128": "vi(_mm_cvtepi16_epi32({B}.i))",
    "vupkhpx": "vupkhpx({B})", "vupklpx": "vupklpx({B})",
}
VCMP = {
    "vcmpeqfp": "vi(_mm_castps_si128(_mm_cmpeq_ps({A}.f, {B}.f)))",
    "vcmpgefp": "vi(_mm_castps_si128(_mm_cmpge_ps({A}.f, {B}.f)))",
    "vcmpgtfp": "vi(_mm_castps_si128(_mm_cmpgt_ps({A}.f, {B}.f)))",
    "vcmpbfp": "vcmpbfp({A}, {B})",
    "vcmpequb": "vi(_mm_cmpeq_epi8({A}.i, {B}.i))", "vcmpequh": "vi(_mm_cmpeq_epi16({A}.i, {B}.i))",
    "vcmpequw": "vi(_mm_cmpeq_epi32({A}.i, {B}.i))",
    "vcmpgtsb": "vi(_mm_cmpgt_epi8({A}.i, {B}.i))", "vcmpgtsh": "vi(_mm_cmpgt_epi16({A}.i, {B}.i))",
    "vcmpgtsw": "vi(_mm_cmpgt_epi32({A}.i, {B}.i))",
    "vcmpgtub": "vcmpgtub({A}, {B})", "vcmpgtuh": "vcmpgtuh({A}, {B})", "vcmpgtuw": "vcmpgtuw({A}, {B})",
}
for _n in ("vcmpeqfp", "vcmpgefp", "vcmpgtfp", "vcmpbfp", "vcmpequw"):
    VCMP[_n + "128"] = VCMP[_n]


def _make_v3(n, expr):
    def fn(self, a, d):
        self.w("%s = %s;" % (V(d.vD), expr.format(A=V(d.vA), B=V(d.vB))))
    GENERIC[n] = fn


def _make_v2(n, expr):
    def fn(self, a, d):
        self.w("%s = %s;" % (V(d.vD), expr.format(B=V(d.vB))))
    GENERIC[n] = fn


def _make_vcmp(n, expr):
    def fn(self, a, d):
        self._vcmp(a, d, expr)
    GENERIC[n] = fn


for _n, _e in VOPS3.items():
    _make_v3(_n, _e)
for _n, _e in VOPS2.items():
    _make_v2(_n, _e)
for _n, _e in VCMP.items():
    _make_vcmp(_n, _e)


@_reg("vmaddfp")
def _vmaddfp(self, a, d):
    self.w("%s.f = _mm_add_ps(_mm_mul_ps(%s.f, %s.f), %s.f);" % (V(d.vD), V(d.vA), V(d.vC), V(d.vB)))


@_reg("vnmsubfp")
def _vnmsubfp(self, a, d):
    self.w("%s.f = _mm_sub_ps(%s.f, _mm_mul_ps(%s.f, %s.f));" % (V(d.vD), V(d.vB), V(d.vA), V(d.vC)))


@_reg("vmaddfp128")
def _vmaddfp128(self, a, d):
    self.w("%s.f = _mm_add_ps(_mm_mul_ps(%s.f, %s.f), %s.f);" % (V(d.vD), V(d.vA), V(d.vB), V(d.vD)))


@_reg("vmaddcfp128")
def _vmaddcfp128(self, a, d):
    self.w("%s.f = _mm_add_ps(_mm_mul_ps(%s.f, %s.f), %s.f);" % (V(d.vD), V(d.vA), V(d.vD), V(d.vB)))


@_reg("vnmsubfp128")
def _vnmsubfp128(self, a, d):
    self.w("%s.f = _mm_sub_ps(%s.f, _mm_mul_ps(%s.f, %s.f));" % (V(d.vD), V(d.vD), V(d.vA), V(d.vB)))


@_reg("vsel")
def _vsel(self, a, d):
    self.w("%s.i = _mm_or_si128(_mm_andnot_si128(%s.i, %s.i), _mm_and_si128(%s.i, %s.i));" %
           (V(d.vD), V(d.vC), V(d.vA), V(d.vC), V(d.vB)))


@_reg("vsel128")
def _vsel128(self, a, d):
    # vsel128 vD, vA, vB, vD : mask is vD
    self.w("%s.i = _mm_or_si128(_mm_andnot_si128(%s.i, %s.i), _mm_and_si128(%s.i, %s.i));" %
           (V(d.vD), V(d.vD), V(d.vA), V(d.vD), V(d.vB)))


VA_INT = {"vmhaddshs": "vmhaddshs", "vmhraddshs": "vmhraddshs", "vmladduhm": "vmladduhm",
          "vmsumubm": "vmsumubm", "vmsummbm": "vmsummbm", "vmsumuhm": "vmsumuhm", "vmsumuhs": "vmsumuhs",
          "vmsumshm": "vmsumshm", "vmsumshs": "vmsumshs"}


def _make_va(n, fn_name):
    def fn(self, a, d):
        self.w("%s = %s(%s, %s, %s);" % (V(d.vD), fn_name, V(d.vA), V(d.vB), V(d.vC)))
    GENERIC[n] = fn


for _n, _f in VA_INT.items():
    _make_va(_n, _f)
