#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>

namespace cfg {

static Settings g_settings;

Settings& get() { return g_settings; }

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf);
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::wstring ini_path() { return exe_dir() + L"\\swsbr.ini"; }

std::wstring game_dir() {
    if (!g_settings.game_path.empty()) return g_settings.game_path;
    return exe_dir() + L"\\game";
}

const char* language_name(int id) {
    switch (id) {
        case 1: return "English";
        case 3: return "Deutsch";
        case 4: return "Francais";
        case 5: return "Espanol";
        case 6: return "Italiano";
        default: return "English";
    }
}

namespace {
const wchar_t* kSection = L"swsbr";

int geti(const wchar_t* key, int def) { return int(GetPrivateProfileIntW(kSection, key, def, ini_path().c_str())); }
bool getb(const wchar_t* key, bool def) { return geti(key, def ? 1 : 0) != 0; }
float getf(const wchar_t* key, float def) {
    wchar_t buf[64];
    GetPrivateProfileStringW(kSection, key, L"", buf, 64, ini_path().c_str());
    return buf[0] ? float(_wtof(buf)) : def;
}
std::wstring gets(const wchar_t* key) {
    wchar_t buf[1024];
    GetPrivateProfileStringW(kSection, key, L"", buf, 1024, ini_path().c_str());
    return buf;
}
void puti(const wchar_t* key, int v) { WritePrivateProfileStringW(kSection, key, std::to_wstring(v).c_str(), ini_path().c_str()); }
void putf(const wchar_t* key, float v) {
    wchar_t buf[64];
    swprintf(buf, 64, L"%.3f", v);
    WritePrivateProfileStringW(kSection, key, buf, ini_path().c_str());
}
void puts_(const wchar_t* key, const std::wstring& v) { WritePrivateProfileStringW(kSection, key, v.c_str(), ini_path().c_str()); }
template <class T> T clampv(T v, T lo, T hi) { return v < lo ? lo : v > hi ? hi : v; }
}  // namespace

void load() {
    Settings& s = g_settings;
    const Settings d;
    s.window_width = clampv(geti(L"window_width", d.window_width), 640, 7680);
    s.window_height = clampv(geti(L"window_height", d.window_height), 360, 4320);
    s.display_mode = DisplayMode(clampv(geti(L"display_mode", int(d.display_mode)), 0, 2));
    s.vsync = getb(L"vsync", d.vsync);
    s.fps_limit = clampv(geti(L"fps_limit", d.fps_limit), 0, 360);
    s.aspect = Aspect(clampv(geti(L"aspect", int(d.aspect)), 0, 3));
    s.render_scale = clampv(geti(L"render_scale", d.render_scale), 50, 400);
    s.msaa = clampv(geti(L"msaa", d.msaa), 1, 8);
    s.anisotropy = clampv(geti(L"anisotropy", d.anisotropy), 1, 16);
    s.brightness = clampv(getf(L"brightness", d.brightness), 0.5f, 2.0f);
    s.show_fps = getb(L"show_fps", d.show_fps);
    s.master_volume = clampv(getf(L"master_volume", d.master_volume), 0.0f, 1.0f);
    s.music_volume = clampv(getf(L"music_volume", d.music_volume), 0.0f, 1.0f);
    s.effects_volume = clampv(getf(L"effects_volume", d.effects_volume), 0.0f, 1.0f);
    s.mute_when_unfocused = getb(L"mute_when_unfocused", d.mute_when_unfocused);
    s.vibration = getb(L"vibration", d.vibration);
    s.stick_deadzone = clampv(getf(L"stick_deadzone", d.stick_deadzone), 0.0f, 0.9f);
    s.keyboard_controls = getb(L"keyboard_controls", d.keyboard_controls);
    s.invert_camera_y = getb(L"invert_camera_y", d.invert_camera_y);
    s.language = geti(L"language", d.language);
    s.skip_intro_videos = getb(L"skip_intro_videos", d.skip_intro_videos);
    s.game_path = gets(L"game_path");
    s.pause_when_unfocused = getb(L"pause_when_unfocused", d.pause_when_unfocused);
    s.log_kernel_calls = getb(L"log_kernel_calls", d.log_kernel_calls);
}

void save() {
    const Settings& s = g_settings;
    puti(L"window_width", s.window_width);
    puti(L"window_height", s.window_height);
    puti(L"display_mode", int(s.display_mode));
    puti(L"vsync", s.vsync);
    puti(L"fps_limit", s.fps_limit);
    puti(L"aspect", int(s.aspect));
    puti(L"render_scale", s.render_scale);
    puti(L"msaa", s.msaa);
    puti(L"anisotropy", s.anisotropy);
    putf(L"brightness", s.brightness);
    puti(L"show_fps", s.show_fps);
    putf(L"master_volume", s.master_volume);
    putf(L"music_volume", s.music_volume);
    putf(L"effects_volume", s.effects_volume);
    puti(L"mute_when_unfocused", s.mute_when_unfocused);
    puti(L"vibration", s.vibration);
    putf(L"stick_deadzone", s.stick_deadzone);
    puti(L"keyboard_controls", s.keyboard_controls);
    puti(L"invert_camera_y", s.invert_camera_y);
    puti(L"language", s.language);
    puti(L"skip_intro_videos", s.skip_intro_videos);
    puts_(L"game_path", s.game_path);
    puti(L"pause_when_unfocused", s.pause_when_unfocused);
    puti(L"log_kernel_calls", s.log_kernel_calls);
}

}  // namespace cfg
