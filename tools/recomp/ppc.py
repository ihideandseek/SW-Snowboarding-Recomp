"""Xenon (Xbox 360) PowerPC instruction decoder: PPC64 integer/FPU/branch + AltiVec + VMX128.

decode(word) -> Insn(name, fields) or None.  Field names follow the ISA manuals:
  rD/rS/rA/rB, frD..frC, vD/vA/vB/vC (0..127 for VMX128), crfD, crbD/A/B, BO, BI, BD, LI,
  SIMM/UIMM, SH, MB, ME, Rc, OE, AA, LK, etc.
"""


class Insn:
    __slots__ = ("name", "f", "word")

    def __init__(self, name, word, **f):
        self.name = name
        self.word = word
        self.f = f

    def __getattr__(self, k):
        try:
            return self.f[k]
        except KeyError:
            raise AttributeError(k)

    def __repr__(self):
        return "%s %s" % (self.name, " ".join("%s=%s" % kv for kv in self.f.items()))


def bits(w, hi, lo):
    """Extract IBM-numbered bits hi..lo (0 = MSB)."""
    return (w >> (31 - lo)) & ((1 << (lo - hi + 1)) - 1)


def sext(v, n):
    return v - (1 << n) if v & (1 << (n - 1)) else v


# --- primary opcode fields --------------------------------------------------------------------
def _d(w):
    return dict(rD=bits(w, 6, 10), rA=bits(w, 11, 15), SIMM=sext(w & 0xFFFF, 16))


def _x(w):
    return dict(rD=bits(w, 6, 10), rA=bits(w, 11, 15), rB=bits(w, 16, 20), Rc=w & 1)


# Opcode 31 extended table: xop (bits 21-30) -> (name, kind)
X31 = {
    0: "cmp", 4: "tw", 6: "lvsl", 7: "lvebx", 8: "subfc", 9: "mulhdu", 10: "addc", 11: "mulhwu",
    19: "mfcr", 20: "lwarx", 21: "ldx", 23: "lwzx", 24: "slw", 26: "cntlzw", 27: "sld", 28: "and",
    32: "cmpl", 38: "lvsr", 39: "lvehx", 40: "subf", 53: "ldux", 54: "dcbst", 55: "lwzux", 58: "cntlzd",
    60: "andc", 68: "td", 71: "lvewx", 73: "mulhd", 75: "mulhw", 83: "mfmsr", 84: "ldarx", 86: "dcbf",
    87: "lbzx", 103: "lvx", 104: "neg", 119: "lbzux", 124: "nor", 135: "stvebx", 136: "subfe",
    138: "adde", 144: "mtcrf", 146: "mtmsr", 149: "stdx", 150: "stwcx.", 151: "stwx", 167: "stvehx",
    178: "mtmsrd", 181: "stdux", 183: "stwux", 199: "stvewx", 200: "subfze", 202: "addze",
    214: "stdcx.", 215: "stbx", 231: "stvx", 232: "subfme", 233: "mulld", 234: "addme", 235: "mullw",
    246: "dcbtst", 247: "stbux", 266: "add", 278: "dcbt", 279: "lhzx", 284: "eqv", 311: "lhzux",
    316: "xor", 339: "mfspr", 341: "lwax", 343: "lhax", 359: "lvxl", 371: "mftb", 373: "lwaux",
    375: "lhaux", 407: "sthx", 412: "orc", 439: "sthux", 444: "or", 457: "divdu", 459: "divwu",
    467: "mtspr", 470: "dcbi", 476: "nand", 487: "stvxl", 489: "divd", 491: "divw", 519: "lvlx",
    533: "lswx", 534: "lwbrx", 535: "lfsx", 536: "srw", 539: "srd", 551: "lvrx", 567: "lfsux",
    595: "mfsr", 597: "lswi", 598: "sync", 599: "lfdx", 631: "lfdux", 647: "stvlx", 661: "stswx",
    662: "stwbrx", 663: "stfsx", 679: "stvrx", 695: "stfsux", 725: "stswi", 727: "stfdx", 759: "stfdux",
    775: "stvlxl", 790: "lhbrx", 792: "sraw", 794: "srad", 807: "stvrxl", 824: "srawi", 826: "sradi",
    827: "sradi", 854: "eieio", 918: "sthbrx", 922: "extsh", 954: "extsb", 982: "icbi", 983: "stfiwx",
    986: "extsw", 1014: "dcbz", 1015: "dcbz128" if False else "dcbz",
    # 0x3F6 is dcbz; the 128-byte variant is encoded with bit 10 (L) set on Xenon
    1047: "lvlxl" if False else None,
}
X31 = {k: v for k, v in X31.items() if v}
X31_LV = {519: "lvlx", 551: "lvrx", 647: "stvlx", 679: "stvrx", 775: "lvlxl", 807: "lvrxl",
          903: "stvlxl", 935: "stvrxl"}
X31_OE = {"subfc", "addc", "subf", "neg", "subfe", "adde", "subfze", "addze", "subfme", "mulld",
          "addme", "mullw", "add", "divdu", "divwu", "divd", "divw", "mulhdu", "mulhwu", "mulhd", "mulhw"}

X19 = {0: "mcrf", 16: "bclr", 33: "crnor", 50: "rfi", 129: "crandc", 150: "isync", 193: "crxor",
       225: "crnand", 257: "crand", 289: "creqv", 417: "crorc", 449: "cror", 528: "bcctr", 18: "rfid"}

X59 = {18: "fdivs", 20: "fsubs", 21: "fadds", 22: "fsqrts", 24: "fres", 25: "fmuls", 28: "fmsubs",
       29: "fmadds", 30: "fnmsubs", 31: "fnmadds"}
X63_A = {18: "fdiv", 20: "fsub", 21: "fadd", 22: "fsqrt", 23: "fsel", 25: "fmul", 26: "frsqrte",
         28: "fmsub", 29: "fmadd", 30: "fnmsub", 31: "fnmadd", 24: "fre"}
X63_X = {0: "fcmpu", 12: "frsp", 14: "fctiw", 15: "fctiwz", 32: "fcmpo", 38: "mtfsb1", 40: "fneg",
         64: "mcrfs", 70: "mtfsb0", 72: "fmr", 134: "mtfsfi", 136: "fnabs", 264: "fabs", 583: "mffs",
         711: "mtfsf", 814: "fctid", 815: "fctidz", 846: "fcfid"}

# AltiVec opcode 4, VX-form (11-bit xop)
VX4 = {
    0: "vaddubm", 2: "vmaxub", 4: "vrlb", 8: "vmuloub", 10: "vaddfp", 12: "vmrghb", 14: "vpkuhum",
    64: "vadduhm", 66: "vmaxuh", 68: "vrlh", 72: "vmulouh", 74: "vsubfp", 76: "vmrghh", 78: "vpkuwum",
    128: "vadduwm", 130: "vmaxuw", 132: "vrlw", 140: "vmrghw", 142: "vpkuhus", 206: "vpkuwus",
    258: "vmaxsb", 260: "vslb", 264: "vmulosb", 266: "vrefp", 268: "vmrglb", 270: "vpkshus",
    322: "vmaxsh", 324: "vslh", 328: "vmulosh", 330: "vrsqrtefp", 332: "vmrglh", 334: "vpkswus",
    384: "vaddcuw", 386: "vmaxsw", 388: "vslw", 394: "vexptefp", 396: "vmrglw", 398: "vpkshss",
    452: "vsl", 458: "vlogefp", 462: "vpkswss", 512: "vaddubs", 514: "vminub", 516: "vsrb",
    520: "vmuleub", 522: "vrfin", 524: "vspltb", 526: "vupkhsb", 576: "vadduhs", 578: "vminuh",
    580: "vsrh", 584: "vmuleuh", 586: "vrfiz", 588: "vsplth", 590: "vupkhsh", 640: "vadduws",
    642: "vminuw", 644: "vsrw", 650: "vrfip", 652: "vspltw", 654: "vupklsb", 708: "vsr", 714: "vrfim",
    718: "vupklsh", 768: "vaddsbs", 770: "vminsb", 772: "vsrab", 776: "vmulesb", 778: "vcfux",
    780: "vspltisb", 782: "vpkpx", 832: "vaddshs", 834: "vminsh", 836: "vsrah", 840: "vmulesh",
    842: "vcfsx", 844: "vspltish", 846: "vupkhpx", 896: "vaddsws", 898: "vminsw", 900: "vsraw",
    906: "vctuxs", 908: "vspltisw", 970: "vctsxs", 974: "vupklpx", 1024: "vsububm", 1026: "vavgub",
    1028: "vand", 1034: "vmaxfp", 1036: "vslo", 1088: "vsubuhm", 1090: "vavguh", 1092: "vandc",
    1098: "vminfp", 1100: "vsro", 1152: "vsubuwm", 1154: "vavguw", 1156: "vor", 1220: "vxor",
    1282: "vavgsb", 1284: "vnor", 1346: "vavgsh", 1408: "vsubcuw", 1410: "vavgsw", 1536: "vsububs",
    1540: "mfvscr", 1544: "vsum4ubs", 1600: "vsubuhs", 1604: "mtvscr", 1608: "vsum4shs",
    1664: "vsubuws", 1672: "vsum2sws", 1792: "vsubsbs", 1800: "vsum4sbs", 1856: "vsubshs",
    1920: "vsubsws", 1928: "vsumsws",
}
VC4 = {6: "vcmpequb", 70: "vcmpequh", 134: "vcmpequw", 198: "vcmpeqfp", 454: "vcmpgefp",
       518: "vcmpgtub", 582: "vcmpgtuh", 646: "vcmpgtuw", 710: "vcmpgtfp", 774: "vcmpgtsb",
       838: "vcmpgtsh", 902: "vcmpgtsw", 966: "vcmpbfp"}
VA4 = {32: "vmhaddshs", 33: "vmhraddshs", 34: "vmladduhm", 36: "vmsumubm", 37: "vmsummbm",
       38: "vmsumuhm", 39: "vmsumuhs", 40: "vmsumshm", 41: "vmsumshs", 42: "vsel", 43: "vperm",
       44: "vsldoi", 46: "vmaddfp", 47: "vnmsubfp"}

# VMX128
VX128_1 = {3: "lvsl128", 67: "lvsr128", 131: "lvewx128", 195: "lvx128", 387: "stvewx128",
           451: "stvx128", 707: "lvxl128", 963: "stvxl128", 1027: "lvlx128", 1091: "lvrx128",
           1283: "stvlx128", 1347: "stvrx128", 1539: "lvlxl128", 1603: "lvrxl128", 1795: "stvlxl128",
           1859: "stvrxl128"}
VX128_5 = {16: "vaddfp128", 80: "vsubfp128", 144: "vmulfp128", 208: "vmaddfp128",
           272: "vmaddcfp128", 336: "vnmsubfp128", 400: "vmsum3fp128", 464: "vmsum4fp128",
           512: "vpkshss128", 528: "vand128", 576: "vpkshus128", 592: "vandc128", 640: "vpkswss128",
           656: "vnor128", 704: "vpkswus128", 720: "vor128", 768: "vpkuhum128", 784: "vxor128",
           832: "vpkuhus128", 848: "vsel128", 896: "vpkuwum128", 912: "vslo128", 960: "vpkuwus128",
           976: "vsro128"}
VX128_6 = {0: "vcmpeqfp128", 64: "vcmpeqfp128", 80: "vrlw128", 128: "vcmpgefp128",
           192: "vcmpgefp128", 208: "vslw128", 256: "vcmpgtfp128", 320: "vcmpgtfp128",
           336: "vsraw128", 384: "vcmpbfp128", 448: "vcmpbfp128", 464: "vsrw128",
           512: "vcmpequw128", 576: "vcmpequw128", 640: "vmaxfp128", 704: "vminfp128",
           768: "vmrghw128", 832: "vmrglw128", 896: "vupkhsb128", 960: "vupklsb128"}
VX128_3 = {560: "vcfpsxws128", 624: "vcfpuxws128", 688: "vcsxwfp128", 752: "vcuxwfp128",
           816: "vrfim128", 880: "vrfin128", 944: "vrfip128", 1008: "vrfiz128", 1584: "vrefp128",
           1648: "vrsqrtefp128", 1712: "vexptefp128", 1776: "vlogefp128", 1840: "vspltw128",
           1904: "vspltisw128", 2032: "vupkd3d128"}


def _vd128(w):
    return ((w >> 21) & 0x1F) | (((w >> 2) & 3) << 5)


def _va128(w):
    return ((w >> 16) & 0x1F) | (w & 0x20) | (((w >> 10) & 1) << 6)


def _vb128(w):
    return ((w >> 11) & 0x1F) | ((w & 3) << 5)


def decode(w):
    op = w >> 26
    if op == 18:
        return Insn("b", w, LI=sext(w & 0x03FFFFFC, 26), AA=(w >> 1) & 1, LK=w & 1)
    if op == 16:
        return Insn("bc", w, BO=bits(w, 6, 10), BI=bits(w, 11, 15), BD=sext(w & 0xFFFC, 16),
                    AA=(w >> 1) & 1, LK=w & 1)
    if op == 19:
        xo = bits(w, 21, 30)
        n = X19.get(xo)
        if n is None:
            return None
        if n in ("bclr", "bcctr"):
            return Insn(n, w, BO=bits(w, 6, 10), BI=bits(w, 11, 15), LK=w & 1)
        if n == "mcrf":
            return Insn(n, w, crfD=bits(w, 6, 8), crfS=bits(w, 11, 13))
        return Insn(n, w, crbD=bits(w, 6, 10), crbA=bits(w, 11, 15), crbB=bits(w, 16, 20))
    simple_d = {14: "addi", 15: "addis", 12: "addic", 13: "addic.", 8: "subfic", 7: "mulli",
                32: "lwz", 33: "lwzu", 34: "lbz", 35: "lbzu", 36: "stw", 37: "stwu", 38: "stb",
                39: "stbu", 40: "lhz", 41: "lhzu", 42: "lha", 43: "lhau", 44: "sth", 45: "sthu",
                46: "lmw", 47: "stmw", 48: "lfs", 49: "lfsu", 50: "lfd", 51: "lfdu", 52: "stfs",
                53: "stfsu", 54: "stfd", 55: "stfdu"}
    if op in simple_d:
        return Insn(simple_d[op], w, **_d(w))
    if op in (24, 25, 26, 27, 28, 29):
        names = {24: "ori", 25: "oris", 26: "xori", 27: "xoris", 28: "andi.", 29: "andis."}
        return Insn(names[op], w, rS=bits(w, 6, 10), rA=bits(w, 11, 15), UIMM=w & 0xFFFF)
    if op in (10, 11):
        return Insn("cmpli" if op == 10 else "cmpi", w, crfD=bits(w, 6, 8), L=bits(w, 10, 10),
                    rA=bits(w, 11, 15), SIMM=sext(w & 0xFFFF, 16), UIMM=w & 0xFFFF)
    if op == 3:
        return Insn("twi", w, TO=bits(w, 6, 10), rA=bits(w, 11, 15), SIMM=sext(w & 0xFFFF, 16))
    if op == 2:
        return Insn("tdi", w, TO=bits(w, 6, 10), rA=bits(w, 11, 15), SIMM=sext(w & 0xFFFF, 16))
    if op == 17:
        return Insn("sc", w, LEV=bits(w, 20, 26))
    if op in (20, 21, 23):
        names = {20: "rlwimi", 21: "rlwinm", 23: "rlwnm"}
        return Insn(names[op], w, rS=bits(w, 6, 10), rA=bits(w, 11, 15), SH=bits(w, 16, 20),
                    rB=bits(w, 16, 20), MB=bits(w, 21, 25), ME=bits(w, 26, 30), Rc=w & 1)
    if op == 30:
        xo = bits(w, 27, 29)
        rS, rA = bits(w, 6, 10), bits(w, 11, 15)
        sh = bits(w, 16, 20) | (bits(w, 30, 30) << 5)
        mb = bits(w, 21, 25) | (bits(w, 26, 26) << 5)
        names = {0: "rldicl", 1: "rldicr", 2: "rldic", 3: "rldimi"}
        if xo in names:
            return Insn(names[xo], w, rS=rS, rA=rA, SH=sh, MB=mb, Rc=w & 1)
        xo4 = bits(w, 27, 30)
        if xo4 in (8, 9):
            return Insn("rldcl" if xo4 == 8 else "rldcr", w, rS=rS, rA=rA, rB=bits(w, 16, 20), MB=mb, Rc=w & 1)
        return None
    if op == 58:
        ds = sext(w & 0xFFFC, 16)
        names = {0: "ld", 1: "ldu", 2: "lwa"}
        n = names.get(w & 3)
        return Insn(n, w, rD=bits(w, 6, 10), rA=bits(w, 11, 15), SIMM=ds) if n else None
    if op == 62:
        names = {0: "std", 1: "stdu"}
        n = names.get(w & 3)
        return Insn(n, w, rD=bits(w, 6, 10), rA=bits(w, 11, 15), SIMM=sext(w & 0xFFFC, 16)) if n else None
    if op == 31:
        xo = bits(w, 21, 30)
        f = _x(w)
        if xo in X31_LV:
            return Insn(X31_LV[xo], w, vD=bits(w, 6, 10), rA=f["rA"], rB=f["rB"])
        n = X31.get(xo)
        if n is None:
            xo9 = bits(w, 22, 30)
            n = X31.get(xo9)
            if n not in X31_OE:
                if xo == 1014 or (xo & 0x3FF) == 1014:
                    return Insn("dcbz", w, rA=f["rA"], rB=f["rB"])
                return None
            f["OE"] = 1
        elif n in X31_OE:
            f["OE"] = 0
        if n in ("sradi",):
            sh = bits(w, 16, 20) | (bits(w, 30, 30) << 5)
            return Insn("sradi", w, rS=f["rD"], rA=f["rA"], SH=sh, Rc=w & 1)
        if n in ("cmp", "cmpl"):
            return Insn(n, w, crfD=bits(w, 6, 8), L=bits(w, 10, 10), rA=f["rA"], rB=f["rB"])
        if n in ("mfspr", "mtspr", "mftb"):
            spr = bits(w, 11, 15) | (bits(w, 16, 20) << 5)
            return Insn(n, w, rD=f["rD"], SPR=spr)
        if n == "mtcrf":
            return Insn(n, w, rS=f["rD"], CRM=bits(w, 12, 19))
        if n == "srawi":
            return Insn(n, w, rS=f["rD"], rA=f["rA"], SH=f["rB"], Rc=w & 1)
        if n in ("lvsl", "lvsr", "lvebx", "lvehx", "lvewx", "lvx", "lvxl", "stvebx", "stvehx", "stvewx",
                 "stvx", "stvxl"):
            return Insn(n, w, vD=f["rD"], rA=f["rA"], rB=f["rB"])
        if n in ("lfsx", "lfsux", "lfdx", "lfdux", "stfsx", "stfsux", "stfdx", "stfdux", "stfiwx"):
            return Insn(n, w, frD=f["rD"], rA=f["rA"], rB=f["rB"])
        if n in ("and", "andc", "or", "orc", "xor", "nor", "nand", "eqv", "slw", "srw", "sraw", "sld",
                 "srd", "srad", "cntlzw", "cntlzd", "extsb", "extsh", "extsw"):
            return Insn(n, w, rS=f["rD"], rA=f["rA"], rB=f["rB"], Rc=w & 1)
        if n in ("tw", "td"):
            return Insn(n, w, TO=f["rD"], rA=f["rA"], rB=f["rB"])
        if n == "mtmsrd" or n == "mtmsr":
            return Insn(n, w, rS=f["rD"], L=bits(w, 15, 15))
        return Insn(n, w, **f)
    if op == 59:
        xo = bits(w, 26, 30)
        n = X59.get(xo)
        if n is None:
            return None
        return Insn(n, w, frD=bits(w, 6, 10), frA=bits(w, 11, 15), frB=bits(w, 16, 20),
                    frC=bits(w, 21, 25), Rc=w & 1)
    if op == 63:
        xo5 = bits(w, 26, 30)
        if xo5 in X63_A and xo5 >= 18:
            return Insn(X63_A[xo5], w, frD=bits(w, 6, 10), frA=bits(w, 11, 15), frB=bits(w, 16, 20),
                        frC=bits(w, 21, 25), Rc=w & 1)
        xo = bits(w, 21, 30)
        n = X63_X.get(xo)
        if n is None:
            return None
        if n in ("fcmpu", "fcmpo"):
            return Insn(n, w, crfD=bits(w, 6, 8), frA=bits(w, 11, 15), frB=bits(w, 16, 20))
        if n == "mtfsf":
            return Insn(n, w, FM=bits(w, 7, 14), frB=bits(w, 16, 20), Rc=w & 1)
        if n == "mtfsfi":
            return Insn(n, w, crfD=bits(w, 6, 8), IMM=bits(w, 16, 19), Rc=w & 1)
        if n == "mcrfs":
            return Insn(n, w, crfD=bits(w, 6, 8), crfS=bits(w, 11, 13))
        if n in ("mtfsb0", "mtfsb1"):
            return Insn(n, w, crbD=bits(w, 6, 10), Rc=w & 1)
        return Insn(n, w, frD=bits(w, 6, 10), frA=bits(w, 11, 15), frB=bits(w, 16, 20), Rc=w & 1)
    if op == 4:
        low6 = w & 0x3F
        if w & 0x10 and not (32 <= low6 <= 47):
            # VX128_5: vsldoi128
            return Insn("vsldoi128", w, vD=_vd128(w), vA=_va128(w), vB=_vb128(w), SH=(w >> 6) & 0xF)
        if 32 <= low6 <= 47:
            n = VA4.get(low6)
            if n is None:
                return None
            if n == "vsldoi":
                return Insn(n, w, vD=bits(w, 6, 10), vA=bits(w, 11, 15), vB=bits(w, 16, 20), SH=bits(w, 22, 25))
            return Insn(n, w, vD=bits(w, 6, 10), vA=bits(w, 11, 15), vB=bits(w, 16, 20), vC=bits(w, 21, 25))
        if (w & 3) == 3:
            n = VX128_1.get(w & 0x7F3)
            if n is None:
                return None
            return Insn(n, w, vD=_vd128(w), rA=bits(w, 11, 15), rB=bits(w, 16, 20))
        xo = w & 0x7FF
        n = VX4.get(xo)
        vD, vA, vB = bits(w, 6, 10), bits(w, 11, 15), bits(w, 16, 20)
        if n is not None:
            if n in ("vspltb", "vsplth", "vspltw", "vcfux", "vcfsx", "vctuxs", "vctsxs"):
                return Insn(n, w, vD=vD, UIMM=vA, vB=vB)
            if n in ("vspltisb", "vspltish", "vspltisw"):
                return Insn(n, w, vD=vD, SIMM=sext(vA, 5))
            return Insn(n, w, vD=vD, vA=vA, vB=vB)
        n = VC4.get(w & 0x3FF)
        if n is not None:
            return Insn(n, w, vD=vD, vA=vA, vB=vB, Rc=(w >> 10) & 1)
        return None
    if op == 5:
        if (w & 0x210) == 0:
            return Insn("vperm128", w, vD=_vd128(w), vA=_va128(w), vB=_vb128(w), vC=(w >> 6) & 7)
        n = VX128_5.get(w & 0x3D0)
        if n is None:
            return None
        return Insn(n, w, vD=_vd128(w), vA=_va128(w), vB=_vb128(w))
    if op == 6:
        if (w & 0x630) == 0x210:
            perm = ((w >> 16) & 0x1F) | (((w >> 6) & 7) << 5)
            return Insn("vpermwi128", w, vD=_vd128(w), vB=_vb128(w), PERM=perm)
        if (w & 0x730) in (0x610, 0x710):
            n = "vpkd3d128" if (w & 0x730) == 0x610 else "vrlimi128"
            return Insn(n, w, vD=_vd128(w), vB=_vb128(w), IMM=(w >> 16) & 0x1F, z=(w >> 6) & 3)
        n = VX128_3.get(w & 0x7F0)
        if n is not None:
            imm = (w >> 16) & 0x1F
            if n == "vspltisw128":
                imm = sext(imm, 5)
            return Insn(n, w, vD=_vd128(w), vB=_vb128(w), IMM=imm)
        xo = w & 0x3D0
        n = VX128_6.get(xo)
        if n is None:
            return None
        f = dict(vD=_vd128(w), vA=_va128(w), vB=_vb128(w))
        if n in ("vupkhsb128", "vupklsb128") and f["vA"] == 0x60:
            # the halfword unpacks share this encoding and are told apart by vA = 0x60 (as in Xenia)
            n = n.replace("sb128", "sh128")
        if n.startswith("vcmp"):
            f["Rc"] = (w >> 6) & 1
        return Insn(n, w, **f)
    if op == 0 and w == 0:
        return None
    return None
