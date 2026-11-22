"""Read function boundaries from the Xbox 360 PE exception directory (.pdata).

Each RUNTIME_FUNCTION entry on Xenon is 8 bytes, big-endian:
  u32 BeginAddress
  u32 PrologLength:8 | FunctionLength:22 (in instructions) | ThirtyTwoBit:1 | ExceptionFlag:1
"""
import struct


def read_functions(image, info):
    base = info["base"]
    sec = next(s for s in info["sections"] if s["name"] == ".pdata")
    off = sec["address"] - base
    funcs = []
    for i in range(sec["size"] // 8):
        begin, packed = struct.unpack_from(">II", image, off + i * 8)
        if begin == 0:
            break
        length = ((packed >> 8) & 0x3FFFFF) * 4
        if length:
            funcs.append((begin, length))
    funcs.sort()
    return funcs
