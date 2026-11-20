#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct XexImport {
    std::string library;
    uint16_t ordinal;
    uint32_t record;  // guest address of the import record (variable slot or thunk)
    bool thunk;
};

struct XexModule {
    uint32_t base = 0;
    uint32_t image_size = 0;
    uint32_t entry_point = 0;
    uint32_t stack_size = 0x40000;
    uint32_t tls_slots = 64, tls_raw_address = 0, tls_raw_size = 0, tls_data_size = 0;
    uint32_t title_id = 0;
    uint32_t header_guest = 0;  // copy of the XEX header in guest memory (RtlImageXexHeaderField)
    std::vector<uint8_t> header;
    std::vector<XexImport> imports;
};

// Loads, decrypts and maps default.xex into guest memory. Returns false with `error` filled in.
bool xex_load(const std::wstring& path, XexModule& out, std::string& error);
// Look up an optional header by key in the guest copy of the XEX header; returns guest address/value.
uint32_t xex_header_field(const XexModule& m, uint32_t key);
