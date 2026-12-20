#!/usr/bin/env python3
"""check_build.py - does another disc's default.xex carry the same program as the supported one?

    pip install cryptography capstone
    python tools/check_build.py <path\\to\\default.xex>

Decrypts the XEX (retail AES key, basic compression, as Xenia/ReXGlue do), then checks every guest code address this
repo depends on (app/sws_manifest.toml functions and switch table, setjmp/longjmp, the sub_/0x82xxxxxx addresses in
app/src) against the image. Used to add the Target Limited Edition disc: all addresses matched.
"""
import os, re, struct, sys, time
import capstone
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

RETAIL = bytes.fromhex('20B185A59D28FDC340583FBB0896BF91')
BASE = 0x82000000
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def unxex(d):
    _, _, pe_off, _, sec_off, n = struct.unpack('>4sIIIII', d[:24])
    hdr = {struct.unpack('>I', d[24+i*8:28+i*8])[0]: struct.unpack('>I', d[28+i*8:32+i*8])[0] for i in range(n)}
    ffi = hdr[0x3FF]
    flen, enc, comp = struct.unpack('>IHH', d[ffi:ffi+8])
    if enc != 1 or comp != 1:
        sys.exit('check_build: only AES-encrypted, basic-compressed XEX files are handled (enc %d comp %d)' % (enc, comp))
    dec = Cipher(algorithms.AES(RETAIL), modes.ECB()).decryptor()
    key = dec.update(d[sec_off+0x150:sec_off+0x160]) + dec.finalize()
    data = d[pe_off:]
    plain = Cipher(algorithms.AES(key), modes.CBC(b'\0'*16)).decryptor().update(data[:len(data)//16*16])
    out, p = bytearray(), 0
    for i in range((flen-8)//8):
        ds, zs = struct.unpack('>II', d[ffi+8+i*8:ffi+16+i*8])
        out += plain[p:p+ds] + b'\0'*zs
        p += ds
    ver = hdr.get(0x40006)
    info = struct.unpack('>IIII', d[ver:ver+16]) if ver else None
    return bytes(out), info


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    img, info = unxex(open(sys.argv[1], 'rb').read())
    if img[:2] != b'MZ':
        sys.exit('check_build: decryption did not produce a PE image')
    pe = struct.unpack('<I', img[0x3C:0x40])[0]
    print('media %08X  version %08X  title %08X' % (info[0], info[1], info[3]) if info else 'no execution id')
    print('PE timestamp', time.strftime('%Y-%m-%d %H:%M:%S', time.gmtime(struct.unpack('<I', img[pe+8:pe+12])[0])),
          '(supported program: 2008-10-21 16:01:14)')
    ns, oh = struct.unpack('<H', img[pe+6:pe+8])[0], struct.unpack('<H', img[pe+20:pe+22])[0]
    secs = {}
    for i in range(ns):
        name, vs, va = struct.unpack('<8sII', img[pe+24+oh+i*40:pe+24+oh+i*40+16])
        secs[name.rstrip(b'\0').decode()] = (BASE+va, vs)
    t0, tl = secs['.text']
    p0, pl = secs['.pdata']
    pd = img[p0-BASE:p0-BASE+pl]
    starts = {struct.unpack('>I', pd[i:i+4])[0] for i in range(0, len(pd), 8)}
    md = capstone.Cs(capstone.CS_ARCH_PPC, capstone.CS_MODE_32 | capstone.CS_MODE_BIG_ENDIAN)
    w = lambda a: struct.unpack('>I', img[a-BASE:a-BASE+4])[0]

    # every 32-bit value in the data sections that points into .text (vtables, function-pointer tables)
    ptrs = set()
    for name, (s0, sl) in secs.items():
        if name in ('.rdata', '.data'):
            blob = img[s0-BASE:s0-BASE+sl]
            ptrs.update(v for (v,) in struct.iter_unpack('>I', blob[:len(blob)//4*4]) if t0 <= v < t0+tl)

    def func_start(a):
        if not (t0 <= a < t0+tl) or a % 4:
            return False
        first = next(md.disasm(img[a-BASE:a-BASE+4], a), None)
        prev = w(a-4)
        after_jump = prev in (0x4E800020, 0x4E800420, 0) or (prev >> 26 == 18 and prev & 3 == 0)   # blr, bctr, pad, b
        return a in starts or a in ptrs or (first and first.mnemonic == 'mflr') or after_jump

    man = open(os.path.join(REPO, 'app', 'sws_manifest.toml')).read()
    addrs = {int(x, 16) for x in re.findall(r'"0x([0-9A-Fa-f]{8})" = \{\}', man)}
    for k in ('setjmp_address', 'longjmp_address'):
        m = re.search(k + r'\s*=\s*0x([0-9A-Fa-f]+)', man)
        if m:
            addrs.add(int(m.group(1), 16))
    src = ''
    for root, _, files in os.walk(os.path.join(REPO, 'app', 'src')):
        for f in files:
            src += open(os.path.join(root, f), errors='replace').read()
    addrs |= {int(x, 16) for x in re.findall(r'sub_(8[23][0-9A-Fa-f]{6})', src)}
    addrs |= {int(x, 16) for x in re.findall(r'0x(8[2][0-9A-Fa-f]{6})', src) if t0 <= int(x, 16) < t0+tl}
    bad = sorted(a for a in addrs if not func_start(a))
    print('code addresses checked: %d, not a function start: %d' % (len(addrs), len(bad)))
    for a in bad:
        print('  0x%08X' % a)
    ok = not bad
    for m in re.finditer(r'address = 0x([0-9A-Fa-f]+)\s*\nregister = \d+\s*\nlabels = \[([^\]]*)\]', man):
        bctr = int(m.group(1), 16)
        labels = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]+)', m.group(2))]
        table = [w(bctr+4+i*4) for i in range(len(labels))]
        same = w(bctr) == 0x4E800420 and table == labels
        ok &= same
        print('switch table at 0x%08X: %s' % (bctr, 'matches' if same else 'DIFFERENT'))
    print('RESULT:', 'same program layout, the repo should work as is' if ok else 'addresses moved, a port is needed')


if __name__ == '__main__':
    main()
