#!/usr/bin/env python3
"""Wrap the unpacked XEX image in a big-endian ELF64 PowerPC container so generic disassemblers
(Ghidra via REA) can load it at its real addresses with function symbols taken from .pdata.

Usage: python tools/image_to_elf.py build/xex build/xex/default.elf
"""
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pdata import read_functions  # noqa: E402


def main():
    xdir, out = sys.argv[1], sys.argv[2]
    info = json.load(open(os.path.join(xdir, "xex.json")))
    image = open(os.path.join(xdir, "image.bin"), "rb").read()
    base = info["base"]
    secs = [s for s in info["sections"] if s["size"]]
    funcs = read_functions(image, info)

    # import thunks become named symbols as well
    syms = [(f"sub_{a:08X}", a, size, True) for a, size in funcs]
    for lib in info["imports"]:
        for e in lib["imports"]:
            if "thunk" in e:
                syms.append((e["name"], e["thunk"], 16, True))
            if "variable" in e:
                syms.append(("__imp_" + e["name"], e["variable"], 4, False))
    syms.append(("xex_entry", info["entry_point"], 0, True))

    names = [".shstrtab", ".symtab", ".strtab"] + [s["name"] for s in secs]
    shstr = b"\0" + b"".join(n.encode() + b"\0" for n in names)
    shoff = {n: shstr.index(b"\0" + n.encode() + b"\0") + 1 for n in names}

    strtab = bytearray(b"\0")
    symtab = bytearray(24)  # null symbol
    sec_index = {}
    for i, s in enumerate(secs):
        sec_index[s["name"]] = 4 + i

    def owning(addr):
        for s in secs:
            if s["address"] <= addr < s["address"] + s["size"]:
                return sec_index[s["name"]]
        return 0xFFF1

    for name, addr, size, is_func in syms:
        off = len(strtab)
        strtab += name.encode() + b"\0"
        info_b = (1 << 4) | (2 if is_func else 1)  # GLOBAL, FUNC/OBJECT
        symtab += struct.pack(">IBBHQQ", off, info_b, 0, owning(addr), addr, size)

    ehsize, phentsize, shentsize = 64, 56, 64
    phnum = len(secs)
    data_off = ehsize + phnum * phentsize
    data_off = (data_off + 0xFFF) & ~0xFFF
    blobs = []
    pos = data_off
    seg_offsets = []
    for s in secs:
        rel = s["address"] - base
        blob = image[rel:rel + s["size"]]
        seg_offsets.append(pos)
        blobs.append(blob)
        pos += len(blob)
        pos = (pos + 0xF) & ~0xF
    extra = [shstr, bytes(symtab), bytes(strtab)]
    extra_off = []
    for b in extra:
        extra_off.append(pos)
        pos += len(b)
        pos = (pos + 7) & ~7
    sh_off = pos
    shnum = 4 + len(secs)

    out_b = bytearray(pos + shnum * shentsize)
    struct.pack_into(">4sBBBBB7xHHIQQQIHHHHHH", out_b, 0, b"\x7fELF", 2, 2, 1, 0, 0,
                     2, 21, 1, info["entry_point"], ehsize, sh_off, 0, ehsize, phentsize, phnum,
                     shentsize, shnum, 1)
    for i, s in enumerate(secs):
        flags = (1 if s["code"] else 0) | 4 | (0 if s["code"] or s["name"] in (".rdata", ".pdata") else 2)
        struct.pack_into(">IIQQQQQQ", out_b, ehsize + i * phentsize, 1, flags, seg_offsets[i],
                         s["address"], s["address"], len(blobs[i]), s["size"], 0x1000)
        out_b[seg_offsets[i]:seg_offsets[i] + len(blobs[i])] = blobs[i]
    for b, o in zip(extra, extra_off):
        out_b[o:o + len(b)] = b

    def sh(i, name, typ, flags, addr, off, size, link=0, info_=0, align=1, entsize=0):
        struct.pack_into(">IIQQQQIIQQ", out_b, sh_off + i * shentsize, name, typ, flags, addr, off, size,
                         link, info_, align, entsize)

    sh(1, shoff[".shstrtab"], 3, 0, 0, extra_off[0], len(shstr))
    sh(2, shoff[".symtab"], 2, 0, 0, extra_off[1], len(symtab), link=3, info_=1, align=8, entsize=24)
    sh(3, shoff[".strtab"], 3, 0, 0, extra_off[2], len(strtab))
    for i, s in enumerate(secs):
        flags = 2 | (4 if s["code"] else 0) | (0 if s["code"] or s["name"] in (".rdata", ".pdata") else 1)
        sh(4 + i, shoff[s["name"]], 1, flags, s["address"], seg_offsets[i], len(blobs[i]), align=4)
    open(out, "wb").write(out_b)
    print(f"wrote {out}: {len(secs)} sections, {len(syms)} symbols ({len(funcs)} functions from .pdata)")


if __name__ == "__main__":
    main()
