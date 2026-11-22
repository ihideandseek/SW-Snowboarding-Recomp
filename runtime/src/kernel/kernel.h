// High-level emulation of xboxkrnl.exe / xam.xex exports used by the title.
#pragma once
#include "ppc/ppc_context.h"
#include "../memory.h"
#include "../log.h"
#include "../xex_loader.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Every import is implemented as a guest-callable function named __imp__<Export>.
#define KFUNC(name) PPC_FUNC(__imp__##name)

namespace kernel {

// SWSBR_XTRACE=1: log XAM content/device/notification calls and file opens (development aid)
extern const bool g_xtrace;
#define XTRACE(...) do { if (kernel::g_xtrace) LOGI(__VA_ARGS__); } while (0)

// status codes
constexpr uint32_t X_STATUS_SUCCESS = 0x00000000;
constexpr uint32_t X_STATUS_PENDING = 0x00000103;
constexpr uint32_t X_STATUS_TIMEOUT = 0x00000102;
constexpr uint32_t X_STATUS_ABANDONED_WAIT_0 = 0x00000080;
constexpr uint32_t X_STATUS_NO_MORE_FILES = 0x80000006;
constexpr uint32_t X_STATUS_UNSUCCESSFUL = 0xC0000001;
constexpr uint32_t X_STATUS_NOT_IMPLEMENTED = 0xC0000002;
constexpr uint32_t X_STATUS_INVALID_HANDLE = 0xC0000008;
constexpr uint32_t X_STATUS_INVALID_PARAMETER = 0xC000000D;
constexpr uint32_t X_STATUS_NO_SUCH_FILE = 0xC000000F;
constexpr uint32_t X_STATUS_END_OF_FILE = 0xC0000011;
constexpr uint32_t X_STATUS_NO_MEMORY = 0xC0000017;
constexpr uint32_t X_STATUS_ACCESS_DENIED = 0xC0000022;
constexpr uint32_t X_STATUS_BUFFER_TOO_SMALL = 0xC0000023;
constexpr uint32_t X_STATUS_OBJECT_TYPE_MISMATCH = 0xC0000024;
constexpr uint32_t X_STATUS_OBJECT_NAME_INVALID = 0xC0000033;
constexpr uint32_t X_STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;
constexpr uint32_t X_STATUS_OBJECT_NAME_COLLISION = 0xC0000035;
constexpr uint32_t X_STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A;
constexpr uint32_t X_STATUS_SEMAPHORE_LIMIT_EXCEEDED = 0xC0000047;
constexpr uint32_t X_STATUS_MUTANT_NOT_OWNED = 0xC0000046;
constexpr uint32_t X_STATUS_FILE_IS_A_DIRECTORY = 0xC00000BA;
constexpr uint32_t X_STATUS_NOT_A_DIRECTORY = 0xC0000103;
constexpr uint32_t X_STATUS_NOT_FOUND = 0xC0000225;

constexpr uint32_t X_ERROR_SUCCESS = 0;
constexpr uint32_t X_ERROR_FILE_NOT_FOUND = 2;
constexpr uint32_t X_ERROR_ACCESS_DENIED = 5;
constexpr uint32_t X_ERROR_NO_MORE_FILES = 18;
constexpr uint32_t X_ERROR_INVALID_PARAMETER = 87;
constexpr uint32_t X_ERROR_INSUFFICIENT_BUFFER = 122;
constexpr uint32_t X_ERROR_ALREADY_EXISTS = 183;
constexpr uint32_t X_ERROR_IO_PENDING = 997;
constexpr uint32_t X_ERROR_DEVICE_NOT_CONNECTED = 1167;
constexpr uint32_t X_ERROR_NOT_FOUND = 1168;
constexpr uint32_t X_ERROR_CANCELLED = 1223;
constexpr uint32_t X_ERROR_FUNCTION_FAILED = 1627;

inline uint32_t arg(PPCContext& c, int i) { return c.r[3 + i].u32; }
inline uint64_t arg64(PPCContext& c, int i) { return c.r[3 + i].u64; }
inline void ret(PPCContext& c, uint64_t v) { c.r[3].u64 = v; }
inline std::string guest_cstr(uint32_t a, size_t max = 4096) {
    if (!a) return {};
    const char* p = (const char*)mem::host(a);
    return std::string(p, strnlen(p, max));
}
// ANSI_STRING { be16 Length; be16 MaximumLength; be32 Buffer; }
inline std::string ansi_string(uint32_t a) {
    if (!a) return {};
    const uint16_t len = mem::r16(a);
    const uint32_t buf = mem::r32(a + 4);
    if (!buf) return {};
    return std::string((const char*)mem::host(buf), len);
}

// ---- objects ----------------------------------------------------------------------------------
enum class ObjType { Event, Semaphore, Mutant, Timer, Thread, File, Notify, Enumerator, Other };

struct Object {
    explicit Object(ObjType t) : type(t) {}
    virtual ~Object() = default;
    ObjType type;
    uint32_t guest_object = 0;  // guest-visible dispatcher header (for ObReferenceObjectByHandle)
    virtual HANDLE wait_handle() { return nullptr; }
    // called after a successful wait (mutants record ownership)
    virtual void on_acquired() {}
};

struct EventObject : Object {
    EventObject(bool manual, bool initial);
    ~EventObject() override;
    HANDLE h;
    bool manual;
    HANDLE wait_handle() override { return h; }
    void set();
    void reset();
    void pulse();
};

struct SemaphoreObject : Object {
    SemaphoreObject(int32_t count, int32_t limit);
    ~SemaphoreObject() override;
    HANDLE h;
    HANDLE wait_handle() override { return h; }
};

struct MutantObject : Object {
    explicit MutantObject(bool owned);
    ~MutantObject() override;
    HANDLE h;
    HANDLE wait_handle() override { return h; }
};

struct TimerObject : Object {
    explicit TimerObject(bool manual);
    ~TimerObject() override;
    HANDLE h;
    HANDLE wait_handle() override { return h; }
};

struct ThreadObject;

// handle table
uint32_t add_handle(std::shared_ptr<Object> obj);
std::shared_ptr<Object> get_handle(uint32_t handle);
bool close_handle(uint32_t handle);
template <class T> std::shared_ptr<T> get_as(uint32_t handle) { return std::dynamic_pointer_cast<T>(get_handle(handle)); }

// Guest dispatcher objects referenced by pointer (KEVENT, KSEMAPHORE, ...)
std::shared_ptr<Object> object_from_guest(uint32_t guest_ptr);
uint32_t guest_object_for(const std::shared_ptr<Object>& obj, uint32_t type_byte);

// waits: returns NTSTATUS
uint32_t wait_single(Object* obj, uint32_t timeout_ptr, bool alertable);
uint32_t wait_multiple(std::vector<Object*>& objs, bool wait_all, uint32_t timeout_ptr, bool alertable);
DWORD timeout_ms(uint32_t timeout_ptr);

// ---- threads -------------------------------------------------------------------------------
struct ThreadObject : Object {
    ThreadObject() : Object(ObjType::Thread) {}
    ~ThreadObject() override;
    HANDLE h = nullptr;
    HANDLE resume_event = nullptr;
    PPCContext* ctx = nullptr;
    uint32_t id = 0;
    uint32_t kthread = 0, pcr = 0, stack_base = 0, stack_size = 0, tls_block = 0;
    uint32_t start_address = 0, start_context = 0, xapi_startup = 0;
    uint32_t exit_code = 0;
    int suspend_count = 0;
    uint32_t tls_values[256] = {};
    HANDLE wait_handle() override { return h; }
};

struct ThreadExit {
    uint32_t code;
};

ThreadObject* current_thread();
std::shared_ptr<ThreadObject> create_thread(uint32_t stack_size, uint32_t xapi_startup, uint32_t start_address,
                                            uint32_t start_context, bool suspended, bool system);
// Runs a guest function on the calling host thread using a scratch guest context (callbacks).
void call_guest(PPCContext& ctx, uint32_t address);
PPCContext* create_host_context(const char* name);  // context for runtime-owned threads (GPU, audio)

// ---- module / globals --------------------------------------------------------------------------
extern XexModule g_module;
extern uint32_t g_ldr_entry;           // guest LDR_DATA_TABLE_ENTRY of default.xex
extern uint32_t g_timestamp_bundle;    // KeTimeStampBundle
extern std::atomic<bool> g_shutdown;

void init(const XexModule& module);
void start_main_thread();
std::vector<std::pair<uint32_t, HANDLE>> thread_handles();
PPCContext* thread_context(uint32_t id);
void patch_import_variables();
uint64_t system_time_filetime();  // host time as Xbox FILETIME
void request_exit(uint32_t code);

// subsystems
void vfs_init();
std::wstring vfs_resolve(const std::string& guest_path, uint32_t root_handle = 0);
void vfs_add_link(const std::string& name, const std::wstring& host_dir);
void vfs_remove_link(const std::string& name);
std::wstring user_data_dir();

void video_init();
void audio_init();

// XOVERLAPPED completion helper
uint32_t complete_overlapped(uint32_t overlapped, uint32_t result, uint32_t length = 0, uint32_t extended = 0);

}  // namespace kernel
