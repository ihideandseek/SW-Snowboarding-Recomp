#!/usr/bin/env python3
"""Print a readable listing of guest functions: python tools/recomp/disasm.py build/xex 0x821D8200 [0x...]"""
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))
from analyze import Image, flow_extent  # noqa: E402
from pdata import read_functions  # noqa: E402

SPR = {1: "xer", 8: "lr", 9: "ctr", 256: "vrsave", 268: "tbl", 269: "tbu"}


def fmt(a, d, img):
    if d is None:
        return ".long 0x%08X" % img.u32(a)
    f = dict(d.f)
    n = d.name
    if n in ("b", "bc"):
        t = (f.get("LI", f.get("BD", 0)) + (0 if f.get("AA") else a)) & 0xFFFFFFFF
        extra = " -> %s" % img.thunks[t] if t in img.thunks else ""
        if n == "bc":
            return "bc%s BO=%d BI=%d(cr%d.%s), 0x%08X" % ("l" if f["LK"] else "", f["BO"], f["BI"], f["BI"] // 4,
                                                          ("lt", "gt", "eq", "so")[f["BI"] % 4], t)
        return "b%s 0x%08X%s" % ("l" if f["LK"] else "", t, extra)
    if n in ("mfspr", "mtspr"):
        return "%s r%d, %s" % (n, f["rD"], SPR.get(f["SPR"], f["SPR"]))
    parts = []
    for k, v in f.items():
        if k in ("Rc", "OE", "LK", "AA") and not v:
            continue
        if k.startswith("r") and len(k) == 2:
            parts.append("r%d" % v)
        elif k.startswith("fr"):
            parts.append("f%d" % v)
        elif k.startswith("v") and len(k) == 2:
            parts.append("v%d" % v)
        elif k in ("SIMM",):
            parts.append(str(v))
        elif k in ("UIMM",):
            parts.append("0x%X" % v)
        else:
            parts.append("%s=%s" % (k, v))
    return "%-10s %s" % (n, ", ".join(parts))


def main():
    xdir = sys.argv[1]
    info = json.load(open(os.path.join(xdir, "xex.json")))
    data = open(os.path.join(xdir, "image.bin"), "rb").read()
    img = Image(info, data)
    pd = dict(read_functions(data, info))
    for arg in sys.argv[2:]:
        if "-" in arg:  # explicit range: 0xSTART-0xEND
            start, end = (int(x, 16) for x in arg.split("-"))
        else:
            start = int(arg, 16)
            end = start + pd[start] if start in pd else flow_extent(img, start, start + 0x4000)
        print("; ---- sub_%08X (%d bytes)" % (start, end - start))
        for a in range(start, end, 4):
            print("  %08X  %08X  %s" % (a, img.u32(a), fmt(a, img.insn(a), img)))


if __name__ == "__main__":
    main()
