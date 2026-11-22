#include "log.h"
#include <cstdio>
#include <share.h>
#include <mutex>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace logx {
static FILE* g_file = nullptr;
static std::mutex g_lock;
static LARGE_INTEGER g_start, g_freq;

void init(const char* path) {
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_start);
    g_file = _fsopen(path, "w", _SH_DENYNO);
}

void write(char level, const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double t = double(now.QuadPart - g_start.QuadPart) / double(g_freq.QuadPart);
    std::lock_guard lk(g_lock);
    char line[2200];
    snprintf(line, sizeof(line), "[%9.3f] %c %5lu  %s\n", t, level, GetCurrentThreadId(), buf);
    fputs(line, stdout);
    if (g_file) {
        fputs(line, g_file);
        fflush(g_file);
    }
    OutputDebugStringA(line);
}
}  // namespace logx
