// Game window, D3D11 presenter and the in-game settings overlay (F1 / Back+Start).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ui {

bool init(HINSTANCE instance);
void run();  // message + present loop; returns when the window is closed
bool overlay_open();
bool window_focused();
HWND window();

}  // namespace ui
