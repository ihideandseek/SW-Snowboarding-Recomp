#!/usr/bin/env python3
"""Unpack an Xbox 360 XEX2 executable into its loaded memory image plus a JSON description.

Usage: python tools/xex_extract.py game/default.xex build/xex
Writes  <out>/image.bin    raw image as mapped at the load address (big-endian PowerPC PE)
        <out>/xex.json     entry point, base, sections, TLS, imports (with resolved names)
"""
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aes128  # noqa: E402
from xbox_exports import export_name  # noqa: E402

RETAIL_KEY = bytes.fromhex("20B185A59D28FDC340583FBB0896BF91")
DEVKIT_KEY = bytes(16)

H_RESOURCE_INFO = 0x000002FF
H_FILE_FORMAT = 0x000003FF
H_ENTRY_POINT = 0x00010100
H_IMAGE_BASE = 0x00010201
H_IMPORT_LIBRARIES = 0x000103FF
H_TLS_INFO = 0x00020104
H_DEFAULT_STACK = 0x00020200
H_DEFAULT_HEAP = 0x00020401
H_EXECUTION_INFO = 0x00040006
H_IMPORT_LIBRARIES_ALT = 0x000183FF
H_ORIGINAL_PE_NAME = 0x000183FF


def be32(b, o):
    return struct.unpack_from(">I", b, o)[0]


def be16(b, o):
    return struct.unpack_from(">H", b, o)[0]


def parse_headers(x):
    if x[:4] != b"XEX2":
        raise SystemExit("not an XEX2 file")
    hdr = {"module_flags": be32(x, 4), "pe_offset": be32(x, 8), "security_offset": be32(x, 0x10)}
    opt = {}
    for i in range(be32(x, 0x14)):
        k, v = struct.unpack_from(">II", x, 0x18 + i * 8)
        opt[k] = v
    hdr["opt"] = opt
    return hdr


def opt_data(x, opt, key):
    """Return (inline value) for size class 0/1, else the pointed-to bytes."""
    if key not in opt:
        return None
    v = opt[key]
    size_class = key & 0xFF
    if size_class in (0x00, 0x01):
        return v
    if size_class == 0xFF:
        return x[v:v + be32(x, v)]
    return x[v:v + size_class * 4]


def decrypt_payload(x, hdr):
    ff = opt_data(x, hdr["opt"], H_FILE_FORMAT)
    enc_type, comp_type = be16(ff, 4), be16(ff, 6)
    payload = x[hdr["pe_offset"]:]
    sec = hdr["security_offset"]
    image_size = be32(x, sec + 4)
    if enc_type == 1:
        enc_key = x[sec + 0x150:sec + 0x160]
        for name, master in (("retail", RETAIL_KEY), ("devkit", DEVKIT_KEY)):
            session = aes128.ecb_decrypt_block(master, enc_key)
            plain = aes128.cbc_decrypt(session, payload)
            # basic-compressed images start with an MZ header; LZX images start with a block header
            if comp_type != 1 or plain[:2] == b"MZ":
                print(f"payload decrypted with {name} key")
                payload = plain
                break
        else:
            raise SystemExit("could not decrypt payload with known keys")
    if comp_type == 0:
        image = payload[:image_size]
    elif comp_type == 1:
        image = bytearray()
        pos = 0
        for off in range(8, len(ff), 8):
            data_size, zero_size = struct.unpack_from(">II", ff, off)
            image += payload[pos:pos + data_size]
            image += bytes(zero_size)
            pos += data_size
        image = bytes(image)
    elif comp_type == 2:
        from lzx import lzx_decompress_xex  # only needed for LZX-compressed titles
        image = lzx_decompress_xex(ff, payload, image_size)
    else:
        raise SystemExit(f"unsupported compression type {comp_type}")
    if len(image) < image_size:
        image += bytes(image_size - len(image))
    return image, enc_type, comp_type


def parse_pe(image, base):
    if image[:2] != b"MZ":
        raise SystemExit("decrypted image has no MZ header")
    pe = struct.unpack_from("<I", image, 0x3C)[0]
    machine, nsec = struct.unpack_from("<HH", image, pe + 4)
    opt_size = struct.unpack_from("<H", image, pe + 20)[0]
    sec_tab = pe + 24 + opt_size
    sections = []
    for i in range(nsec):
        o = sec_tab + i * 40
        name = image[o:o + 8].rstrip(b"\0").decode("latin-1")
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", image, o + 8)
        flags = struct.unpack_from("<I", image, o + 36)[0]
        sections.append({"name": name, "address": base + va, "size": vsize, "flags": flags,
                         "code": bool(flags & 0x20000000)})
    return machine, sections


def parse_imports(x, hdr, image, base):
    blob = opt_data(x, hdr["opt"], H_IMPORT_LIBRARIES)
    if blob is None:
        return []
    str_size, count = be32(blob, 4), be32(blob, 8)
    names = [s.decode() for s in blob[12:12 + str_size].split(b"\0") if s]
    pos = 12 + str_size
    libs = []
    for _ in range(count):
        size = be32(blob, pos)
        version = be32(blob, pos + 0x1C)
        name_index, rec_count = be16(blob, pos + 0x24), be16(blob, pos + 0x26)
        records = [be32(blob, pos + 0x28 + i * 4) for i in range(rec_count)]
        libname = names[name_index]
        imports = {}
        for addr in records:
            value = be32(image, addr - base)
            kind, ordinal = value >> 24, value & 0xFFFF
            entry = imports.setdefault(ordinal, {"ordinal": ordinal, "name": export_name(libname, ordinal)})
            if kind == 0:
                entry["variable"] = addr
            else:
                entry["thunk"] = addr
        libs.append({"name": libname, "version": "%d.%d.%d.%d" % (version >> 28, (version >> 24) & 0xF,
                                                                  (version >> 8) & 0xFFFF, version & 0xFF),
                     "imports": sorted(imports.values(), key=lambda e: e["ordinal"])})
        pos += size
    return libs


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    x = open(src, "rb").read()
    hdr = parse_headers(x)
    opt = hdr["opt"]
    base = opt_data(x, opt, H_IMAGE_BASE) or be32(x, hdr["security_offset"] + 0x110)
    entry = opt_data(x, opt, H_ENTRY_POINT)
    image, enc, comp = decrypt_payload(x, hdr)
    machine, sections = parse_pe(image, base)
    libs = parse_imports(x, hdr, image, base)
    tls = opt_data(x, opt, H_TLS_INFO)
    exe = opt_data(x, opt, H_EXECUTION_INFO)
    info = {
        "source": os.path.basename(src),
        "module_flags": hdr["module_flags"],
        "encryption": enc,
        "compression": comp,
        "machine": machine,
        "base": base,
        "image_size": len(image),
        "entry_point": entry,
        "default_stack_size": opt.get(H_DEFAULT_STACK),
        "tls": None if tls is None else dict(zip(("slot_count", "raw_data_address", "data_size", "raw_data_size"),
                                                  struct.unpack(">IIII", tls))),
        "execution": None if exe is None else {
            "media_id": "%08X" % be32(exe, 0), "version": be32(exe, 4), "base_version": be32(exe, 8),
            "title_id": "%08X" % be32(exe, 12), "platform": exe[16], "executable_type": exe[17],
            "disc_number": exe[18], "disc_count": exe[19]},
        "sections": sections,
        "imports": libs,
    }
    open(os.path.join(out, "image.bin"), "wb").write(image)
    with open(os.path.join(out, "xex.json"), "w") as f:
        json.dump(info, f, indent=1)
    print(f"base 0x{base:08X} entry 0x{entry:08X} size 0x{len(image):X} machine 0x{machine:X}")
    for s in sections:
        print(f"  {s['name']:<8} 0x{s['address']:08X} 0x{s['size']:08X} {'code' if s['code'] else ''}")
    for lib in libs:
        unnamed = sum(1 for e in lib["imports"] if e["name"].startswith("__imp_"))
        print(f"  import {lib['name']} {lib['version']}: {len(lib['imports'])} ({unnamed} unnamed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
