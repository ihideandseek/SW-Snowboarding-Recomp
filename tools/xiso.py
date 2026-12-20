#!/usr/bin/env python3
"""xiso.py - list or extract an Xbox 360 game disc image (XGD2/XGD3 .iso, XDVDFS). Standard library only.

    python xiso.py <image.iso>              list the files
    python xiso.py <image.iso> <dest dir>   extract everything into <dest dir> (created; must not hold files yet)

Reads your own disc image. Nothing is downloaded and nothing is decrypted: the files come out exactly as they
are on the disc.
"""
import os
import struct
import sys

MAGIC = b'MICROSOFT*XBOX*MEDIA'
PARTITIONS = (0xFD90000, 0x2080000, 0x18300000, 0)   # XGD2, XGD3, XGD1, plain XDVDFS
SECTOR = 2048


def open_image(path):
    f = open(path, 'rb')
    for base in PARTITIONS:
        f.seek(base + 0x10000)
        if f.read(len(MAGIC)) == MAGIC:
            return f, base
    sys.exit('xiso: %s is not an Xbox / Xbox 360 game disc image (no XDVDFS volume found)' % path)


def read_dir(f, base, sector, size, prefix, out, depth=0):
    if size == 0 or depth > 32:
        return
    f.seek(base + sector * SECTOR)
    table = f.read(size)
    stack, seen = [0], set()
    while stack:
        off = stack.pop()
        pos = off * 4
        if off in seen or pos + 14 > len(table):
            continue
        seen.add(off)
        left, right, start, length, attr, name_len = struct.unpack_from('<HHIIBB', table, pos)
        if left == 0xFFFF:
            continue
        name = table[pos + 14:pos + 14 + name_len].decode('latin-1')
        if not name or '/' in name or '\\' in name or ':' in name or name in ('.', '..'):
            sys.exit('xiso: bad file name in the image')
        if left:
            stack.append(left)
        if right:
            stack.append(right)
        if attr & 0x10:
            out.append((prefix + name, start, 0, True))
            read_dir(f, base, start, length, prefix + name + '/', out, depth + 1)
        else:
            out.append((prefix + name, start, length, False))


def listing(path):
    f, base = open_image(path)
    f.seek(base + 0x10000 + 0x14)
    root_sector, root_size = struct.unpack('<II', f.read(8))
    out = []
    read_dir(f, base, root_sector, root_size, '', out)
    out.sort(key=lambda e: e[0].lower())
    return f, base, out


def main(argv):
    if len(argv) not in (2, 3):
        sys.exit(__doc__)
    f, base, entries = listing(argv[1])
    files = [e for e in entries if not e[3]]
    total = sum(e[2] for e in files)
    if len(argv) == 2:
        for name, _, length, is_dir in entries:
            print('%14s  %s' % ('<dir>' if is_dir else length, name))
        print('%d files, %d bytes, game partition at 0x%X' % (len(files), total, base))
        return
    dest = os.path.abspath(argv[2])
    os.makedirs(dest, exist_ok=True)
    done = 0
    last = -1
    for name, start, length, is_dir in entries:
        target = os.path.join(dest, *name.split('/'))
        if is_dir:
            os.makedirs(target, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(target), exist_ok=True)
        f.seek(base + start * SECTOR)
        left = length
        with open(target, 'wb') as o:
            while left:
                chunk = f.read(min(left, 1 << 24))
                if not chunk:
                    sys.exit('xiso: the image ends inside %s (incomplete image?)' % name)
                o.write(chunk)
                left -= len(chunk)
                done += len(chunk)
                pct = int(done * 100 / total) if total else 100
                if pct // 5 != last:
                    last = pct // 5
                    print('extracting: %d%%' % pct, flush=True)
    print('extracted %d files, %d bytes -> %s' % (len(files), total, dest))


if __name__ == '__main__':
    main(sys.argv)
