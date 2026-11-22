// Persistent settings shared by the game runtime and the launcher (swsbr.ini next to the executables).
#pragma once
#include <string>

namespace cfg {

enum class DisplayMode : int { Windowed = 0, Borderless = 1, Fullscreen = 2 };
enum class Aspect : int { Auto = 0, Wide16x9 = 1, Standard4x3 = 2, Stretch = 3 };

struct Settings {
    // display
    int window_width = 1280;
    int window_height = 720;
    DisplayMode display_mode = DisplayMode::Windowed;
    bool vsync = true;
    int fps_limit = 60;          // 0 = unlimited
    Aspect aspect = Aspect::Auto;
    int render_scale = 100;      // percent of 1280x720 internal resolution
    int msaa = 1;                // 1, 2, 4
    int anisotropy = 1;          // 1..16
    float brightness = 1.0f;     // output gamma multiplier
    bool show_fps = false;
    // audio
    float master_volume = 1.0f;
    float music_volume = 1.0f;
    float effects_volume = 1.0f;
    bool mute_when_unfocused = true;
    // input
    bool vibration = true;
    float stick_deadzone = 0.24f;
    bool keyboard_controls = true;
    bool invert_camera_y = false;
    // game
    int language = 1;            // Xbox language id: 1 en, 3 de, 4 fr, 5 es, 6 it
    bool skip_intro_videos = false;
    std::wstring game_path;      // folder that holds default.xex (empty = <exe dir>\game)
    // system
    bool pause_when_unfocused = false;
    bool log_kernel_calls = false;
};

Settings& get();
std::wstring ini_path();
std::wstring exe_dir();
std::wstring game_dir();
void load();
void save();

const char* language_name(int id);

}  // namespace cfg
