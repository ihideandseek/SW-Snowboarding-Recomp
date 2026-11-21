// Virtual file system (guest device paths -> host folders) and Nt*File exports.
#include "kernel.h"
bool dbg_pages_traced();  // debug.cpp
#include "../config.h"

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace fs = std::filesystem;

namespace kernel {

static std::mutex g_vfs_lock;
static std::unordered_map<std::string, std::wstring> g_links;  // lower-case device/link name -> host dir

static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(tolower(c)); });
    return s;
}

std::wstring user_data_dir() {
    static std::wstring dir = [] {
        std::wstring d = cfg::exe_dir() + L"\\userdata";
        fs::create_directories(d);
        return d;
    }();
    return dir;
}

void vfs_add_link(const std::string& name, const std::wstring& host_dir) {
    std::lock_guard lk(g_vfs_lock);
    g_links[lower(name)] = host_dir;
}

void vfs_remove_link(const std::string& name) {
    std::lock_guard lk(g_vfs_lock);
    g_links.erase(lower(name));
}

void vfs_init() {
    const std::wstring game = cfg::game_dir();
    const std::wstring data = user_data_dir();
    fs::create_directories(data + L"\\cache");
    fs::create_directories(data + L"\\hdd");
    vfs_add_link("game", game);
    vfs_add_link("d", game);
    vfs_add_link("\\device\\cdrom0", game);
    vfs_add_link("media", game + L"\\Media");
    vfs_add_link("cache", data + L"\\cache");
    vfs_add_link("\\device\\harddisk0\\cache0", data + L"\\cache");
    vfs_add_link("\\device\\harddisk0\\partition1", data + L"\\hdd");
    vfs_add_link("\\device\\harddisk0\\partition0", data + L"\\hdd");
    vfs_add_link("hdd", data + L"\\hdd");
    vfs_add_link("e", data + L"\\hdd");
    LOGI("VFS: game data at %ls, user data at %ls", game.c_str(), data.c_str());
}

static std::wstring widen(const std::string& s) {
    std::wstring w;
    for (unsigned char c : s) w += wchar_t(c == '/' ? '\\' : c);
    return w;
}

struct FileObject;
static std::wstring path_of_handle(uint32_t h);

std::wstring vfs_resolve(const std::string& guest_in, uint32_t root_handle) {
    std::string p = guest_in;
    std::replace(p.begin(), p.end(), '/', '\\');
    if (p.rfind("\\??\\", 0) == 0) p = p.substr(4);
    if (root_handle) {
        std::wstring base = path_of_handle(root_handle);
        if (!base.empty()) return base + (p.empty() || p[0] == '\\' ? L"" : L"\\") + widen(p);
    }
    const std::string lp = lower(p);
    std::lock_guard lk(g_vfs_lock);
    // "name:\rest"
    const size_t colon = lp.find(':');
    if (colon != std::string::npos && lp.find('\\') > colon) {
        auto it = g_links.find(lp.substr(0, colon));
        if (it != g_links.end()) {
            std::string rest = p.substr(colon + 1);
            while (!rest.empty() && rest[0] == '\\') rest.erase(0, 1);
            return rest.empty() ? it->second : it->second + L"\\" + widen(rest);
        }
    }
    // "\Device\..." prefixes: longest match wins
    size_t best = 0;
    const std::wstring* host = nullptr;
    for (auto& [k, v] : g_links)
        if (k[0] == '\\' && lp.rfind(k, 0) == 0 && k.size() > best && (lp.size() == k.size() || lp[k.size()] == '\\')) {
            best = k.size();
            host = &v;
        }
    if (host) {
        std::string rest = p.substr(best);
        while (!rest.empty() && rest[0] == '\\') rest.erase(0, 1);
        return rest.empty() ? *host : *host + L"\\" + widen(rest);
    }
    // relative paths resolve against game:
    if (colon == std::string::npos && (p.empty() || p[0] != '\\')) return g_links["game"] + L"\\" + widen(p);
    LOGW("VFS: unmapped path '%s'", guest_in.c_str());
    return L"";
}

// ---------------------------------------------------------------------------------------------
struct FileObject : Object {
    FileObject() : Object(ObjType::File) {}
    ~FileObject() override {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (done) CloseHandle(done);
    }
    // I/O completes before the call returns, so a wait on the file handle itself is always satisfied
    HANDLE wait_handle() override { return done; }
    HANDLE done = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring path;
    bool is_dir = false;
    // Opened without FILE_SYNCHRONOUS_IO_ALERT/NONALERT (i.e. FILE_FLAG_OVERLAPPED): reads and writes report
    // STATUS_PENDING like the console does, even though they complete immediately. Titles check for
    // ERROR_IO_PENDING after an overlapped ReadFile and treat anything else as a failed device.
    bool async = false;
    uint64_t position = 0;
    // directory enumeration
    std::vector<fs::directory_entry> entries;
    size_t next_entry = 0;
    bool listed = false;
};

// SWSBR_FTRACE=<text> traces opens and I/O on files whose host path contains <text> (case-sensitive)
static const std::wstring g_ftrace = [] {
    wchar_t b[260];
    const DWORD n = GetEnvironmentVariableW(L"SWSBR_FTRACE", b, 260);
    return n && n < 260 ? std::wstring(b, n) : std::wstring();
}();
static bool ftraced(const std::wstring& path) { return !g_ftrace.empty() && path.find(g_ftrace) != std::wstring::npos; }
static bool traced(const FileObject* f) {
    return f && ((g_xtrace && f->path.find(L"\content") != std::wstring::npos) || ftraced(f->path));
}

static std::wstring path_of_handle(uint32_t h) {
    auto f = std::dynamic_pointer_cast<FileObject>(get_handle(h));
    return f ? f->path : L"";
}

static bool hide_path(const std::wstring& p) {
    if (!cfg::get().skip_intro_videos) return false;
    std::wstring l = p;
    std::transform(l.begin(), l.end(), l.begin(), ::towlower);
    return l.find(L"\\videos\\startup\\") != std::wstring::npos || l.find(L"\\videos\\gameintro_") != std::wstring::npos;
}

static uint64_t ft_to_u64(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

static uint32_t xattrs(DWORD a) {
    uint32_t r = 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY) r |= 0x10;
    if (a & FILE_ATTRIBUTE_READONLY) r |= 0x01;
    return r ? r : 0x80;
}

// X_FILE_NETWORK_OPEN_INFORMATION: creation, access, write, change (be64), allocation (be64), eof (be64), attributes (be32)
static bool write_network_info(const std::wstring& path, uint32_t out) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return false;
    const uint64_t size = (uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    mem::w64(out + 0, ft_to_u64(d.ftCreationTime));
    mem::w64(out + 8, ft_to_u64(d.ftLastAccessTime));
    mem::w64(out + 16, ft_to_u64(d.ftLastWriteTime));
    mem::w64(out + 24, ft_to_u64(d.ftLastWriteTime));
    mem::w64(out + 32, (size + 0xFFF) & ~0xFFFull);
    mem::w64(out + 40, size);
    mem::w32(out + 48, xattrs(d.dwFileAttributes));
    return true;
}

static void set_io_status(uint32_t iosb, uint32_t status, uint32_t info) {
    if (!iosb) return;
    mem::w32(iosb, status);
    mem::w32(iosb + 4, info);
}

static void signal_event(uint32_t event_handle) {
    if (!event_handle) return;
    if (auto e = get_as<EventObject>(event_handle)) e->set();
}

static uint32_t open_file(uint32_t handle_ptr, uint32_t access, uint32_t obj_attr, uint32_t iosb, uint32_t disposition,
                          uint32_t options) {
    const uint32_t root = mem::r32(obj_attr);
    const std::string guest = ansi_string(mem::r32(obj_attr + 4));
    const std::wstring path = vfs_resolve(guest, root);
    if (path.empty() || hide_path(path)) {
        set_io_status(iosb, X_STATUS_OBJECT_NAME_NOT_FOUND, 0);
        return X_STATUS_OBJECT_NAME_NOT_FOUND;
    }
    const DWORD attr = GetFileAttributesW(path.c_str());
    const bool exists = attr != INVALID_FILE_ATTRIBUTES;
    const bool want_dir = options & 0x1;
    auto f = std::make_shared<FileObject>();
    f->path = path;
    f->async = !(options & 0x30);
    uint32_t info = 1;  // FILE_OPENED
    if (want_dir || (exists && (attr & FILE_ATTRIBUTE_DIRECTORY))) {
        if (!exists) {
            if (disposition == 2 || disposition == 3) {  // FILE_CREATE / FILE_OPEN_IF
                std::error_code ec;
                fs::create_directories(path, ec);
                info = 2;
            } else {
                set_io_status(iosb, X_STATUS_OBJECT_NAME_NOT_FOUND, 0);
                return X_STATUS_OBJECT_NAME_NOT_FOUND;
            }
        } else if (disposition == 2) {
            set_io_status(iosb, X_STATUS_OBJECT_NAME_COLLISION, 0);
            return X_STATUS_OBJECT_NAME_COLLISION;
        }
        if (options & 0x40) {  // FILE_NON_DIRECTORY_FILE
            set_io_status(iosb, X_STATUS_FILE_IS_A_DIRECTORY, 0);
            return X_STATUS_FILE_IS_A_DIRECTORY;
        }
        f->is_dir = true;
    } else {
        DWORD cd = OPEN_EXISTING;
        switch (disposition) {
            case 0: cd = CREATE_ALWAYS; info = exists ? 0 : 2; break;          // SUPERSEDE
            case 1: cd = OPEN_EXISTING; break;                                   // OPEN
            case 2: cd = CREATE_NEW; info = 2; break;                            // CREATE
            case 3: cd = OPEN_ALWAYS; info = exists ? 1 : 2; break;              // OPEN_IF
            case 4: cd = TRUNCATE_EXISTING; info = 3; break;                     // OVERWRITE
            case 5: cd = CREATE_ALWAYS; info = exists ? 3 : 2; break;            // OVERWRITE_IF
        }
        const bool write = access & (0x40000000 | 0x2 | 0x4 | 0x10000000);  // GENERIC_WRITE/FILE_WRITE_DATA/APPEND/ALL
        if (write || cd != OPEN_EXISTING) {
            std::error_code ec;
            fs::create_directories(fs::path(path).parent_path(), ec);
        }
        f->h = CreateFileW(path.c_str(), GENERIC_READ | (write || cd != OPEN_EXISTING ? GENERIC_WRITE : 0),
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, cd, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f->h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            uint32_t st = X_STATUS_OBJECT_NAME_NOT_FOUND;
            if (e == ERROR_PATH_NOT_FOUND) st = X_STATUS_OBJECT_PATH_NOT_FOUND;
            else if (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS) st = X_STATUS_OBJECT_NAME_COLLISION;
            else if (e == ERROR_ACCESS_DENIED) st = X_STATUS_ACCESS_DENIED;
            set_io_status(iosb, st, 0);
            LOGT("open '%s' failed (%lu)", guest.c_str(), e);
            XTRACE("XT open '%s' failed (%lu)", guest.c_str(), e);
            return st;
        }
    }
    LOGT("open '%s' -> %ls", guest.c_str(), path.c_str());
    if (g_xtrace || ftraced(path)) LOGI("XT open '%s' -> %ls (options %X)", guest.c_str(), path.c_str(), options);
    mem::w32(handle_ptr, add_handle(f));
    set_io_status(iosb, X_STATUS_SUCCESS, info);
    return X_STATUS_SUCCESS;
}

}  // namespace kernel

using namespace kernel;

KFUNC(NtCreateFile) {
    // (handle_ptr, desired_access, obj_attr, iosb, allocation_size_ptr, file_attributes, share_access, disposition, options)
    const uint32_t disposition = arg(ctx, 7);
    const uint32_t sp = ctx.r[1].u32;
    const uint32_t options = mem::r32(sp + 0x54);  // 9th argument is passed on the stack
    ret(ctx, open_file(arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), disposition, options));
}

KFUNC(NtOpenFile) {
    // (handle_ptr, desired_access, obj_attr, iosb, share_access, open_options)
    ret(ctx, open_file(arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), 1, arg(ctx, 5)));
}

KFUNC(NtReadFile) {
    // (handle, event, apc_routine, apc_context, iosb, buffer, length, byte_offset_ptr)
    auto f = get_as<FileObject>(arg(ctx, 0));
    const uint32_t iosb = arg(ctx, 4), buf = arg(ctx, 5), len = arg(ctx, 6), off_ptr = arg(ctx, 7);
    if (!f || f->is_dir) return ret(ctx, X_STATUS_INVALID_HANDLE);
    uint64_t off = f->position;
    if (off_ptr) {
        const int64_t o = int64_t(mem::r64(off_ptr));
        if (o >= 0) off = uint64_t(o);  // -2 = FILE_USE_FILE_POINTER_POSITION
    }
    OVERLAPPED ov = {};
    ov.Offset = DWORD(off);
    ov.OffsetHigh = DWORD(off >> 32);
    DWORD got = 0;
    BOOL ok;
    if (dbg_pages_traced()) {  // the write-watch page tracer protects guest pages: read through a bounce buffer
        std::vector<uint8_t> tmp(len);
        ok = ReadFile(f->h, tmp.data(), len, &got, &ov);
        if (got) memcpy(mem::host(buf), tmp.data(), got);
    } else {
        ok = ReadFile(f->h, mem::host(buf), len, &got, &ov);
    }
    if (!ok && GetLastError() != ERROR_HANDLE_EOF) {
        set_io_status(iosb, X_STATUS_UNSUCCESSFUL, 0);
        return ret(ctx, X_STATUS_UNSUCCESSFUL);
    }
    f->position = off + got;
    const uint32_t st = (got == 0 && len != 0) ? X_STATUS_END_OF_FILE : X_STATUS_SUCCESS;
    if (traced(f.get())) {
        // guest back-chain walk: saved LR sits 8 bytes below each caller frame
        char bt[160] = {};
        int n = 0;
        uint32_t sp = ctx.r[1].u32;
        for (int i = 0; i < 6 && sp >= 0x40000000 && sp < 0x80000000; i++) {
            const uint32_t next = mem::r32(sp);
            if (next <= sp || next >= 0x80000000) break;
            n += snprintf(bt + n, sizeof(bt) - n, " %08X", mem::r32(next - 8));
            sp = next;
        }
        LOGI("XT read %ls off %llu len %u -> %u st %X lr %08llX bt%s", f->path.c_str(), off, len, got, st,
               uint64_t(ctx.lr), bt);
    }
    set_io_status(iosb, st, got);
    signal_event(arg(ctx, 1));
    if (arg(ctx, 2)) LOGW("NtReadFile APC completion routine not supported");
    ret(ctx, f->async ? X_STATUS_PENDING : st);
}

KFUNC(NtReadFileScatter) {
    // (handle, event, apc, apc_ctx, iosb, segment_array, length, byte_offset_ptr)
    auto f = get_as<FileObject>(arg(ctx, 0));
    const uint32_t iosb = arg(ctx, 4), segs = arg(ctx, 5), len = arg(ctx, 6), off_ptr = arg(ctx, 7);
    if (!f) return ret(ctx, X_STATUS_INVALID_HANDLE);
    uint64_t off = off_ptr ? mem::r64(off_ptr) : f->position;
    uint32_t total = 0;
    for (uint32_t i = 0; total < len; i++) {
        const uint32_t page = mem::r32(segs + i * 8);  // FILE_SEGMENT_ELEMENT (64-bit, low half = address)
        const uint32_t addr = page ? page : mem::r32(segs + i * 8 + 4);
        const uint32_t n = std::min<uint32_t>(0x1000, len - total);
        OVERLAPPED ov = {};
        ov.Offset = DWORD(off + total);
        ov.OffsetHigh = DWORD((off + total) >> 32);
        DWORD got = 0;
        if (dbg_pages_traced()) {
            uint8_t tmp[0x1000];
            ReadFile(f->h, tmp, n, &got, &ov);
            if (got) memcpy(mem::host(addr), tmp, got);
        } else {
            ReadFile(f->h, mem::host(addr), n, &got, &ov);
        }
        total += got;
        if (got < n) break;
    }
    f->position = off + total;
    set_io_status(iosb, X_STATUS_SUCCESS, total);
    signal_event(arg(ctx, 1));
    ret(ctx, f->async ? X_STATUS_PENDING : X_STATUS_SUCCESS);
}

KFUNC(NtWriteFile) {
    auto f = get_as<FileObject>(arg(ctx, 0));
    const uint32_t iosb = arg(ctx, 4), buf = arg(ctx, 5), len = arg(ctx, 6), off_ptr = arg(ctx, 7);
    if (!f || f->is_dir) return ret(ctx, X_STATUS_INVALID_HANDLE);
    uint64_t off = f->position;
    if (off_ptr) {
        const int64_t o = int64_t(mem::r64(off_ptr));
        if (o >= 0) off = uint64_t(o);
    }
    OVERLAPPED ov = {};
    ov.Offset = DWORD(off);
    ov.OffsetHigh = DWORD(off >> 32);
    DWORD put = 0;
    WriteFile(f->h, mem::host(buf), len, &put, &ov);
    f->position = off + put;
    if (traced(f.get())) LOGI("XT write %ls off %llu len %u -> %u", f->path.c_str(), off, len, put);
    set_io_status(iosb, X_STATUS_SUCCESS, put);
    signal_event(arg(ctx, 1));
    ret(ctx, f->async ? X_STATUS_PENDING : X_STATUS_SUCCESS);
}

KFUNC(NtFlushBuffersFile) {
    auto f = get_as<FileObject>(arg(ctx, 0));
    if (f && f->h != INVALID_HANDLE_VALUE) FlushFileBuffers(f->h);
    set_io_status(arg(ctx, 1), X_STATUS_SUCCESS, 0);
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(NtQueryInformationFile) {
    // (handle, iosb, info_ptr, length, class)
    auto f = get_as<FileObject>(arg(ctx, 0));
    const uint32_t iosb = arg(ctx, 1), out = arg(ctx, 2), cls = arg(ctx, 4);
    if (!f) return ret(ctx, X_STATUS_INVALID_HANDLE);
    uint64_t size = 0;
    if (!f->is_dir) {
        LARGE_INTEGER li;
        GetFileSizeEx(f->h, &li);
        size = uint64_t(li.QuadPart);
    }
    uint32_t written = 0;
    if (traced(f.get())) LOGI("XT query info %ls class %u size %llu", f->path.c_str(), cls, size);
    switch (cls) {
        case 4: {  // FileBasicInformation
            WIN32_FILE_ATTRIBUTE_DATA d;
            GetFileAttributesExW(f->path.c_str(), GetFileExInfoStandard, &d);
            mem::w64(out + 0, ft_to_u64(d.ftCreationTime));
            mem::w64(out + 8, ft_to_u64(d.ftLastAccessTime));
            mem::w64(out + 16, ft_to_u64(d.ftLastWriteTime));
            mem::w64(out + 24, ft_to_u64(d.ftLastWriteTime));
            mem::w32(out + 32, xattrs(d.dwFileAttributes));
            written = 40;
            break;
        }
        case 5:  // FileStandardInformation
            mem::w64(out + 0, (size + 0xFFF) & ~0xFFFull);
            mem::w64(out + 8, size);
            mem::w32(out + 16, 1);
            mem::w8(out + 20, 0);
            mem::w8(out + 21, f->is_dir);
            written = 24;
            break;
        case 6:  // FileInternalInformation
            mem::w64(out, std::hash<std::wstring>{}(f->path));
            written = 8;
            break;
        case 14:  // FilePositionInformation
            mem::w64(out, f->position);
            written = 8;
            break;
        case 26:  // FileSectorInformation: starting disc sector, used to order reads
            mem::w32(out, uint32_t(std::hash<std::wstring>{}(f->path) & 0x3FFFFF));
            written = 4;
            break;
        case 34:  // FileNetworkOpenInformation
            write_network_info(f->path, out);
            written = 56;
            break;
        case 19:  // FileAllocationInformation
        case 20:  // FileEndOfFileInformation
            mem::w64(out, size);
            written = 8;
            break;
        default:
            LOGW("NtQueryInformationFile class %u not supported", cls);
            set_io_status(iosb, X_STATUS_INVALID_PARAMETER, 0);
            return ret(ctx, X_STATUS_INVALID_PARAMETER);
    }
    set_io_status(iosb, X_STATUS_SUCCESS, written);
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(NtSetInformationFile) {
    // (handle, iosb, info_ptr, length, class)
    auto f = get_as<FileObject>(arg(ctx, 0));
    const uint32_t iosb = arg(ctx, 1), in = arg(ctx, 2), cls = arg(ctx, 4);
    if (!f) return ret(ctx, X_STATUS_INVALID_HANDLE);
    if (traced(f.get())) LOGI("XT set info %ls class %u value %llu", f->path.c_str(), cls, mem::r64(in));
    switch (cls) {
        case 14:  // position
            f->position = mem::r64(in);
            break;
        case 19:
        case 20: {  // allocation / end of file
            LARGE_INTEGER li;
            li.QuadPart = int64_t(mem::r64(in));
            SetFilePointerEx(f->h, li, nullptr, FILE_BEGIN);
            SetEndOfFile(f->h);
            break;
        }
        case 13:  // FileDispositionInformation (delete on close)
            if (mem::r8(in)) {
                CloseHandle(f->h);
                f->h = INVALID_HANDLE_VALUE;
                std::error_code ec;
                fs::remove(f->path, ec);
            }
            break;
        case 4:  // basic info (timestamps): ignored
            break;
        default:
            LOGW("NtSetInformationFile class %u not supported", cls);
            break;
    }
    set_io_status(iosb, X_STATUS_SUCCESS, 0);
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(NtQueryFullAttributesFile) {
    // (obj_attr, network_open_info_ptr)
    const uint32_t oa = arg(ctx, 0);
    const std::wstring path = vfs_resolve(ansi_string(mem::r32(oa + 4)), mem::r32(oa));
    if (path.empty() || hide_path(path) || !write_network_info(path, arg(ctx, 1)))
        return ret(ctx, X_STATUS_OBJECT_NAME_NOT_FOUND);
    ret(ctx, X_STATUS_SUCCESS);
}

static bool wildcard_match(const wchar_t* pat, const wchar_t* s) {
    if (!*pat) return !*s;
    if (*pat == L'*') return wildcard_match(pat + 1, s) || (*s && wildcard_match(pat, s + 1));
    if (*s && (*pat == L'?' || towlower(*pat) == towlower(*s))) return wildcard_match(pat + 1, s + 1);
    return false;
}

KFUNC(NtQueryDirectoryFile) {
    // (handle, event, apc, apc_ctx, iosb, info_ptr, length, file_name_ansi_ptr, restart_scan)
    auto f = get_as<FileObject>(arg(ctx, 0));
    const uint32_t iosb = arg(ctx, 4), out = arg(ctx, 5), len = arg(ctx, 6), pat_ptr = arg(ctx, 7);
    const uint32_t restart = mem::r32(ctx.r[1].u32 + 0x54);
    if (!f || !f->is_dir) return ret(ctx, X_STATUS_INVALID_HANDLE);
    if (traced(f.get())) LOGI("XT query dir %ls pattern %s restart %u", f->path.c_str(), pat_ptr ? ansi_string(pat_ptr).c_str() : "*", restart);
    if (!f->listed || restart) {
        f->entries.clear();
        f->next_entry = 0;
        std::wstring pattern = pat_ptr ? std::wstring(L"") : L"*";
        if (pat_ptr) {
            for (char c : ansi_string(pat_ptr)) pattern += wchar_t(c);
            if (pattern.empty()) pattern = L"*";
        }
        std::error_code ec;
        for (auto& e : fs::directory_iterator(f->path, ec))
            if (wildcard_match(pattern.c_str(), e.path().filename().c_str()) && !hide_path(e.path().wstring())) f->entries.push_back(e);
        f->listed = true;
        if (f->entries.empty()) {
            set_io_status(iosb, X_STATUS_NO_SUCH_FILE, 0);
            return ret(ctx, X_STATUS_NO_SUCH_FILE);
        }
    }
    if (f->next_entry >= f->entries.size()) {
        set_io_status(iosb, X_STATUS_NO_MORE_FILES, 0);
        return ret(ctx, X_STATUS_NO_MORE_FILES);
    }
    // X_FILE_DIRECTORY_INFORMATION
    const auto& e = f->entries[f->next_entry++];
    std::string name;
    for (wchar_t c : e.path().filename().wstring()) name += c < 0x80 ? char(c) : '_';
    const uint32_t need = 0x40 + uint32_t(name.size());
    if (need > len) {
        f->next_entry--;
        set_io_status(iosb, X_STATUS_BUFFER_TOO_SMALL, 0);
        return ret(ctx, X_STATUS_BUFFER_TOO_SMALL);
    }
    WIN32_FILE_ATTRIBUTE_DATA d = {};
    GetFileAttributesExW(e.path().c_str(), GetFileExInfoStandard, &d);
    const uint64_t size = (uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    mem::w32(out + 0x00, 0);
    mem::w32(out + 0x04, uint32_t(f->next_entry));
    mem::w64(out + 0x08, ft_to_u64(d.ftCreationTime));
    mem::w64(out + 0x10, ft_to_u64(d.ftLastAccessTime));
    mem::w64(out + 0x18, ft_to_u64(d.ftLastWriteTime));
    mem::w64(out + 0x20, ft_to_u64(d.ftLastWriteTime));
    mem::w64(out + 0x28, size);
    mem::w64(out + 0x30, (size + 0xFFF) & ~0xFFFull);
    mem::w32(out + 0x38, xattrs(d.dwFileAttributes));
    mem::w32(out + 0x3C, uint32_t(name.size()));
    memcpy(mem::host(out + 0x40), name.data(), name.size());
    set_io_status(iosb, X_STATUS_SUCCESS, need);
    signal_event(arg(ctx, 1));
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(NtQueryVolumeInformationFile) {
    // (handle, iosb, info_ptr, length, class)
    const uint32_t iosb = arg(ctx, 1), out = arg(ctx, 2), cls = arg(ctx, 4);
    {
        auto vf = get_as<FileObject>(arg(ctx, 0));
        if (traced(vf.get())) LOGI("XT query volume %ls class %u", vf->path.c_str(), cls);
    }
    switch (cls) {
        case 1:  // FileFsVolumeInformation
            mem::w64(out, 0);
            mem::w32(out + 8, 0x53575342);
            mem::w32(out + 12, 0);
            mem::w8(out + 16, 0);
            set_io_status(iosb, X_STATUS_SUCCESS, 18);
            break;
        case 3:  // FileFsSizeInformation
            mem::w64(out + 0, 0x100000);
            mem::w64(out + 8, 0x80000);
            mem::w32(out + 16, 8);
            mem::w32(out + 20, 0x200);
            set_io_status(iosb, X_STATUS_SUCCESS, 24);
            break;
        case 5:  // FileFsAttributeInformation
            mem::w32(out + 0, 0x6);
            mem::w32(out + 4, 255);
            mem::w32(out + 8, 4);
            memcpy(mem::host(out + 12), "FATX", 4);
            set_io_status(iosb, X_STATUS_SUCCESS, 16);
            break;
        default:
            LOGW("NtQueryVolumeInformationFile class %u not supported", cls);
            set_io_status(iosb, X_STATUS_INVALID_PARAMETER, 0);
            return ret(ctx, X_STATUS_INVALID_PARAMETER);
    }
    ret(ctx, X_STATUS_SUCCESS);
}
