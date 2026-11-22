#pragma once
#include <cstdarg>

namespace logx {
void init(const char* path);
void write(char level, const char* fmt, ...);
}  // namespace logx

#define LOGI(...) logx::write('I', __VA_ARGS__)
#define LOGW(...) logx::write('W', __VA_ARGS__)
#define LOGE(...) logx::write('E', __VA_ARGS__)
#ifdef SWSBR_TRACE_KERNEL
#define LOGT(...) logx::write('T', __VA_ARGS__)
#else
#define LOGT(...) ((void)0)
#endif
