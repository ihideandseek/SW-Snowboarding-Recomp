#!/usr/bin/env python3
"""Draw the project icon (snowy mountain on a blue disc) and write a multi-size .ico. No dependencies.

Usage: python tools/make_icon.py res/swsbr.ico
"""
import math
import struct
import sys
import zlib


def render(size):
    ss = 4
    n = size * ss
    px = [[(0, 0, 0, 0)] * size for _ in range(size)]
    acc = [[[0.0, 0.0, 0.0, 0.0] for _ in range(size)] for _ in range(size)]
    c = n / 2
    r = n * 0.47
    for y in range(n):
        for x in range(n):
            dx, dy = x + 0.5 - c, y + 0.5 - c
            d = math.hypot(dx, dy)
            if d > r:
                continue
            t = (y / n)
            # sky gradient
            col = (int(20 + 40 * t), int(90 + 70 * t), int(200 + 40 * t))
            fx, fy = (x + 0.5) / n, (y + 0.5) / n
            # back mountain
            if fy > 0.62 - 0.30 * max(0.0, 1 - abs(fx - 0.68) / 0.32):
                col = (70, 110, 170)
            # front mountain with snow cap
            peak = 0.30 + 0.75 * abs(fx - 0.40)
            if fy > peak:
                col = (240, 246, 255) if fy < peak + 0.16 - 0.25 * abs(fx - 0.40) else (36, 64, 120)
            # snow ground + board stripe
            if fy > 0.80:
                col = (235, 242, 252)
            if 0.84 < fy < 0.875 and 0.22 < fx < 0.78:
                col = (255, 140, 40)
            # rim
            if d > r - n * 0.035:
                col = (255, 255, 255)
            a = acc[y // ss][x // ss]
            a[0] += col[0]
            a[1] += col[1]
            a[2] += col[2]
            a[3] += 255
    k = ss * ss
    for y in range(size):
        for x in range(size):
            a = acc[y][x]
            if a[3]:
                px[y][x] = (int(a[0] / (a[3] / 255)), int(a[1] / (a[3] / 255)), int(a[2] / (a[3] / 255)), int(a[3] / k))
    return px


def png(px):
    size = len(px)
    raw = b"".join(b"\0" + bytes(v for p in row for v in p) for row in px)
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def main():
    out = sys.argv[1]
    sizes = [256, 64, 48, 32, 16]
    images = [png(render(s)) for s in sizes]
    header = struct.pack("<HHH", 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    entries = b""
    for s, img in zip(sizes, images):
        entries += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(img), offset)
        offset += len(img)
    with open(out, "wb") as f:
        f.write(header + entries + b"".join(images))
    print("wrote", out)


if __name__ == "__main__":
    main()
