"""Small pure-Python AES-128 (ECB/CBC decrypt) used to unwrap retail XEX2 payloads.

Uses the Windows CNG provider through ctypes when available (fast); otherwise falls back to a
table-driven pure-Python implementation.
"""
import sys

# --- pure python implementation -------------------------------------------------------------
_SBOX = [0] * 256
_INV = [0] * 256


def _init_sbox():
    p = q = 1
    while True:
        p = p ^ ((p << 1) & 0xFF) ^ (0x1B if p & 0x80 else 0)
        q ^= q << 1
        q ^= q << 2
        q ^= q << 4
        q &= 0xFF
        if q & 0x80:
            q ^= 0x09
        x = q ^ (((q << 1) | (q >> 7)) & 0xFF) ^ (((q << 2) | (q >> 6)) & 0xFF) \
            ^ (((q << 3) | (q >> 5)) & 0xFF) ^ (((q << 4) | (q >> 4)) & 0xFF) ^ 0x63
        _SBOX[p] = x
        if p == 1:
            break
    _SBOX[0] = 0x63
    for i, v in enumerate(_SBOX):
        _INV[v] = i


_init_sbox()


def _xt(a):
    return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else a << 1


def _mul(a, b):
    r = 0
    while b:
        if b & 1:
            r ^= a
        a = _xt(a)
        b >>= 1
    return r


# Inverse T tables (state byte -> 32-bit column contribution)
_TD = [[0] * 256 for _ in range(4)]
for _i in range(256):
    _s = _INV[_i]
    _w = (_mul(_s, 14) << 24) | (_mul(_s, 9) << 16) | (_mul(_s, 13) << 8) | _mul(_s, 11)
    for _r in range(4):
        _TD[_r][_i] = ((_w >> (8 * _r)) | (_w << (32 - 8 * _r))) & 0xFFFFFFFF


def _expand(key):
    w = [int.from_bytes(key[i:i + 4], "big") for i in range(0, 16, 4)]
    rcon = 1
    for i in range(4, 44):
        t = w[i - 1]
        if i % 4 == 0:
            t = ((t << 8) | (t >> 24)) & 0xFFFFFFFF
            t = (_SBOX[t >> 24] << 24) | (_SBOX[(t >> 16) & 0xFF] << 16) | (_SBOX[(t >> 8) & 0xFF] << 8) | _SBOX[t & 0xFF]
            t ^= rcon << 24
            rcon = _xt(rcon)
        w.append(w[i - 4] ^ t)
    return w


def _inv_mix_word(x):
    b = [(x >> 24) & 0xFF, (x >> 16) & 0xFF, (x >> 8) & 0xFF, x & 0xFF]
    return _TD[0][_SBOX[b[0]]] ^ _TD[1][_SBOX[b[1]]] ^ _TD[2][_SBOX[b[2]]] ^ _TD[3][_SBOX[b[3]]]


class _PyAES:
    def __init__(self, key):
        w = _expand(key)
        rk = [w[i * 4:(i + 1) * 4] for i in range(11)]
        dk = [rk[10]] + [[_inv_mix_word(x) for x in rk[r]] for r in range(9, 0, -1)] + [rk[0]]
        self.dk = dk

    def decrypt_block(self, blk):
        dk = self.dk
        T0, T1, T2, T3 = _TD
        s0 = int.from_bytes(blk[0:4], "big") ^ dk[0][0]
        s1 = int.from_bytes(blk[4:8], "big") ^ dk[0][1]
        s2 = int.from_bytes(blk[8:12], "big") ^ dk[0][2]
        s3 = int.from_bytes(blk[12:16], "big") ^ dk[0][3]
        for r in range(1, 10):
            k = dk[r]
            t0 = T0[s0 >> 24] ^ T1[(s3 >> 16) & 0xFF] ^ T2[(s2 >> 8) & 0xFF] ^ T3[s1 & 0xFF] ^ k[0]
            t1 = T0[s1 >> 24] ^ T1[(s0 >> 16) & 0xFF] ^ T2[(s3 >> 8) & 0xFF] ^ T3[s2 & 0xFF] ^ k[1]
            t2 = T0[s2 >> 24] ^ T1[(s1 >> 16) & 0xFF] ^ T2[(s0 >> 8) & 0xFF] ^ T3[s3 & 0xFF] ^ k[2]
            t3 = T0[s3 >> 24] ^ T1[(s2 >> 16) & 0xFF] ^ T2[(s1 >> 8) & 0xFF] ^ T3[s0 & 0xFF] ^ k[3]
            s0, s1, s2, s3 = t0, t1, t2, t3
        k = dk[10]
        I = _INV
        out = bytearray(16)
        for j, (a, b, c, d) in enumerate(((s0, s3, s2, s1), (s1, s0, s3, s2), (s2, s1, s0, s3), (s3, s2, s1, s0))):
            v = ((I[a >> 24] << 24) | (I[(b >> 16) & 0xFF] << 16) | (I[(c >> 8) & 0xFF] << 8) | I[d & 0xFF]) ^ k[j]
            out[j * 4:j * 4 + 4] = v.to_bytes(4, "big")
        return bytes(out)

    def cbc_decrypt(self, data, iv):
        out = bytearray(len(data))
        prev = iv
        for i in range(0, len(data) - len(data) % 16, 16):
            blk = data[i:i + 16]
            p = self.decrypt_block(blk)
            out[i:i + 16] = bytes(x ^ y for x, y in zip(p, prev))
            prev = blk
        out[len(data) - len(data) % 16:] = data[len(data) - len(data) % 16:]
        return bytes(out)


# --- Windows CNG fast path ----------------------------------------------------------------------
def _cng_cbc_decrypt(key, data, iv):
    import ctypes
    from ctypes import wintypes
    bcrypt = ctypes.WinDLL("bcrypt")
    halg = ctypes.c_void_p()
    if bcrypt.BCryptOpenAlgorithmProvider(ctypes.byref(halg), "AES", None, 0):
        raise OSError("BCryptOpenAlgorithmProvider failed")
    try:
        mode = "ChainingModeCBC" + "\0"
        buf = ctypes.create_unicode_buffer(mode)
        if bcrypt.BCryptSetProperty(halg, "ChainingMode", buf, len(mode) * 2, 0):
            raise OSError("BCryptSetProperty failed")
        hkey = ctypes.c_void_p()
        kbuf = ctypes.create_string_buffer(bytes(key), 16)
        if bcrypt.BCryptGenerateSymmetricKey(halg, ctypes.byref(hkey), None, 0, kbuf, 16, 0):
            raise OSError("BCryptGenerateSymmetricKey failed")
        try:
            n = len(data) - len(data) % 16
            src = ctypes.create_string_buffer(bytes(data[:n]), n)
            dst = ctypes.create_string_buffer(n)
            ivb = ctypes.create_string_buffer(bytes(iv), 16)
            got = wintypes.ULONG()
            if bcrypt.BCryptDecrypt(hkey, src, n, None, ivb, 16, dst, n, ctypes.byref(got), 0):
                raise OSError("BCryptDecrypt failed")
            return dst.raw[:got.value] + bytes(data[n:])
        finally:
            bcrypt.BCryptDestroyKey(hkey)
    finally:
        bcrypt.BCryptCloseAlgorithmProvider(halg, 0)


def cbc_decrypt(key, data, iv=b"\0" * 16):
    if sys.platform == "win32":
        try:
            return _cng_cbc_decrypt(key, data, iv)
        except OSError:
            pass
    return _PyAES(key).cbc_decrypt(data, iv)


def ecb_decrypt_block(key, block):
    return _PyAES(key).decrypt_block(block)


if __name__ == "__main__":
    # FIPS-197 C.1 test vector
    k = bytes(range(16))
    ct = bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a")
    assert ecb_decrypt_block(k, ct) == bytes.fromhex("00112233445566778899aabbccddeeff")
    assert _PyAES(k).cbc_decrypt(ct, b"\0" * 16) == cbc_decrypt(k, ct)
    print("aes ok")
