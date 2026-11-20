#include "xex_loader.h"
#include "memory.h"
#include "log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <cstdio>

#pragma comment(lib, "bcrypt.lib")

namespace {

uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint16_t be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

const uint8_t kRetailKey[16] = {0x20, 0xB1, 0x85, 0xA5, 0x9D, 0x28, 0xFD, 0xC3, 0x40, 0x58, 0x3F, 0xBB, 0x08, 0x96, 0xBF, 0x91};
const uint8_t kDevkitKey[16] = {};

bool aes128(const uint8_t key[16], bool cbc, uint8_t* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE hkey = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0) {
        const wchar_t* mode = cbc ? BCRYPT_CHAIN_MODE_CBC : BCRYPT_CHAIN_MODE_ECB;
        BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)mode, ULONG((wcslen(mode) + 1) * 2), 0);
        if (BCryptGenerateSymmetricKey(alg, &hkey, nullptr, 0, (PUCHAR)key, 16, 0) == 0) {
            uint8_t iv[16] = {};
            ULONG got = 0;
            const ULONG n = ULONG(size & ~size_t(15));
            ok = BCryptDecrypt(hkey, data, n, nullptr, cbc ? iv : nullptr, cbc ? 16 : 0, data, n, &got, 0) == 0;
            BCryptDestroyKey(hkey);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return ok;
}

}  // namespace

uint32_t xex_header_field(const XexModule& m, uint32_t key) {
    const uint8_t* h = m.header.data();
    const uint32_t count = be32(h + 0x14);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t k = be32(h + 0x18 + i * 8), v = be32(h + 0x1C + i * 8);
        if (k == key) {
            const uint32_t sc = k & 0xFF;
            return (sc == 0 || sc == 1) ? v : m.header_guest + v;
        }
    }
    return 0;
}

bool xex_load(const std::wstring& path, XexModule& m, std::string& error) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        error = "Cannot open default.xex";
        return false;
    }
    std::vector<uint8_t> x;
    fseek(f, 0, SEEK_END);
    x.resize(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    fread(x.data(), 1, x.size(), f);
    fclose(f);
    if (x.size() < 0x100 || memcmp(x.data(), "XEX2", 4) != 0) {
        error = "default.xex is not an XEX2 executable";
        return false;
    }
    const uint32_t pe_off = be32(&x[8]), sec_off = be32(&x[0x10]), hcount = be32(&x[0x14]);
    m.header.assign(x.begin(), x.begin() + pe_off);
    uint32_t ff = 0, imports = 0;
    for (uint32_t i = 0; i < hcount; i++) {
        const uint32_t k = be32(&x[0x18 + i * 8]), v = be32(&x[0x1C + i * 8]);
        switch (k) {
            case 0x000003FF: ff = v; break;
            case 0x00010100: m.entry_point = v; break;
            case 0x00010201: m.base = v; break;
            case 0x000103FF: imports = v; break;
            case 0x00020200: m.stack_size = v; break;
            case 0x00020104:
                m.tls_slots = be32(&x[v]);
                m.tls_raw_address = be32(&x[v + 4]);
                m.tls_data_size = be32(&x[v + 8]);
                m.tls_raw_size = be32(&x[v + 12]);
                break;
            case 0x00040006: m.title_id = be32(&x[v + 12]); break;
        }
    }
    m.image_size = be32(&x[sec_off + 4]);
    if (!m.base) m.base = be32(&x[sec_off + 0x110]);
    if (!ff) {
        error = "XEX has no file format header";
        return false;
    }
    const uint16_t enc = be16(&x[ff + 4]), comp = be16(&x[ff + 6]);
    std::vector<uint8_t> payload(x.begin() + pe_off, x.end());
    if (enc == 1) {
        const uint8_t* keys[] = {kRetailKey, kDevkitKey};
        bool done = false;
        for (const uint8_t* master : keys) {
            uint8_t session[16];
            memcpy(session, &x[sec_off + 0x150], 16);
            if (!aes128(master, false, session, 16)) continue;
            std::vector<uint8_t> tmp = payload;
            if (!aes128(session, true, tmp.data(), tmp.size())) continue;
            if (comp != 1 || (tmp[0] == 'M' && tmp[1] == 'Z')) {
                payload.swap(tmp);
                done = true;
                break;
            }
        }
        if (!done) {
            error = "Could not decrypt default.xex";
            return false;
        }
    }
    uint8_t* image = mem::host(m.base);
    memset(image, 0, m.image_size);
    if (comp == 0) {
        memcpy(image, payload.data(), std::min<size_t>(payload.size(), m.image_size));
    } else if (comp == 1) {
        const uint32_t info_size = be32(&x[ff]);
        size_t src = 0, dst = 0;
        for (uint32_t o = 8; o + 8 <= info_size; o += 8) {
            const uint32_t data_size = be32(&x[ff + o]), zero_size = be32(&x[ff + o + 4]);
            if (dst + data_size + zero_size > m.image_size || src + data_size > payload.size()) break;
            memcpy(image + dst, payload.data() + src, data_size);
            src += data_size;
            dst += data_size + zero_size;
        }
    } else {
        error = "LZX-compressed XEX images are not supported by this build";
        return false;
    }
    if (image[0] != 'M' || image[1] != 'Z') {
        error = "Decrypted image is not a PE file";
        return false;
    }
    // import records
    if (imports) {
        const uint8_t* b = &x[imports];
        const uint32_t str_size = be32(b + 4), lib_count = be32(b + 8);
        std::vector<std::string> names;
        for (const char* s = (const char*)b + 12; s < (const char*)b + 12 + str_size;) {
            if (*s) {
                names.emplace_back(s);
                s += strlen(s) + 1;
            } else {
                s++;
            }
        }
        const uint8_t* p = b + 12 + str_size;
        for (uint32_t l = 0; l < lib_count; l++) {
            const uint32_t size = be32(p);
            const uint16_t name_index = be16(p + 0x24), rec_count = be16(p + 0x26);
            for (uint32_t r = 0; r < rec_count; r++) {
                const uint32_t rec = be32(p + 0x28 + r * 4);
                const uint32_t value = mem::r32(rec);
                m.imports.push_back({name_index < names.size() ? names[name_index] : "?", uint16_t(value & 0xFFFF), rec,
                                     (value >> 24) != 0});
            }
            p += size;
        }
    }
    // keep a copy of the header in guest memory for RtlImageXexHeaderField / XexExecutableModuleHandle
    m.header_guest = mem::heap_alloc(uint32_t(m.header.size()), 0x1000);
    memcpy(mem::host(m.header_guest), m.header.data(), m.header.size());
    LOGI("Loaded default.xex: base %08X size %08X entry %08X title %08X, %zu imports", m.base, m.image_size, m.entry_point,
         m.title_id, m.imports.size());
    return true;
}
