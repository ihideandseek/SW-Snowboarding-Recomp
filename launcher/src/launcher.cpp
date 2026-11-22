// SWSBR Launcher: game-data setup (disc image extraction / folder selection), settings, and Play.
// Custom-drawn GDI interface, DPI aware.
#include "config.h"
#include "iso_extract.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "msimg32.lib")

namespace fs = std::filesystem;

namespace {

HWND g_hwnd;
HINSTANCE g_inst;
float g_dpi = 1.0f;
int g_w = 980, g_h = 640;
HFONT g_font_title, g_font_sub, g_font_body, g_font_small, g_font_button;
POINT g_mouse = {-1, -1};
bool g_mouse_down = false, g_clicked = false;
int g_hot = -1, g_active_drag = -1;

// extraction state
std::atomic<bool> g_extracting{false}, g_cancel{false};
std::atomic<uint64_t> g_done{0}, g_total{1};
std::mutex g_msg_lock;
std::wstring g_status_msg;
std::wstring g_current_file;

constexpr UINT WM_APP_DONE = WM_APP + 1;

int S(float v) { return int(std::lround(v * g_dpi)); }

COLORREF rgb(int r, int g, int b) { return RGB(r, g, b); }
const COLORREF kBg = rgb(12, 15, 22), kPanel = rgb(20, 25, 35), kPanel2 = rgb(27, 33, 46), kText = rgb(230, 235, 244),
               kDim = rgb(140, 150, 168), kAccent = rgb(64, 170, 255), kAccent2 = rgb(40, 120, 220), kWarn = rgb(255, 190, 90),
               kGood = rgb(110, 220, 140), kTrack = rgb(52, 58, 72);

HFONT make_font(int px, int weight) {
    return CreateFontW(-S(float(px)), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}
void make_fonts() {
    for (HFONT f : {g_font_title, g_font_sub, g_font_body, g_font_small, g_font_button})
        if (f) DeleteObject(f);
    g_font_title = make_font(30, FW_BOLD);
    g_font_sub = make_font(15, FW_SEMIBOLD);
    g_font_body = make_font(15, FW_NORMAL);
    g_font_small = make_font(13, FW_NORMAL);
    g_font_button = make_font(20, FW_BOLD);
}

// ---- drawing helpers -----------------------------------------------------------------------------
HDC g_dc;
void fill(int x, int y, int w, int h, COLORREF c) {
    RECT r = {x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(c);
    FillRect(g_dc, &r, b);
    DeleteObject(b);
}
void round_fill(int x, int y, int w, int h, int rad, COLORREF c, COLORREF border = CLR_INVALID) {
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, border == CLR_INVALID ? c : border);
    auto ob = SelectObject(g_dc, b);
    auto op = SelectObject(g_dc, p);
    RoundRect(g_dc, x, y, x + w, y + h, rad, rad);
    SelectObject(g_dc, ob);
    SelectObject(g_dc, op);
    DeleteObject(b);
    DeleteObject(p);
}
void gradient(int x, int y, int w, int h, COLORREF top, COLORREF bottom) {
    TRIVERTEX v[2] = {{x, y, COLOR16(GetRValue(top) << 8), COLOR16(GetGValue(top) << 8), COLOR16(GetBValue(top) << 8), 0},
                      {x + w, y + h, COLOR16(GetRValue(bottom) << 8), COLOR16(GetGValue(bottom) << 8), COLOR16(GetBValue(bottom) << 8), 0}};
    GRADIENT_RECT gr = {0, 1};
    GradientFill(g_dc, v, 2, &gr, 1, GRADIENT_FILL_RECT_V);
}
void text(int x, int y, const std::wstring& s, HFONT f, COLORREF c, UINT align = DT_LEFT, int w = 0, int h = 0) {
    SelectObject(g_dc, f);
    SetTextColor(g_dc, c);
    SetBkMode(g_dc, TRANSPARENT);
    RECT r = {x, y, x + (w ? w : 4000), y + (h ? h : 400)};
    DrawTextW(g_dc, s.c_str(), -1, &r, align | DT_NOPREFIX | (h ? DT_VCENTER | DT_SINGLELINE : 0) | (w ? DT_END_ELLIPSIS : 0));
}
int text_w(const std::wstring& s, HFONT f) {
    SelectObject(g_dc, f);
    SIZE sz;
    GetTextExtentPoint32W(g_dc, s.c_str(), int(s.size()), &sz);
    return sz.cx;
}

// ---- immediate-mode widgets ------------------------------------------------------------------------
int g_id = 0;
bool hover(int x, int y, int w, int h) { return g_mouse.x >= x && g_mouse.x < x + w && g_mouse.y >= y && g_mouse.y < y + h; }

bool button(int x, int y, int w, int h, const std::wstring& label, bool primary, bool enabled = true, HFONT font = nullptr) {
    const int id = g_id++;
    const bool hv = enabled && hover(x, y, w, h);
    if (hv) g_hot = id;
    COLORREF c = !enabled ? kPanel2 : primary ? (hv ? rgb(90, 185, 255) : kAccent) : (hv ? rgb(45, 53, 70) : kPanel2);
    round_fill(x, y, w, h, S(10), c, primary ? c : rgb(55, 63, 80));
    text(x, y, label, font ? font : g_font_sub, !enabled ? kDim : primary ? rgb(8, 16, 28) : kText, DT_CENTER, w, h);
    return hv && g_clicked;
}

bool toggle(int x, int y, int w, const std::wstring& label, bool& v) {
    const int id = g_id++;
    const int h = S(34);
    const bool hv = hover(x, y, w, h);
    if (hv) g_hot = id;
    text(x, y, label, g_font_body, kText, DT_LEFT, w - S(60), h);
    const int sx = x + w - S(46), sy = y + (h - S(22)) / 2;
    round_fill(sx, sy, S(46), S(22), S(22), v ? kAccent : kTrack);
    const int knob = v ? sx + S(26) : sx + S(3);
    round_fill(knob, sy + S(3), S(16), S(16), S(16), rgb(255, 255, 255));
    if (hv && g_clicked) {
        v = !v;
        return true;
    }
    return false;
}

bool choice(int x, int y, int w, const std::wstring& label, int& v, const std::vector<std::wstring>& opts) {
    const int id = g_id++;
    const int h = S(34);
    text(x, y, label, g_font_body, kText, DT_LEFT, w / 2, h);
    const int bx = x + w / 2, bw = w - w / 2;
    const bool hv = hover(bx, y + S(2), bw, h - S(4));
    if (hv) g_hot = id;
    round_fill(bx, y + S(2), bw, h - S(4), S(8), hv ? rgb(40, 48, 64) : kPanel2, rgb(55, 63, 80));
    v = std::clamp(v, 0, int(opts.size()) - 1);
    text(bx + S(30), y, opts[v], g_font_body, kText, DT_CENTER, bw - S(60), h);
    text(bx + S(10), y, L"‹", g_font_sub, kAccent, DT_LEFT, S(20), h);
    text(bx + bw - S(22), y, L"›", g_font_sub, kAccent, DT_LEFT, S(20), h);
    if (hv && g_clicked) {
        const int n = int(opts.size());
        v = (g_mouse.x < bx + bw / 3) ? (v + n - 1) % n : (v + 1) % n;
        return true;
    }
    return false;
}

bool slider(int x, int y, int w, const std::wstring& label, float& v, float lo, float hi, const wchar_t* fmt) {
    const int id = g_id++;
    const int h = S(34);
    text(x, y, label, g_font_body, kText, DT_LEFT, w / 2, h);
    const int bx = x + w / 2, bw = w - w / 2 - S(56), by = y + h / 2 - S(2);
    if (hover(bx - S(6), y, bw + S(12), h)) {
        g_hot = id;
        if (g_clicked) g_active_drag = id;
    }
    const float old = v;
    if (g_active_drag == id) {
        if (!g_mouse_down) g_active_drag = -1;
        else v = lo + (hi - lo) * std::clamp(float(g_mouse.x - bx) / float(bw), 0.0f, 1.0f);
    }
    const float t = (v - lo) / (hi - lo);
    round_fill(bx, by, bw, S(4), S(4), kTrack);
    round_fill(bx, by, std::max(S(4), int(bw * t)), S(4), S(4), kAccent);
    round_fill(bx + int(bw * t) - S(8), by - S(6), S(16), S(16), S(16), rgb(255, 255, 255));
    wchar_t buf[32];
    swprintf(buf, 32, fmt, v);
    text(bx + bw + S(12), y, buf, g_font_body, kDim, DT_LEFT, S(50), h);
    return v != old;
}

// ---- state -------------------------------------------------------------------------------------------
enum class Page { Display, Audio, Controls, Game };
Page g_page = Page::Display;
const int kRes[][2] = {{1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}};

bool game_found() { return fs::exists(cfg::game_dir() + L"\\default.xex"); }
bool exe_found() { return fs::exists(cfg::exe_dir() + L"\\SWSBR.exe"); }

std::wstring pick_file() {
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW ofn = {sizeof(ofn)};
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Xbox 360 disc images (*.iso)\0*.iso\0All files\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"Select your Shaun White Snowboarding disc image";
    return GetOpenFileNameW(&ofn) ? path : L"";
}

std::wstring pick_folder() {
    std::wstring result;
    IFileDialog* fd = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fd)))) {
        DWORD opts;
        fd->GetOptions(&opts);
        fd->SetOptions(opts | FOS_PICKFOLDERS);
        fd->SetTitle(L"Select the folder that contains default.xex");
        if (SUCCEEDED(fd->Show(g_hwnd))) {
            IShellItem* it;
            if (SUCCEEDED(fd->GetResult(&it))) {
                PWSTR p;
                if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                    result = p;
                    CoTaskMemFree(p);
                }
                it->Release();
            }
        }
        fd->Release();
    }
    return result;
}

void set_status(const std::wstring& s) {
    std::lock_guard lk(g_msg_lock);
    g_status_msg = s;
}

void start_extract(const std::wstring& iso) {
    const std::wstring out = cfg::exe_dir() + L"\\game";
    g_extracting = true;
    g_cancel = false;
    g_done = 0;
    g_total = 1;
    set_status(L"Extracting game files...");
    std::thread([iso, out] {
        const std::wstring err = iso_extract(iso, out, [](uint64_t d, uint64_t t, const std::wstring& f) {
            g_done = d;
            g_total = t;
            std::lock_guard lk(g_msg_lock);
            g_current_file = f;
        }, g_cancel);
        if (err.empty()) {
            cfg::get().game_path = out;
            cfg::save();
            set_status(L"Game files extracted.");
        } else {
            set_status(err);
        }
        g_extracting = false;
        PostMessageW(g_hwnd, WM_APP_DONE, 0, 0);
    }).detach();
}

void play() {
    cfg::save();
    const std::wstring exe = cfg::exe_dir() + L"\\SWSBR.exe";
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    std::wstring cmd = L"\"" + exe + L"\"";
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, cfg::exe_dir().c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        PostQuitMessage(0);
    } else {
        set_status(L"Could not start SWSBR.exe (error " + std::to_wstring(GetLastError()) + L").");
    }
}

// ---- main paint ----------------------------------------------------------------------------------
void paint(HDC dc) {
    g_dc = dc;
    g_id = 0;
    g_hot = -1;
    cfg::Settings& s = cfg::get();
    bool changed = false;
    fill(0, 0, g_w, g_h, kBg);

    // hero panel (left)
    const int hero_w = S(360);
    gradient(0, 0, hero_w, g_h, rgb(22, 56, 104), rgb(10, 14, 24));
    // stylised mountains
    {
        POINT back[] = {{0, g_h * 70 / 100}, {hero_w * 45 / 100, g_h * 52 / 100}, {hero_w, g_h * 64 / 100}, {hero_w, g_h}, {0, g_h}};
        HBRUSH b = CreateSolidBrush(rgb(30, 52, 92));
        HPEN p = CreatePen(PS_NULL, 0, 0);
        SelectObject(dc, b);
        SelectObject(dc, p);
        Polygon(dc, back, 5);
        DeleteObject(b);
        POINT snow[] = {{hero_w * 10 / 100, g_h * 82 / 100}, {hero_w * 62 / 100, g_h * 58 / 100}, {hero_w, g_h * 76 / 100},
                        {hero_w, g_h}, {0, g_h}, {0, g_h * 86 / 100}};
        b = CreateSolidBrush(rgb(225, 234, 248));
        SelectObject(dc, b);
        Polygon(dc, snow, 6);
        DeleteObject(b);
        DeleteObject(p);
    }
    text(S(32), S(40), L"SHAUN WHITE", g_font_title, kText);
    text(S(32), S(76), L"SNOWBOARDING", g_font_title, kText);
    text(S(34), S(118), L"PC Recomp Launcher", g_font_sub, rgb(150, 185, 230));

    // status card
    const int cy = S(170);
    round_fill(S(24), cy, hero_w - S(48), S(150), S(14), rgb(14, 20, 32), rgb(40, 56, 84));
    const bool found = game_found(), exe = exe_found();
    text(S(42), cy + S(16), L"GAME DATA", g_font_small, kDim);
    text(S(42), cy + S(36), found ? L"Ready" : L"Not set up", g_font_sub, found ? kGood : kWarn);
    text(S(42), cy + S(62), found ? cfg::game_dir() : L"Choose your disc image to extract it.", g_font_small, kDim, DT_LEFT,
         hero_w - S(84), 0);
    text(S(42), cy + S(92), L"RECOMPILED EXECUTABLE", g_font_small, kDim);
    text(S(42), cy + S(112), exe ? L"SWSBR.exe found" : L"SWSBR.exe missing - run build.ps1", g_font_small, exe ? kGood : kWarn);

    // PLAY
    const bool can_play = found && exe && !g_extracting;
    if (button(S(24), g_h - S(110), hero_w - S(48), S(64), L"PLAY", true, can_play, g_font_button)) play();

    // right side
    const int rx = hero_w + S(32), rw = g_w - rx - S(32);
    text(rx, S(28), L"Settings", g_font_title, kText);
    // tabs
    const wchar_t* tabs[] = {L"Display", L"Audio", L"Controls", L"Game"};
    int tx = rx;
    for (int i = 0; i < 4; i++) {
        const int w = text_w(tabs[i], g_font_sub) + S(28);
        const bool active = int(g_page) == i;
        const bool hv = hover(tx, S(78), w, S(34));
        if (hv && g_clicked) g_page = Page(i);
        if (active) round_fill(tx, S(78), w, S(34), S(10), rgb(30, 60, 96));
        else if (hv) round_fill(tx, S(78), w, S(34), S(10), kPanel2);
        text(tx, S(78), tabs[i], g_font_sub, active ? kText : kDim, DT_CENTER, w, S(34));
        tx += w + S(8);
    }
    round_fill(rx, S(124), rw, S(318), S(14), kPanel, rgb(36, 42, 56));
    const int ix = rx + S(20), iw = rw - S(40);
    int y = S(140);
    const int step = S(42);
    switch (g_page) {
        case Page::Display: {
            int mode = int(s.display_mode);
            if (choice(ix, y, iw, L"Display mode", mode, {L"Windowed", L"Borderless", L"Fullscreen"})) s.display_mode = cfg::DisplayMode(mode), changed = true;
            y += step;
            int res = 0;
            for (int i = 0; i < int(std::size(kRes)); i++)
                if (kRes[i][0] == s.window_width && kRes[i][1] == s.window_height) res = i;
            std::vector<std::wstring> names;
            for (auto& r : kRes) names.push_back(std::to_wstring(r[0]) + L" × " + std::to_wstring(r[1]));
            if (choice(ix, y, iw, L"Resolution", res, names)) s.window_width = kRes[res][0], s.window_height = kRes[res][1], changed = true;
            y += step;
            changed |= toggle(ix, y, iw, L"V-Sync", s.vsync);
            y += step;
            int fi = s.fps_limit == 30 ? 0 : s.fps_limit == 60 ? 1 : s.fps_limit == 120 ? 2 : s.fps_limit == 144 ? 3 : 4;
            if (choice(ix, y, iw, L"Frame rate limit", fi, {L"30", L"60", L"120", L"144", L"Unlimited"})) {
                const int v[] = {30, 60, 120, 144, 0};
                s.fps_limit = v[fi];
                changed = true;
            }
            y += step;
            int si = s.render_scale <= 50 ? 0 : s.render_scale <= 75 ? 1 : s.render_scale <= 100 ? 2 : s.render_scale <= 150 ? 3 : s.render_scale <= 200 ? 4 : 5;
            if (choice(ix, y, iw, L"Internal resolution", si, {L"50%", L"75%", L"100% (720p)", L"150% (1080p)", L"200% (1440p)", L"300% (4K)"})) {
                const int v[] = {50, 75, 100, 150, 200, 300};
                s.render_scale = v[si];
                changed = true;
            }
            y += step;
            int mi = s.msaa >= 4 ? 2 : s.msaa >= 2 ? 1 : 0;
            if (choice(ix, y, iw, L"Anti-aliasing", mi, {L"Off", L"2x MSAA", L"4x MSAA"})) {
                const int v[] = {1, 2, 4};
                s.msaa = v[mi];
                changed = true;
            }
            y += step;
            changed |= toggle(ix, y, iw, L"Show FPS counter", s.show_fps);
            break;
        }
        case Page::Audio: {
            float v = s.master_volume * 100;
            if (slider(ix, y, iw, L"Master volume", v, 0, 100, L"%.0f%%")) s.master_volume = v / 100, changed = true;
            y += step;
            changed |= toggle(ix, y, iw, L"Mute when the game window is unfocused", s.mute_when_unfocused);
            y += step + S(10);
            text(ix, y, L"XMA-compressed music and streams are not decoded yet in this build.", g_font_small, kWarn, DT_LEFT, iw, 0);
            break;
        }
        case Page::Controls: {
            changed |= toggle(ix, y, iw, L"Controller vibration", s.vibration);
            y += step;
            float dz = s.stick_deadzone * 100;
            if (slider(ix, y, iw, L"Stick dead zone", dz, 0, 60, L"%.0f%%")) s.stick_deadzone = dz / 100, changed = true;
            y += step;
            changed |= toggle(ix, y, iw, L"Invert camera Y axis", s.invert_camera_y);
            y += step;
            changed |= toggle(ix, y, iw, L"Keyboard controls", s.keyboard_controls);
            y += step + S(6);
            text(ix, y, L"Keyboard: WASD steer · Space jump · Q/E/R buttons · Ctrl/Shift triggers · Enter start · F1 settings",
                 g_font_small, kDim, DT_LEFT | DT_WORDBREAK, iw, 0);
            break;
        }
        case Page::Game: {
            const int ids[] = {1, 3, 4, 5, 6};
            int li = 0;
            for (int i = 0; i < 5; i++)
                if (ids[i] == s.language) li = i;
            if (choice(ix, y, iw, L"Language", li, {L"English", L"Deutsch", L"Français", L"Español", L"Italiano"})) s.language = ids[li], changed = true;
            y += step;
            changed |= toggle(ix, y, iw, L"Skip intro videos", s.skip_intro_videos);
            y += step + S(8);
            if (button(ix, y, S(190), S(36), L"Open save folder", false)) {
                const std::wstring d = cfg::exe_dir() + L"\\userdata";
                fs::create_directories(d);
                ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (button(ix + S(204), y, S(150), S(36), L"Open log", false)) {
                const std::wstring l = cfg::exe_dir() + L"\\swsbr.log";
                if (fs::exists(l)) ShellExecuteW(nullptr, L"open", l.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                else set_status(L"No log yet - start the game first.");
            }
            break;
        }
    }

    // game data row
    const int gy = S(462);
    round_fill(rx, gy, rw, S(126), S(14), kPanel, rgb(36, 42, 56));
    text(rx + S(20), gy + S(14), L"Game data", g_font_sub, kText);
    if (g_extracting) {
        const float t = float(double(g_done) / double(std::max<uint64_t>(g_total, 1)));
        round_fill(rx + S(20), gy + S(50), rw - S(150), S(10), S(10), kTrack);
        round_fill(rx + S(20), gy + S(50), std::max(S(10), int((rw - S(150)) * t)), S(10), S(10), kAccent);
        wchar_t pct[32];
        swprintf(pct, 32, L"%.0f%%", t * 100);
        text(rx + rw - S(120), gy + S(42), pct, g_font_sub, kText);
        std::wstring f;
        {
            std::lock_guard lk(g_msg_lock);
            f = g_current_file;
        }
        text(rx + S(20), gy + S(70), f, g_font_small, kDim, DT_LEFT, rw - S(150), 0);
        if (button(rx + rw - S(120), gy + S(76), S(100), S(34), L"Cancel", false)) g_cancel = true;
    } else {
        if (button(rx + S(20), gy + S(48), S(230), S(40), L"Extract from disc image…", !game_found())) {
            const std::wstring iso = pick_file();
            if (!iso.empty()) start_extract(iso);
        }
        if (button(rx + S(262), gy + S(48), S(210), S(40), L"Use extracted folder…", false)) {
            const std::wstring dir = pick_folder();
            if (!dir.empty()) {
                if (fs::exists(dir + L"\\default.xex")) {
                    s.game_path = dir;
                    changed = true;
                    set_status(L"Game folder set.");
                } else {
                    set_status(L"That folder has no default.xex.");
                }
            }
        }
        std::wstring msg;
        {
            std::lock_guard lk(g_msg_lock);
            msg = g_status_msg;
        }
        text(rx + S(20), gy + S(96), msg, g_font_small, kDim, DT_LEFT, rw - S(40), 0);
    }
    if (changed) cfg::save();
    SetCursor(LoadCursorW(nullptr, g_hot >= 0 ? IDC_HAND : IDC_ARROW));
}

LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            HDC mdc = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, g_w, g_h);
            auto old = SelectObject(mdc, bmp);
            paint(mdc);
            g_clicked = false;
            BitBlt(dc, 0, 0, g_w, g_h, mdc, 0, 0, SRCCOPY);
            SelectObject(mdc, old);
            DeleteObject(bmp);
            DeleteDC(mdc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            g_w = LOWORD(lp);
            g_h = HIWORD(lp);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE:
            g_mouse = {short(LOWORD(lp)), short(HIWORD(lp))};
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN:
            SetCapture(h);
            g_mouse_down = true;
            g_clicked = true;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            g_mouse_down = false;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) return TRUE;
            break;
        case WM_TIMER:
            if (g_extracting) InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_APP_DONE:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_DPICHANGED: {
            g_dpi = HIWORD(wp) / 96.0f;
            make_fonts();
            const RECT* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMinTrackSize = {S(980), S(660)};
            return 0;
        }
        case WM_DESTROY:
            if (g_extracting) g_cancel = true;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    cfg::load();
    // game data next to the launcher is picked up automatically
    if (cfg::get().game_path.empty() || !fs::exists(cfg::game_dir() + L"\\default.xex")) {
        const std::wstring local = cfg::exe_dir() + L"\\game";
        if (fs::exists(local + L"\\default.xex")) cfg::get().game_path = local;
    }
    g_dpi = GetDpiForSystem() / 96.0f;
    make_fonts();
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"SWSBRLauncher";
    RegisterClassExW(&wc);
    const DWORD style = WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX;
    RECT r = {0, 0, S(980), S(660)};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, UINT(g_dpi * 96));
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Shaun White Snowboarding - PC Recomp Launcher", style, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    g_dpi = GetDpiForWindow(g_hwnd) / 96.0f;
    make_fonts();
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    ShowWindow(g_hwnd, show);
    SetTimer(g_hwnd, 1, 100, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    cfg::save();
    return 0;
}
