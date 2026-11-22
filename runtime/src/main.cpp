// Shaun White Snowboarding - PC static recompilation runtime entry point.
#include "config.h"
#include "gpu/gpu.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "ui/ui.h"
#include "xex_loader.h"

#include <filesystem>
#include <timeapi.h>
#include <string>
#include <thread>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "mincore.lib")

void ppc_init_function_table();
namespace dbg { void sampler_thread(std::vector<std::pair<uint32_t, HANDLE>> (*)()); }

static void fatal(const std::string& msg) {
    LOGE("%s", msg.c_str());
    MessageBoxA(nullptr, msg.c_str(), "Shaun White Snowboarding (PC Recomp)", MB_ICONERROR);
}

namespace dbg {
std::string crash_stack(const CONTEXT* ctx);
void start_watch();
void install_param_log();
}

static LONG WINAPI crash_handler(EXCEPTION_POINTERS* ep) {
    const auto* rec = ep->ExceptionRecord;
    uintptr_t guest = 0;
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
        const uintptr_t a = rec->ExceptionInformation[1];
        if (a >= uintptr_t(mem::g_base) && a < uintptr_t(mem::g_base) + 0x100000000ull) guest = a - uintptr_t(mem::g_base);
    }
    LOGE("Unhandled exception %08lX at %p (guest address %08llX), host stack:%s", rec->ExceptionCode,
         rec->ExceptionAddress, (unsigned long long)guest, dbg::crash_stack(ep->ContextRecord).c_str());
    return EXCEPTION_CONTINUE_SEARCH;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdline, int) {
    cfg::load();
    std::wstring log_path = cfg::exe_dir() + L"\\swsbr.log";
    char log_a[MAX_PATH * 2];
    WideCharToMultiByte(CP_UTF8, 0, log_path.c_str(), -1, log_a, sizeof(log_a), nullptr, nullptr);
    logx::init(log_a);
    LOGI("Shaun White Snowboarding PC recomp starting");
    SetUnhandledExceptionFilter(crash_handler);
    timeBeginPeriod(1);

    const std::wstring xex = cfg::game_dir() + L"\\default.xex";
    if (!std::filesystem::exists(xex)) {
        fatal("Game files not found.\n\nRun SWSBR Launcher and point it at your disc image or extracted game folder.");
        return 1;
    }
    if (!mem::init()) {
        fatal("Could not reserve the 4 GB guest address space.");
        return 1;
    }
    XexModule module;
    std::string err;
    if (!xex_load(xex, module, err)) {
        fatal("Failed to load default.xex: " + err);
        return 1;
    }
    ppc_init_function_table();
    kernel::init(module);
    if (!ui::init(inst)) {
        fatal("Failed to initialise Direct3D 11.");
        return 1;
    }
    gpu::init();
    kernel::audio_init();
    kernel::start_main_thread();
    if (GetEnvironmentVariableW(L"SWSBR_SAMPLE", nullptr, 0)) std::thread(dbg::sampler_thread, &kernel::thread_handles).detach();
    dbg::start_watch();
    dbg::install_param_log();
    ui::run();
    LOGI("Window closed, exiting");
    kernel::g_shutdown = true;
    ExitProcess(0);
}
