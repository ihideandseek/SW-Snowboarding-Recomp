#!/usr/bin/env python3
"""Extract the XDVDFS game partition from an Xbox 360 disc image (XGD1/XGD2/XGD3 or plain XISO).

Usage: python tools/xiso_extract.py <image.iso> <output_dir> [--list]
"""
import os
import struct
import sys

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
# Known game-partition offsets for redump-style images, plus 0 for trimmed XISOs.
PARTITION_OFFSETS = [0x0, 0xFD90000, 0x2080000, 0x18300000]


def find_partition(f):
    for base in PARTITION_OFFSETS:
        f.seek(base + 32 * SECTOR)
        if f.read(len(MAGIC)) == MAGIC:
            return base
    raise SystemExit("XDVDFS volume descriptor not found")


def walk(f, base, sector, size, prefix, out):
    """Iterate a directory's entry tree (stored as a binary tree inside the directory table)."""
    if size == 0:
        return
    f.seek(base + sector * SECTOR)
    table = f.read(size)
    stack = [0]
    seen = set()
    while stack:
        off = stack.pop()
        if off in seen or off + 14 > len(table):
            continue
        seen.add(off)
        left, right, start, length, attr, nlen = struct.unpack_from("<HHIIBB", table, off)
        if left == 0xFFFF and right == 0xFFFF and start == 0xFFFFFFFF:
            continue  # padding
        name = table[off + 14 : off + 14 + nlen].decode("latin-1")
        path = prefix + "/" + name if prefix else name
        if attr & 0x10:
            out.append((path, None, None))
            walk(f, base, start, length, path, out)
        else:
            out.append((path, start, length))
        if left not in (0, 0xFFFF):
            stack.append(left * 4)
        if right not in (0, 0xFFFF):
            stack.append(right * 4)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    image, outdir = sys.argv[1], sys.argv[2]
    list_only = "--list" in sys.argv
    with open(image, "rb") as f:
        base = find_partition(f)
        f.seek(base + 32 * SECTOR + 20)
        root_sector, root_size = struct.unpack("<II", f.read(8))
        print(f"partition base 0x{base:X}, root sector {root_sector}, root size {root_size}")
        entries = []
        walk(f, base, root_sector, root_size, "", entries)
        entries.sort()
        total = 0
        for path, start, length in entries:
            if start is None:
                if not list_only:
                    os.makedirs(os.path.join(outdir, path), exist_ok=True)
                continue
            total += length
            if list_only:
                print(f"{length:>12}  {path}")
                continue
            dst = os.path.join(outdir, path)
            os.makedirs(os.path.dirname(dst) or outdir, exist_ok=True)
            if os.path.exists(dst) and os.path.getsize(dst) == length:
                continue
            f.seek(base + start * SECTOR)
            remaining = length
            with open(dst, "wb") as o:
                while remaining:
                    chunk = f.read(min(remaining, 8 << 20))
                    if not chunk:
                        raise SystemExit(f"truncated image while reading {path}")
                    o.write(chunk)
                    remaining -= len(chunk)
        files = sum(1 for e in entries if e[1] is not None)
        print(f"{files} files, {total / (1 << 20):.1f} MiB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
