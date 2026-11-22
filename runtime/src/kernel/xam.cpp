// xam.xex exports: input, users/profiles, content (saves), system UI, notifications, loader, network.
#include "kernel.h"
#include "../config.h"
#include "../ui/ui.h"

#include <Xinput.h>
#include <chrono>
#include <deque>
#include <filesystem>
#include <mutex>

#pragma comment(lib, "xinput.lib")

namespace fs = std::filesystem;

namespace kernel {
const bool g_xtrace = GetEnvironmentVariableW(L"SWSBR_XTRACE", nullptr, 0) != 0;
namespace {

// ---- input --------------------------------------------------------------------------------------
bool key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

// SWSBR_INPUT_SCRIPT="28:start,40:a,48:start" presses virtual pad buttons at those times (seconds after
// launch, held for 0.2 s), regardless of window focus. A development aid for repeatable test runs.
struct ScriptStep {
    double t, dur;
    WORD buttons;
    SHORT lx, ly;
};
const std::vector<ScriptStep>& input_script() {
    static const std::vector<ScriptStep> steps = [] {
        std::vector<ScriptStep> v;
        char buf[2048];
        if (!GetEnvironmentVariableA("SWSBR_INPUT_SCRIPT", buf, sizeof(buf))) return v;
        static const struct { const char* name; WORD bit; } names[] = {
            {"a", XINPUT_GAMEPAD_A}, {"b", XINPUT_GAMEPAD_B}, {"x", XINPUT_GAMEPAD_X}, {"y", XINPUT_GAMEPAD_Y},
            {"start", XINPUT_GAMEPAD_START}, {"back", XINPUT_GAMEPAD_BACK}, {"up", XINPUT_GAMEPAD_DPAD_UP},
            {"down", XINPUT_GAMEPAD_DPAD_DOWN}, {"left", XINPUT_GAMEPAD_DPAD_LEFT}, {"right", XINPUT_GAMEPAD_DPAD_RIGHT},
            {"lb", XINPUT_GAMEPAD_LEFT_SHOULDER}, {"rb", XINPUT_GAMEPAD_RIGHT_SHOULDER}};
        // token: time:name[:duration]; names are buttons or lup/ldown/lleft/lright (left stick)
        for (char* tok = strtok(buf, ","); tok; tok = strtok(nullptr, ",")) {
            char* colon = strchr(tok, ':');
            if (!colon) continue;
            *colon = 0;
            char* name = colon + 1;
            double dur = 0.2;
            if (char* c2 = strchr(name, ':')) *c2 = 0, dur = atof(c2 + 1);
            ScriptStep st{atof(tok), dur, 0, 0, 0};
            for (auto& n : names)
                if (!_stricmp(name, n.name)) st.buttons = n.bit;
            if (!_stricmp(name, "lup")) st.ly = 32767;
            if (!_stricmp(name, "ldown")) st.ly = -32767;
            if (!_stricmp(name, "lleft")) st.lx = -32767;
            if (!_stricmp(name, "lright")) st.lx = 32767;
            if (st.buttons || st.lx || st.ly) v.push_back(st);
        }
        LOGI("Input script: %zu steps", v.size());
        return v;
    }();
    return steps;
}
WORD scripted_buttons(SHORT* lx, SHORT* ly) {
    static const auto t0 = std::chrono::steady_clock::now();
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    WORD b = 0;
    for (const ScriptStep& st : input_script())
        if (now >= st.t && now < st.t + st.dur) {
            b |= st.buttons;
            if (st.lx) *lx = st.lx;
            if (st.ly) *ly = st.ly;
        }
    return b;
}

bool read_pad(int user, XINPUT_STATE& s) {
    memset(&s, 0, sizeof(s));
    bool connected = XInputGetState(DWORD(user), &s) == ERROR_SUCCESS;
    if (user == 0 && cfg::get().keyboard_controls && ui::window_focused()) {
        // keyboard fallback / supplement
        WORD b = 0;
        if (key(VK_UP)) b |= XINPUT_GAMEPAD_DPAD_UP;
        if (key(VK_DOWN)) b |= XINPUT_GAMEPAD_DPAD_DOWN;
        if (key(VK_LEFT)) b |= XINPUT_GAMEPAD_DPAD_LEFT;
        if (key(VK_RIGHT)) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
        if (key(VK_RETURN)) b |= XINPUT_GAMEPAD_START;
        if (key(VK_BACK) || key(VK_TAB)) b |= XINPUT_GAMEPAD_BACK;
        if (key(VK_SPACE)) b |= XINPUT_GAMEPAD_A;
        if (key('E')) b |= XINPUT_GAMEPAD_B;
        if (key('Q')) b |= XINPUT_GAMEPAD_X;
        if (key('R')) b |= XINPUT_GAMEPAD_Y;
        if (key('Z')) b |= XINPUT_GAMEPAD_LEFT_SHOULDER;
        if (key('C')) b |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        if (key('F')) b |= XINPUT_GAMEPAD_LEFT_THUMB;
        if (key('G')) b |= XINPUT_GAMEPAD_RIGHT_THUMB;
        s.Gamepad.wButtons |= b;
        if (key(VK_LCONTROL)) s.Gamepad.bLeftTrigger = 255;
        if (key(VK_LSHIFT)) s.Gamepad.bRightTrigger = 255;
        auto axis = [](int neg, int pos) -> SHORT { return SHORT((key(pos) ? 32767 : 0) - (key(neg) ? 32767 : 0)); };
        if (key('A') || key('D')) s.Gamepad.sThumbLX = axis('A', 'D');
        if (key('W') || key('S')) s.Gamepad.sThumbLY = axis('S', 'W');
        if (key('J') || key('L')) s.Gamepad.sThumbRX = axis('J', 'L');
        if (key('I') || key('K')) s.Gamepad.sThumbRY = axis('K', 'I');
        connected = true;
    }
    const bool scripted = user == 0 && !input_script().empty();
    if (scripted) {
        SHORT lx = 0, ly = 0;
        const WORD b = scripted_buttons(&lx, &ly);
        s.Gamepad.wButtons |= b;
        if (lx) s.Gamepad.sThumbLX = lx;
        if (ly) s.Gamepad.sThumbLY = ly;
        s.dwPacketNumber += b + uint16_t(lx) + uint16_t(ly);
        connected = true;
    }
    if (!connected) return false;
    if (!scripted && (ui::overlay_open() || !ui::window_focused())) {
        const DWORD packet = s.dwPacketNumber;
        memset(&s, 0, sizeof(s));
        s.dwPacketNumber = packet;
        return true;
    }
    // radial deadzone from settings
    const float dz = cfg::get().stick_deadzone * 32767.0f;
    auto dead = [&](SHORT& x, SHORT& y) {
        const float m = sqrtf(float(x) * x + float(y) * y);
        if (m < dz) x = y = 0;
    };
    dead(s.Gamepad.sThumbLX, s.Gamepad.sThumbLY);
    dead(s.Gamepad.sThumbRX, s.Gamepad.sThumbRY);
    if (cfg::get().invert_camera_y) s.Gamepad.sThumbRY = SHORT(std::max(-32767, -int(s.Gamepad.sThumbRY)));
    static DWORD packet = 0;
    s.dwPacketNumber = ++packet;
    return true;
}

// ---- notifications --------------------------------------------------------------------------
struct NotifyObject : EventObject {
    NotifyObject() : EventObject(true, false) { type = ObjType::Notify; }
    std::mutex lock;
    std::deque<std::pair<uint32_t, uint32_t>> queue;
    void push(uint32_t id, uint32_t param) {
        std::lock_guard lk(lock);
        queue.emplace_back(id, param);
        set();
    }
};

// ---- content (save data) --------------------------------------------------------------------
std::wstring content_root() {
    std::wstring d = user_data_dir() + L"\\content";
    fs::create_directories(d);
    return d;
}

// Content folders keep their XCONTENT type in a sidecar file next to them (<name>.xtype). Folders without one
// are save games (type 1), the only kind the runtime creates.
uint32_t content_type_of(const fs::path& dir) {
    std::error_code ec;
    const fs::path side = dir.parent_path() / (dir.filename().wstring() + L".xtype");
    if (!fs::exists(side, ec)) return 1;
    FILE* f = _wfopen(side.c_str(), L"rb");
    uint32_t t = 1;
    if (f) {
        if (fscanf(f, "%x", &t) != 1) t = 1;
        fclose(f);
    }
    return t;
}
void set_content_type(const fs::path& dir, uint32_t type) {
    if (type == 1) return;
    FILE* f = _wfopen((dir.parent_path() / (dir.filename().wstring() + L".xtype")).c_str(), L"wb");
    if (f) {
        fprintf(f, "%X\n", type);
        fclose(f);
    }
}

struct EnumObject : Object {
    EnumObject() : Object(ObjType::Enumerator) {}
    ~EnumObject() override {
        if (private_block) mem::heap_free(private_block);
    }
    std::vector<std::vector<uint8_t>> items;
    size_t next = 0;
    uint32_t item_size = 0;
    // XamCreateEnumeratorHandle: guest block (24-byte header + the caller's private data) returned by
    // XamGetPrivateEnumStructureFromHandle
    uint32_t private_block = 0;
};

uint32_t g_execution_id = 0;

}  // namespace
}  // namespace kernel

using namespace kernel;

// ---------------------------------------------------------------------------------------------
// Input
KFUNC(XamInputGetCapabilities) {
    // (user, flags, caps_ptr): XINPUT_CAPABILITIES { u8 type; u8 subtype; be16 flags; gamepad; vibration }
    const uint32_t user = arg(ctx, 0) & 0xFF, caps = arg(ctx, 2);
    XINPUT_STATE s;
    if (user >= 4 || !read_pad(int(user), s)) return ret(ctx, X_ERROR_DEVICE_NOT_CONNECTED);
    memset(mem::host(caps), 0, 20);
    mem::w8(caps + 0, 1);
    mem::w8(caps + 1, 1);
    mem::w16(caps + 4, 0xFFFF);
    mem::w8(caps + 6, 0xFF);
    mem::w8(caps + 7, 0xFF);
    for (int i = 0; i < 4; i++) mem::w16(caps + 8 + i * 2, 0xFFC0);
    mem::w16(caps + 16, 0xFFFF);
    mem::w16(caps + 18, 0xFFFF);
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamInputGetState) {
    // (user, flags, state_ptr): XINPUT_STATE { be32 packet; be16 buttons; u8 lt; u8 rt; be16 lx, ly, rx, ry }
    const uint32_t user = arg(ctx, 0) & 0xFF, out = arg(ctx, 2);
    XINPUT_STATE s;
    if (user >= 4 || !read_pad(int(user), s)) return ret(ctx, X_ERROR_DEVICE_NOT_CONNECTED);
    mem::w32(out + 0, s.dwPacketNumber);
    mem::w16(out + 4, s.Gamepad.wButtons);
    mem::w8(out + 6, s.Gamepad.bLeftTrigger);
    mem::w8(out + 7, s.Gamepad.bRightTrigger);
    mem::w16(out + 8, uint16_t(s.Gamepad.sThumbLX));
    mem::w16(out + 10, uint16_t(s.Gamepad.sThumbLY));
    mem::w16(out + 12, uint16_t(s.Gamepad.sThumbRX));
    mem::w16(out + 14, uint16_t(s.Gamepad.sThumbRY));
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamInputSetState) {
    // (user, unk, vibration_ptr { be16 left; be16 right })
    const uint32_t user = arg(ctx, 0) & 0xFF, v = arg(ctx, 2);
    if (user >= 4) return ret(ctx, X_ERROR_DEVICE_NOT_CONNECTED);
    XINPUT_VIBRATION vib = {};
    if (cfg::get().vibration && !ui::overlay_open()) {
        vib.wLeftMotorSpeed = mem::r16(v);
        vib.wRightMotorSpeed = mem::r16(v + 2);
    }
    XInputSetState(user, &vib);
    ret(ctx, X_ERROR_SUCCESS);
}

// ---------------------------------------------------------------------------------------------
// Users / profile
static constexpr uint64_t kXuid = 0xB13EBABEBABEBABEull;
KFUNC(XamUserGetSigninState) { ret(ctx, arg(ctx, 0) == 0 ? 1 : 0); }
KFUNC(XamUserGetXUID) {
    // (user, type_mask, xuid_ptr)
    if (arg(ctx, 0) != 0) return ret(ctx, X_ERROR_NO_MORE_FILES);
    mem::w64(arg(ctx, 2), kXuid);
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamUserGetName) {
    if (arg(ctx, 0) != 0) return ret(ctx, X_ERROR_NO_MORE_FILES);
    const char name[] = "Player";
    const uint32_t n = std::min<uint32_t>(arg(ctx, 2), sizeof(name));
    memcpy(mem::host(arg(ctx, 1)), name, n);
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamUserGetSigninInfo) {
    // (user, flags, X_USER_SIGNIN_INFO { be64 xuid; be32 unk; be32 state; be32 unk; be32 unk; char name[16] })
    const uint32_t out = arg(ctx, 2);
    memset(mem::host(out), 0, 0x28);
    if (arg(ctx, 0) != 0) return ret(ctx, X_ERROR_NO_MORE_FILES);
    mem::w64(out, kXuid);
    mem::w32(out + 12, 1);
    memcpy(mem::host(out + 0x18), "Player", 7);
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamUserCheckPrivilege) {
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), 1);
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamUserAreUsersFriends) {
    if (arg(ctx, 4)) mem::w32(arg(ctx, 4), 0);
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamUserReadProfileSettings) {
    // (title_id, user, xuid_count, xuids, setting_count, setting_ids, buffer_size_ptr, buffer, overlapped)
    const uint32_t count = arg(ctx, 4), ids = arg(ctx, 5), size_ptr = arg(ctx, 6), buf = arg(ctx, 7);
    const uint32_t overlapped = mem::r32(ctx.r[1].u32 + 0x54);
    const uint32_t need = 8 + count * 0x28;
    if (!buf || mem::r32(size_ptr) < need) {
        mem::w32(size_ptr, need);
        return ret(ctx, X_ERROR_INSUFFICIENT_BUFFER);
    }
    memset(mem::host(buf), 0, need);
    mem::w32(buf + 0, count);
    mem::w32(buf + 4, buf + 8);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t s = buf + 8 + i * 0x28;
        mem::w32(s + 0x00, 0);  // source: default (title should use its own defaults)
        mem::w32(s + 0x04, arg(ctx, 1));
        mem::w32(s + 0x10, mem::r32(ids + i * 4));
    }
    ret(ctx, overlapped ? complete_overlapped(overlapped, X_ERROR_SUCCESS) : X_ERROR_SUCCESS);
}
KFUNC(XamUserWriteProfileSettings) {
    const uint32_t overlapped = arg(ctx, 5);
    ret(ctx, overlapped ? complete_overlapped(overlapped, X_ERROR_SUCCESS) : X_ERROR_SUCCESS);
}
KFUNC(XamUserCreateAchievementEnumerator) { ret(ctx, X_ERROR_FUNCTION_FAILED); }
KFUNC(XamUserCreateStatsEnumerator) { ret(ctx, X_ERROR_FUNCTION_FAILED); }

// ---------------------------------------------------------------------------------------------
// Enumerators
KFUNC(XamCreateEnumeratorHandle) {
    // (user, app_id, open_message, close_message, extra_size, item_count, flags, handle_ptr)
    auto e = std::make_shared<EnumObject>();
    const uint32_t extra = std::min<uint32_t>(arg(ctx, 4), 1u << 20);
    e->private_block = mem::heap_alloc(24 + extra, 16);
    if (e->private_block) memset(mem::host(e->private_block), 0, 24 + extra);
    XTRACE("XT XamCreateEnumeratorHandle(app %X, open %X, close %X, extra %u, items %u, flags %X)", arg(ctx, 1),
           arg(ctx, 2), arg(ctx, 3), arg(ctx, 4), arg(ctx, 5), arg(ctx, 6));
    if (arg(ctx, 7)) mem::w32(arg(ctx, 7), add_handle(e));
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamGetPrivateEnumStructureFromHandle) {
    // (handle, block_ptr): the caller writes its private data at block + 24
    auto e = get_as<EnumObject>(arg(ctx, 0));
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), e ? e->private_block : 0);
    ret(ctx, e && e->private_block ? X_ERROR_SUCCESS : X_ERROR_FUNCTION_FAILED);
}
KFUNC(XamEnumerate) {
    // (handle, flags, buffer, buffer_size, items_returned_ptr, overlapped)
    auto e = get_as<EnumObject>(arg(ctx, 0));
    const uint32_t buf = arg(ctx, 2), size = arg(ctx, 3), returned = arg(ctx, 4), ov = arg(ctx, 5);
    uint32_t result = X_ERROR_NO_MORE_FILES, n = 0;
    if (e && e->next < e->items.size()) {
        uint32_t off = 0;
        while (e->next < e->items.size() && off + e->items[e->next].size() <= size) {
            memcpy(mem::host(buf + off), e->items[e->next].data(), e->items[e->next].size());
            off += uint32_t(e->items[e->next].size());
            e->next++;
            n++;
        }
        result = n ? X_ERROR_SUCCESS : X_ERROR_INSUFFICIENT_BUFFER;
    }
    if (returned) mem::w32(returned, n);
    ret(ctx, ov ? complete_overlapped(ov, result, n) : result);
}

// ---------------------------------------------------------------------------------------------
// Content (saves). XCONTENT_DATA: be32 device_id; be32 content_type; wchar display_name[128]; char file_name[42]
static std::string content_file_name(uint32_t data) {
    return guest_cstr(data + 8 + 256, 42);
}
KFUNC(XamContentCreateEx) {
    // (user, root_name, content_data, flags, disposition_ptr, license_ptr, cache_size, content_size, overlapped)
    const std::string root = guest_cstr(arg(ctx, 1));
    const uint32_t data = arg(ctx, 2), flags = arg(ctx, 3), disp_ptr = arg(ctx, 4);
    const uint32_t overlapped = mem::r32(ctx.r[1].u32 + 0x54);
    const std::string name = content_file_name(data);
    const std::wstring dir = content_root() + L"\\" + std::wstring(name.begin(), name.end());
    const bool exists = fs::exists(dir);
    const uint32_t mode = flags & 0xF;  // 1 CREATE_NEW 2 CREATE_ALWAYS 3 OPEN_EXISTING 4 OPEN_ALWAYS 5 TRUNCATE
    uint32_t result = X_ERROR_SUCCESS;
    if ((mode == 3 || mode == 5) && !exists) result = X_ERROR_FILE_NOT_FOUND;
    else if (mode == 1 && exists) result = X_ERROR_ALREADY_EXISTS;
    if (result == X_ERROR_SUCCESS) {
        std::error_code ec;
        if (mode == 2 || mode == 5) fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        if (!exists) set_content_type(dir, mem::r32(data + 4));
        vfs_add_link(root, dir);
        if (disp_ptr) mem::w32(disp_ptr, exists && mode != 2 ? 2 : 1);  // 1 created, 2 opened
        LOGI("Content '%s' mounted as %s:", name.c_str(), root.c_str());
    }
    XTRACE("XT XamContentCreateEx(root %s, name %s, device %u, flags %X) -> %X", root.c_str(), name.c_str(),
           mem::r32(data), flags, result);
    ret(ctx, overlapped ? complete_overlapped(overlapped, result) : result);
}
KFUNC(XamContentClose) {
    XTRACE("XT XamContentClose(%s)", guest_cstr(arg(ctx, 0)).c_str());
    vfs_remove_link(guest_cstr(arg(ctx, 0)));
    const uint32_t ov = arg(ctx, 1);
    ret(ctx, ov ? complete_overlapped(ov, X_ERROR_SUCCESS) : X_ERROR_SUCCESS);
}
KFUNC(XamContentFlush) {
    const uint32_t ov = arg(ctx, 1);
    ret(ctx, ov ? complete_overlapped(ov, X_ERROR_SUCCESS) : X_ERROR_SUCCESS);
}
KFUNC(XamContentDelete) {
    const std::string name = content_file_name(arg(ctx, 1));
    std::error_code ec;
    fs::remove_all(content_root() + L"\\" + std::wstring(name.begin(), name.end()), ec);
    const uint32_t ov = arg(ctx, 2);
    ret(ctx, ov ? complete_overlapped(ov, X_ERROR_SUCCESS) : X_ERROR_SUCCESS);
}
KFUNC(XamContentCreateEnumerator) {
    XTRACE("XT XamContentCreateEnumerator(user %u, device %u, type %X, flags %X, max %u)", arg(ctx, 0), arg(ctx, 1),
           arg(ctx, 2), arg(ctx, 3), arg(ctx, 4));
    // (user, device_id, content_type, flags, max_items, buffer_size_ptr, handle_ptr)
    auto e = std::make_shared<EnumObject>();
    std::error_code ec;
    const uint32_t want_type = arg(ctx, 2), want_device = arg(ctx, 1);
    for (auto& d : fs::directory_iterator(content_root(), ec)) {
        if (!d.is_directory()) continue;
        const uint32_t type = content_type_of(d.path());
        if ((want_type && type != want_type) || (want_device && want_device != 1)) continue;
        std::vector<uint8_t> item(0x134, 0);
        auto put32 = [&](size_t o, uint32_t v) { for (int i = 0; i < 4; i++) item[o + i] = uint8_t(v >> (24 - i * 8)); };
        put32(0, 1);
        put32(4, type);
        const std::wstring n = d.path().filename().wstring();
        for (size_t i = 0; i < n.size() && i < 127; i++) {
            item[8 + i * 2] = 0;
            item[8 + i * 2 + 1] = uint8_t(n[i]);
        }
        for (size_t i = 0; i < n.size() && i < 41; i++) item[8 + 256 + i] = uint8_t(n[i]);
        e->items.push_back(item);
    }
    if (arg(ctx, 5)) mem::w32(arg(ctx, 5), 0x134 * std::max<uint32_t>(arg(ctx, 4), 1));
    mem::w32(arg(ctx, 6), add_handle(e));
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamContentGetDeviceData) {
    XTRACE("XT XamContentGetDeviceData(%u)", arg(ctx, 0));
    // (device_id, XDEVICE_DATA { be32 id; be32 type; be64 total; be64 free; wchar name[28] })
    const uint32_t out = arg(ctx, 1);
    memset(mem::host(out), 0, 0x50);
    mem::w32(out + 0, 1);
    mem::w32(out + 4, 1);
    mem::w64(out + 8, 20ull << 30);
    mem::w64(out + 16, 16ull << 30);
    const char* name = "Hard Drive";
    for (int i = 0; name[i]; i++) mem::w16(out + 24 + i * 2, uint16_t(name[i]));
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XamContentGetCreator) {
    XTRACE("XT XamContentGetCreator");
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), 1);
    if (arg(ctx, 3)) mem::w64(arg(ctx, 3), kXuid);
    const uint32_t ov = arg(ctx, 4);
    ret(ctx, ov ? complete_overlapped(ov, X_ERROR_SUCCESS) : X_ERROR_SUCCESS);
}

// ---------------------------------------------------------------------------------------------
// System UI (no dashboard on PC: complete immediately)
KFUNC(XamShowDeviceSelectorUI) {
    XTRACE("XT XamShowDeviceSelectorUI(user %u, type %X, flags %X, total %u)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3));
    // (user, content_type, content_flags, total_requested, device_id_ptr, overlapped)
    if (arg(ctx, 4)) mem::w32(arg(ctx, 4), 1);
    ret(ctx, complete_overlapped(arg(ctx, 5), X_ERROR_SUCCESS));
}
KFUNC(XamShowSigninUI) { ret(ctx, X_ERROR_SUCCESS); }
KFUNC(XamShowMessageBoxUIEx) {
    XTRACE("XT XamShowMessageBoxUIEx");
    // (user, title, text, button_count, buttons, focus, flags, result_ptr, overlapped)
    const uint32_t sp = ctx.r[1].u32;
    const uint32_t result_ptr = arg(ctx, 7), overlapped = mem::r32(sp + 0x54);
    if (result_ptr) mem::w32(result_ptr, arg(ctx, 5));
    ret(ctx, complete_overlapped(overlapped, X_ERROR_SUCCESS));
}
KFUNC(XamShowPlayerReviewUI) { ret(ctx, X_ERROR_FUNCTION_FAILED); }
KFUNC(XamShowMarketplaceUI) { ret(ctx, X_ERROR_FUNCTION_FAILED); }
KFUNC(XamShowMessageComposeUI) { ret(ctx, X_ERROR_FUNCTION_FAILED); }
KFUNC(XamShowGameInviteUI) { ret(ctx, X_ERROR_FUNCTION_FAILED); }
KFUNC(XamShowGamerCardUIForXUID) { ret(ctx, X_ERROR_FUNCTION_FAILED); }

// ---------------------------------------------------------------------------------------------
// Notifications
KFUNC(XamNotifyCreateListener) {
    auto n = std::make_shared<NotifyObject>();
    const uint64_t mask = arg64(ctx, 0);
    // initial system state a title expects to see after start-up
    if (mask & 1) {
        n->push(0x0000000A, 1);  // XN_SYS_SIGNINCHANGED
        n->push(0x0000000B, 0);  // XN_SYS_STORAGEDEVICESCHANGED
        n->push(0x00000012, 0);  // XN_SYS_INPUTDEVICESCHANGED
        n->push(0x00000009, 0);  // XN_SYS_UI (closed)
    }
    ret(ctx, add_handle(n));
}
KFUNC(XNotifyGetNext) {
    // (handle, match_id, id_ptr, param_ptr)
    auto n = std::dynamic_pointer_cast<NotifyObject>(get_handle(arg(ctx, 0)));
    if (!n) return ret(ctx, 0);
    std::lock_guard lk(n->lock);
    const uint32_t match = arg(ctx, 1);
    for (auto it = n->queue.begin(); it != n->queue.end(); ++it) {
        if (match && it->first != match) continue;
        XTRACE("XT XNotifyGetNext -> %X (%X)", it->first, it->second);
        if (arg(ctx, 2)) mem::w32(arg(ctx, 2), it->first);
        if (arg(ctx, 3)) mem::w32(arg(ctx, 3), it->second);
        n->queue.erase(it);
        if (n->queue.empty()) n->reset();
        return ret(ctx, 1);
    }
    ret(ctx, 0);
}

// ---------------------------------------------------------------------------------------------
// XMsg (in-process app messages)
KFUNC(XMsgInProcessCall) {
    XTRACE("XT XMsgInProcessCall(app %X, msg %X)", arg(ctx, 0), arg(ctx, 1));
    ret(ctx, X_ERROR_FUNCTION_FAILED);
}
KFUNC(XMsgStartIORequest) { ret(ctx, complete_overlapped(arg(ctx, 2), X_ERROR_FUNCTION_FAILED)); }
KFUNC(XMsgStartIORequestEx) { ret(ctx, complete_overlapped(arg(ctx, 2), X_ERROR_FUNCTION_FAILED)); }
KFUNC(XMsgCancelIORequest) { ret(ctx, 0); }

// ---------------------------------------------------------------------------------------------
// Loader / system
KFUNC(XamLoaderGetLaunchDataSize) {
    if (arg(ctx, 0)) mem::w32(arg(ctx, 0), 0);
    ret(ctx, X_ERROR_NOT_FOUND);
}
KFUNC(XamLoaderGetLaunchData) { ret(ctx, X_ERROR_NOT_FOUND); }
KFUNC(XamLoaderSetLaunchData) { ret(ctx, X_ERROR_SUCCESS); }
KFUNC(XamLoaderLaunchTitle) { request_exit(0); }
KFUNC(XamLoaderTerminateTitle) { request_exit(0); }
KFUNC(XamGetExecutionId) {
    if (!g_execution_id) {
        g_execution_id = mem::heap_alloc(0x18);
        mem::w32(g_execution_id + 0x00, 0x46B8BE6B);  // media id
        mem::w32(g_execution_id + 0x04, 7);           // version
        mem::w32(g_execution_id + 0x08, 7);           // base version
        mem::w32(g_execution_id + 0x0C, g_module.title_id);
        mem::w8(g_execution_id + 0x10, 0);
        mem::w8(g_execution_id + 0x11, 0);
        mem::w8(g_execution_id + 0x12, 1);
        mem::w8(g_execution_id + 0x13, 1);
    }
    mem::w32(arg(ctx, 0), g_execution_id);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(XamGetSystemVersion) { ret(ctx, 0x20007645); }
KFUNC(XamAlloc) {
    // (flags, size, out_ptr)
    const uint32_t a = mem::heap_alloc(arg(ctx, 1));
    mem::w32(arg(ctx, 2), a);
    ret(ctx, a ? X_ERROR_SUCCESS : 8);
}
KFUNC(XamFree) {
    mem::heap_free(arg(ctx, 0));
    ret(ctx, X_ERROR_SUCCESS);
}
KFUNC(XGetAVPack) { ret(ctx, 6); }  // HDMI
KFUNC(XGetGameRegion) { ret(ctx, 0x00FF); }
KFUNC(XGetLanguage) { ret(ctx, uint32_t(cfg::get().language)); }
KFUNC(CurlOpenTitleBackingFile) { ret(ctx, X_ERROR_FUNCTION_FAILED); }

// ---------------------------------------------------------------------------------------------
// Voice / sessions
KFUNC(XamVoiceCreate) { ret(ctx, X_ERROR_ACCESS_DENIED); }
KFUNC(XamVoiceHeadsetPresent) { ret(ctx, 0); }
KFUNC(XamVoiceSubmitPacket) { ret(ctx, X_ERROR_ACCESS_DENIED); }
KFUNC(XamVoiceClose) { ret(ctx, 0); }
KFUNC(XamSessionCreateHandle) { ret(ctx, X_ERROR_FUNCTION_FAILED); }
KFUNC(XamSessionRefObjByHandle) { ret(ctx, X_ERROR_FUNCTION_FAILED); }

// ---------------------------------------------------------------------------------------------
// Network: the PC build is offline-only. Winsock calls fail with WSAENETDOWN.
static constexpr uint32_t kWsaNetDown = 10050;
static constexpr uint64_t kSocketError = 0xFFFFFFFFull;
KFUNC(NetDll_WSAStartup) {
    // (caller, version, WSADATA*)
    if (arg(ctx, 2)) memset(mem::host(arg(ctx, 2)), 0, 0x190);
    if (arg(ctx, 2)) mem::w16(arg(ctx, 2), 0x0202);
    ret(ctx, 0);
}
KFUNC(NetDll_WSACleanup) { ret(ctx, 0); }
KFUNC(NetDll_WSAGetLastError) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_WSACreateEvent) { ret(ctx, add_handle(std::make_shared<EventObject>(true, false))); }
KFUNC(NetDll_socket) { ret(ctx, kSocketError); }
KFUNC(NetDll_closesocket) { ret(ctx, 0); }
KFUNC(NetDll_shutdown) { ret(ctx, kSocketError); }
KFUNC(NetDll_ioctlsocket) { ret(ctx, kSocketError); }
KFUNC(NetDll_setsockopt) { ret(ctx, kSocketError); }
KFUNC(NetDll_getsockopt) { ret(ctx, kSocketError); }
KFUNC(NetDll_getsockname) { ret(ctx, kSocketError); }
KFUNC(NetDll_bind) { ret(ctx, kSocketError); }
KFUNC(NetDll_connect) { ret(ctx, kSocketError); }
KFUNC(NetDll_listen) { ret(ctx, kSocketError); }
KFUNC(NetDll_accept) { ret(ctx, kSocketError); }
KFUNC(NetDll_select) { ret(ctx, kSocketError); }
KFUNC(NetDll_recv) { ret(ctx, kSocketError); }
KFUNC(NetDll_recvfrom) { ret(ctx, kSocketError); }
KFUNC(NetDll_send) { ret(ctx, kSocketError); }
KFUNC(NetDll_sendto) { ret(ctx, kSocketError); }
KFUNC(NetDll_inet_addr) { ret(ctx, 0xFFFFFFFF); }
KFUNC(NetDll___WSAFDIsSet) { ret(ctx, 0); }
KFUNC(NetDll_XNetStartup) { ret(ctx, 0); }
KFUNC(NetDll_XNetCleanup) { ret(ctx, 0); }
KFUNC(NetDll_XNetRandom) {
    uint8_t* p = mem::host(arg(ctx, 1));
    for (uint32_t i = 0; i < arg(ctx, 2); i++) p[i] = uint8_t(rand());
    ret(ctx, 0);
}
KFUNC(NetDll_XNetCreateKey) { ret(ctx, 0); }
KFUNC(NetDll_XNetRegisterKey) { ret(ctx, 0); }
KFUNC(NetDll_XNetUnregisterKey) { ret(ctx, 0); }
KFUNC(NetDll_XNetXnAddrToInAddr) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetServerToInAddr) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetInAddrToXnAddr) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetInAddrToString) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetUnregisterInAddr) { ret(ctx, 0); }
KFUNC(NetDll_XNetXnAddrToMachineId) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetConnect) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetGetConnectStatus) { ret(ctx, 3); }  // XNET_CONNECT_STATUS_LOST
KFUNC(NetDll_XNetDnsLookup) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetDnsRelease) { ret(ctx, 0); }
KFUNC(NetDll_XNetQosListen) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetQosLookup) { ret(ctx, kWsaNetDown); }
KFUNC(NetDll_XNetQosRelease) { ret(ctx, 0); }
KFUNC(NetDll_XNetGetTitleXnAddr) {
    if (arg(ctx, 1)) memset(mem::host(arg(ctx, 1)), 0, 0x24);
    ret(ctx, 1);  // XNET_GET_XNADDR_NONE
}
KFUNC(NetDll_XNetGetEthernetLinkStatus) { ret(ctx, 0); }
