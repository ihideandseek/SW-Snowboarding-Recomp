// Kernel objects, handles, waits, threads, TLS, critical sections and spinlocks.
#include "kernel.h"

#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#pragma comment(lib, "Synchronization.lib")

namespace kernel {

// ---------------------------------------------------------------------------------------------
// Object implementations
EventObject::EventObject(bool m, bool initial) : Object(ObjType::Event), manual(m) { h = CreateEventW(nullptr, m, initial, nullptr); }
EventObject::~EventObject() { CloseHandle(h); }
void EventObject::set() { SetEvent(h); }
void EventObject::reset() { ResetEvent(h); }
void EventObject::pulse() { SetEvent(h); if (manual) ResetEvent(h); }
SemaphoreObject::SemaphoreObject(int32_t c, int32_t l) : Object(ObjType::Semaphore) { h = CreateSemaphoreW(nullptr, c, l > 0 ? l : 0x7FFFFFFF, nullptr); }
SemaphoreObject::~SemaphoreObject() { CloseHandle(h); }
MutantObject::MutantObject(bool owned) : Object(ObjType::Mutant) { h = CreateMutexW(nullptr, owned, nullptr); }
MutantObject::~MutantObject() { CloseHandle(h); }
TimerObject::TimerObject(bool manual) : Object(ObjType::Timer) { h = CreateWaitableTimerW(nullptr, manual, nullptr); }
TimerObject::~TimerObject() { CloseHandle(h); }
ThreadObject::~ThreadObject() {
    if (h) CloseHandle(h);
    if (resume_event) CloseHandle(resume_event);
}

// ---------------------------------------------------------------------------------------------
// Handle table
static std::shared_mutex g_handle_lock;
static std::unordered_map<uint32_t, std::shared_ptr<Object>> g_handles;
static uint32_t g_next_handle = 0xF8000004;

uint32_t add_handle(std::shared_ptr<Object> obj) {
    std::unique_lock lk(g_handle_lock);
    const uint32_t h = g_next_handle;
    g_next_handle += 4;
    g_handles[h] = std::move(obj);
    return h;
}

std::shared_ptr<Object> get_handle(uint32_t handle) {
    if (handle == 0xFFFFFFFE) {  // NtCurrentThread
        ThreadObject* t = current_thread();
        std::shared_lock lk(g_handle_lock);
        for (auto& [k, v] : g_handles)
            if (v.get() == t) return v;
        return nullptr;
    }
    std::shared_lock lk(g_handle_lock);
    auto it = g_handles.find(handle);
    return it == g_handles.end() ? nullptr : it->second;
}

bool close_handle(uint32_t handle) {
    std::unique_lock lk(g_handle_lock);
    return g_handles.erase(handle) != 0;
}

// ---------------------------------------------------------------------------------------------
// Guest dispatcher objects
static std::mutex g_guest_obj_lock;
static std::unordered_map<uint32_t, std::shared_ptr<Object>> g_guest_objects;

// DISPATCHER_HEADER: u8 Type; u8 Absolute; u8 Size; u8 Inserted; be32 SignalState; LIST_ENTRY WaitList
std::shared_ptr<Object> object_from_guest(uint32_t p) {
    if (!p) return nullptr;
    std::lock_guard lk(g_guest_obj_lock);
    auto it = g_guest_objects.find(p);
    if (it != g_guest_objects.end()) return it->second;
    const uint8_t type = mem::r8(p);
    const int32_t signal = int32_t(mem::r32(p + 4));
    std::shared_ptr<Object> obj;
    switch (type) {
        case 0: obj = std::make_shared<EventObject>(true, signal != 0); break;
        case 1: obj = std::make_shared<EventObject>(false, signal != 0); break;
        case 2: obj = std::make_shared<MutantObject>(false); break;
        case 5: obj = std::make_shared<SemaphoreObject>(signal, int32_t(mem::r32(p + 0x10))); break;
        case 8: obj = std::make_shared<TimerObject>(true); break;
        case 9: obj = std::make_shared<TimerObject>(false); break;
        default:
            LOGW("Unknown dispatcher object type %u at %08X; treating as event", type, p);
            obj = std::make_shared<EventObject>(true, signal != 0);
            break;
    }
    obj->guest_object = p;
    g_guest_objects[p] = obj;
    return obj;
}

uint32_t guest_object_for(const std::shared_ptr<Object>& obj, uint32_t type_byte) {
    if (obj->guest_object) return obj->guest_object;
    const uint32_t p = mem::heap_alloc(0x40);
    mem::w8(p, uint8_t(type_byte));
    mem::w8(p + 2, 0x10);
    mem::w32(p + 8, p + 8);
    mem::w32(p + 12, p + 8);
    obj->guest_object = p;
    std::lock_guard lk(g_guest_obj_lock);
    g_guest_objects[p] = obj;
    return p;
}

static void forget_guest_object(uint32_t p) {
    std::lock_guard lk(g_guest_obj_lock);
    g_guest_objects.erase(p);
}

// ---------------------------------------------------------------------------------------------
// Waiting
DWORD timeout_ms(uint32_t timeout_ptr) {
    if (!timeout_ptr) return INFINITE;
    const int64_t t = int64_t(mem::r64(timeout_ptr));
    if (t < 0) return DWORD(std::min<int64_t>((-t) / 10000, 0xFFFFFFFE));
    if (t == 0) return 0;
    const int64_t now = int64_t(system_time_filetime());
    return t > now ? DWORD(std::min<int64_t>((t - now) / 10000, 0xFFFFFFFE)) : 0;
}

static uint32_t translate_wait(DWORD r, size_t count) {
    if (r == WAIT_TIMEOUT) return X_STATUS_TIMEOUT;
    if (r == WAIT_IO_COMPLETION) return 0xC0;  // STATUS_USER_APC
    if (r >= WAIT_ABANDONED_0 && r < WAIT_ABANDONED_0 + count) return X_STATUS_ABANDONED_WAIT_0 + (r - WAIT_ABANDONED_0);
    if (r < WAIT_OBJECT_0 + count) return r - WAIT_OBJECT_0;
    return X_STATUS_UNSUCCESSFUL;
}

uint32_t wait_single(Object* obj, uint32_t timeout_ptr, bool alertable) {
    if (!obj || !obj->wait_handle()) return X_STATUS_INVALID_HANDLE;
    const DWORD r = WaitForSingleObjectEx(obj->wait_handle(), timeout_ms(timeout_ptr), alertable);
    if (r == WAIT_OBJECT_0) obj->on_acquired();
    return translate_wait(r, 1);
}

uint32_t wait_multiple(std::vector<Object*>& objs, bool wait_all, uint32_t timeout_ptr, bool alertable) {
    HANDLE hs[MAXIMUM_WAIT_OBJECTS];
    const size_t n = std::min<size_t>(objs.size(), MAXIMUM_WAIT_OBJECTS);
    for (size_t i = 0; i < n; i++) {
        if (!objs[i] || !objs[i]->wait_handle()) return X_STATUS_INVALID_HANDLE;
        hs[i] = objs[i]->wait_handle();
    }
    const DWORD r = WaitForMultipleObjectsEx(DWORD(n), hs, wait_all, timeout_ms(timeout_ptr), alertable);
    return translate_wait(r, n);
}

// ---------------------------------------------------------------------------------------------
// Threads
static thread_local ThreadObject* t_current = nullptr;
static std::atomic<uint32_t> g_next_thread_id{1};
static std::mutex g_thread_list_lock;
static std::vector<std::shared_ptr<ThreadObject>> g_threads;

ThreadObject* current_thread() { return t_current; }

// X_KPCR (r13): +0x00 tls_ptr, +0x30 pcr self, +0x70 stack base, +0x74 stack limit, +0x100 current KTHREAD,
// +0x10C current cpu. X_KTHREAD: +0x14C thread id, +0x5C stack base, +0x60 stack limit.
static void setup_guest_thread(ThreadObject* t, uint32_t stack_size) {
    t->stack_size = std::max<uint32_t>((stack_size + 0xFFFF) & ~0xFFFFu, 0x40000);
    t->stack_base = mem::virtual_alloc(t->stack_size);
    t->pcr = mem::heap_alloc(0x2D8, 0x1000);
    t->kthread = mem::heap_alloc(0x400, 0x100);
    const XexModule& m = g_module;
    const uint32_t tls_bytes = m.tls_slots * 4 + ((m.tls_data_size + 15) & ~15u) + 16;
    t->tls_block = mem::heap_alloc(tls_bytes, 16);
    const uint32_t static_tls = t->tls_block + m.tls_slots * 4;
    if (m.tls_raw_address && m.tls_raw_size) memcpy(mem::host(static_tls), mem::host(m.tls_raw_address), m.tls_raw_size);
    mem::w32(t->pcr + 0x00, static_tls);
    mem::w32(t->pcr + 0x30, t->pcr);
    mem::w32(t->pcr + 0x70, t->stack_base + t->stack_size);
    mem::w32(t->pcr + 0x74, t->stack_base);
    mem::w32(t->pcr + 0x100, t->kthread);
    mem::w8(t->pcr + 0x10C, uint8_t(t->id % 6));
    mem::w8(t->kthread + 0x00, 6);  // ThreadObject
    mem::w32(t->kthread + 0x5C, t->stack_base + t->stack_size);
    mem::w32(t->kthread + 0x60, t->stack_base);
    mem::w32(t->kthread + 0x14C, t->id);
    t->ctx = static_cast<PPCContext*>(_aligned_malloc(sizeof(PPCContext), 64));
    memset(t->ctx, 0, sizeof(PPCContext));
    t->ctx->r[1].u64 = t->stack_base + t->stack_size - 0x100;
    t->ctx->r[13].u64 = t->pcr;
    t->ctx->msr = 0x9030;
    t->ctx->fpscr = 0;
    t->ctx->thread_id = t->id;
}

static DWORD WINAPI thread_main(LPVOID param) {
    auto* t = static_cast<ThreadObject*>(param);
    t_current = t;
    if (t->resume_event) WaitForSingleObject(t->resume_event, INFINITE);
    PPCContext& ctx = *t->ctx;
    _controlfp_s(nullptr, _RC_NEAR, _MCW_RC);
    _mm_setcsr(_mm_getcsr() | 0x8040);  // flush-to-zero / denormals-are-zero like Xenon VMX
    try {
        if (t->xapi_startup) {
            ctx.r[3].u64 = t->start_address;
            ctx.r[4].u64 = t->start_context;
            call_guest(ctx, t->xapi_startup);
        } else {
            ctx.r[3].u64 = t->start_context;
            call_guest(ctx, t->start_address);
        }
        t->exit_code = ctx.r[3].u32;
    } catch (const ThreadExit& e) {
        t->exit_code = e.code;
    }
    LOGI("Guest thread %u exited (%08X)", t->id, t->exit_code);
    return t->exit_code;
}

std::shared_ptr<ThreadObject> create_thread(uint32_t stack_size, uint32_t xapi_startup, uint32_t start_address,
                                            uint32_t start_context, bool suspended, bool system) {
    auto t = std::make_shared<ThreadObject>();
    t->id = g_next_thread_id++;
    t->xapi_startup = xapi_startup;
    t->start_address = start_address;
    t->start_context = start_context;
    setup_guest_thread(t.get(), stack_size);
    t->guest_object = t->kthread;
    if (suspended) {
        t->suspend_count = 1;
        t->resume_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    {
        std::lock_guard lk(g_thread_list_lock);
        g_threads.push_back(t);
    }
    // recompiled code uses the host stack for every guest call frame: give it plenty of room
    t->h = CreateThread(nullptr, 64 << 20, thread_main, t.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    LOGI("Created guest thread %u entry %08X ctx %08X%s", t->id, start_address, start_context, suspended ? " (suspended)" : "");
    return t;
}

void call_guest(PPCContext& ctx, uint32_t address) {
    // preserve LR so nested callbacks return correctly
    const uint64_t lr = ctx.lr;
    ctx.lr = 0;
    ppc_call_indirect(ctx, mem::g_base, address);
    ctx.lr = lr;
}

PPCContext* create_host_context(const char* name) {
    auto t = new ThreadObject();
    t->id = g_next_thread_id++;
    setup_guest_thread(t, 0x40000);
    t_current = t;
    LOGI("Host-side guest context '%s' = thread %u", name, t->id);
    return t->ctx;
}

PPCContext* thread_context(uint32_t id) {
    std::lock_guard lk(g_thread_list_lock);
    for (auto& t : g_threads)
        if (t->id == id) return t->ctx;
    return nullptr;
}

std::vector<std::pair<uint32_t, HANDLE>> thread_handles() {
    std::lock_guard lk(g_thread_list_lock);
    std::vector<std::pair<uint32_t, HANDLE>> out;
    for (auto& t : g_threads)
        if (t->h && WaitForSingleObject(t->h, 0) == WAIT_TIMEOUT) out.emplace_back(t->id, t->h);
    return out;
}

void start_main_thread() {
    auto t = create_thread(g_module.stack_size, 0, g_module.entry_point, 0, false, false);
    add_handle(t);
}

}  // namespace kernel

using namespace kernel;

// ---------------------------------------------------------------------------------------------
// Exports: threads
KFUNC(ExCreateThread) {
    // (handle_ptr, stack_size, thread_id_ptr, xapi_startup, start_address, start_context, creation_flags)
    const uint32_t handle_ptr = arg(ctx, 0), stack = arg(ctx, 1), id_ptr = arg(ctx, 2);
    const uint32_t flags = arg(ctx, 6);
    auto t = create_thread(stack ? stack : g_module.stack_size, arg(ctx, 3), arg(ctx, 4), arg(ctx, 5), flags & 1, false);
    const uint32_t h = add_handle(t);
    if (handle_ptr) mem::w32(handle_ptr, h);
    if (id_ptr) mem::w32(id_ptr, t->id);
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(ExTerminateThread) { throw ThreadExit{arg(ctx, 0)}; }

KFUNC(NtResumeThread) {
    auto t = get_as<ThreadObject>(arg(ctx, 0));
    if (!t) return ret(ctx, X_STATUS_INVALID_HANDLE);
    const uint32_t prev = t->suspend_count;
    if (t->suspend_count > 0 && --t->suspend_count == 0 && t->resume_event) SetEvent(t->resume_event);
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), prev);
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(KeResumeThread) {
    // takes a KTHREAD pointer
    std::lock_guard lk(g_thread_list_lock);
    for (auto& t : g_threads)
        if (t->kthread == arg(ctx, 0)) {
            const uint32_t prev = t->suspend_count;
            if (t->suspend_count > 0 && --t->suspend_count == 0 && t->resume_event) SetEvent(t->resume_event);
            return ret(ctx, prev);
        }
    ret(ctx, 0);
}

KFUNC(NtSuspendThread) {
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), 0);
    LOGW("NtSuspendThread ignored");
    ret(ctx, X_STATUS_SUCCESS);
}

KFUNC(KeSetAffinityThread) {
    // (kthread, affinity_mask, previous_mask_ptr). Titles index per-CPU data with the processor number in
    // the PCR (r13 + 0x10C), so the thread's "current processor" must follow its affinity.
    const uint32_t kthread = arg(ctx, 0), mask = arg(ctx, 1);
    uint32_t prev = 0x3F;
    std::lock_guard lk(g_thread_list_lock);
    for (auto& t : g_threads)
        if (t->kthread == kthread) {
            prev = 1u << mem::r8(t->pcr + 0x10C);
            unsigned long cpu = 0;
            if (mask && _BitScanForward(&cpu, mask & 0x3F)) {
                mem::w8(t->pcr + 0x10C, uint8_t(cpu));
                LOGT("Thread %u affinity %02X -> cpu %lu", t->id, mask, cpu);
                SetThreadIdealProcessor(t->h, DWORD(cpu));
            }
            break;
        }
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), prev);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(KeSetBasePriorityThread) { ret(ctx, 0); }
KFUNC(KeSetDisableBoostThread) { ret(ctx, 0); }
KFUNC(KeDelayExecutionThread) {
    // (processor_mode, alertable, interval_ptr)
    const DWORD ms = timeout_ms(arg(ctx, 2));
    if (ms == 0) SwitchToThread();
    else SleepEx(ms, arg(ctx, 1) != 0);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(NtYieldExecution) {
    SwitchToThread();
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(KeGetCurrentProcessType) { ret(ctx, 1); }

KFUNC(ObLookupThreadByThreadId) {
    std::lock_guard lk(g_thread_list_lock);
    for (auto& t : g_threads)
        if (t->id == arg(ctx, 0)) {
            mem::w32(arg(ctx, 1), t->kthread);
            return ret(ctx, X_STATUS_SUCCESS);
        }
    ret(ctx, X_STATUS_INVALID_PARAMETER);
}

// ---------------------------------------------------------------------------------------------
// Exports: TLS
static std::mutex g_tls_lock;
static uint64_t g_tls_bitmap[4] = {};

KFUNC(KeTlsAlloc) {
    std::lock_guard lk(g_tls_lock);
    for (uint32_t i = 0; i < 256; i++)
        if (!(g_tls_bitmap[i / 64] & (1ull << (i % 64)))) {
            g_tls_bitmap[i / 64] |= 1ull << (i % 64);
            return ret(ctx, i);
        }
    ret(ctx, 0xFFFFFFFF);
}
KFUNC(KeTlsFree) {
    std::lock_guard lk(g_tls_lock);
    const uint32_t i = arg(ctx, 0);
    if (i < 256) g_tls_bitmap[i / 64] &= ~(1ull << (i % 64));
    ret(ctx, 1);
}
KFUNC(KeTlsGetValue) {
    ThreadObject* t = current_thread();
    const uint32_t i = arg(ctx, 0);
    ret(ctx, (t && i < 256) ? t->tls_values[i] : 0);
}
KFUNC(KeTlsSetValue) {
    ThreadObject* t = current_thread();
    const uint32_t i = arg(ctx, 0);
    if (t && i < 256) t->tls_values[i] = arg(ctx, 1);
    ret(ctx, 1);
}

// ---------------------------------------------------------------------------------------------
// Exports: events / semaphores / mutants / timers
static uint32_t name_from_attributes(uint32_t obj_attr) { return obj_attr ? mem::r32(obj_attr + 4) : 0; }

static std::mutex g_named_lock;
static std::unordered_map<std::string, std::shared_ptr<Object>> g_named;

template <class T, class F>
static uint32_t create_named(uint32_t handle_ptr, uint32_t obj_attr, F make) {
    std::string name = ansi_string(name_from_attributes(obj_attr));
    std::shared_ptr<Object> obj;
    if (!name.empty()) {
        std::lock_guard lk(g_named_lock);
        auto it = g_named.find(name);
        if (it != g_named.end()) obj = it->second;
        else g_named[name] = obj = make();
    } else {
        obj = make();
    }
    mem::w32(handle_ptr, add_handle(obj));
    return X_STATUS_SUCCESS;
}

KFUNC(NtCreateEvent) {
    // (handle_ptr, obj_attr, event_type, initial_state)  event_type 0 = notification (manual)
    const bool manual = arg(ctx, 2) == 0, initial = arg(ctx, 3) != 0;
    ret(ctx, create_named<EventObject>(arg(ctx, 0), arg(ctx, 1), [&] { return std::make_shared<EventObject>(manual, initial); }));
}
KFUNC(NtSetEvent) {
    auto e = get_as<EventObject>(arg(ctx, 0));
    if (!e) return ret(ctx, X_STATUS_INVALID_HANDLE);
    e->set();
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), 0);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(NtClearEvent) {
    auto e = get_as<EventObject>(arg(ctx, 0));
    if (!e) return ret(ctx, X_STATUS_INVALID_HANDLE);
    e->reset();
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(KeSetEvent) {
    auto e = std::dynamic_pointer_cast<EventObject>(object_from_guest(arg(ctx, 0)));
    if (e) e->set();
    mem::w32(arg(ctx, 0) + 4, 1);
    ret(ctx, 0);
}
KFUNC(KeResetEvent) {
    auto e = std::dynamic_pointer_cast<EventObject>(object_from_guest(arg(ctx, 0)));
    if (e) e->reset();
    mem::w32(arg(ctx, 0) + 4, 0);
    ret(ctx, 0);
}

KFUNC(NtCreateSemaphore) {
    // (handle_ptr, obj_attr, initial_count, max_count)
    const int32_t c = int32_t(arg(ctx, 2)), l = int32_t(arg(ctx, 3));
    ret(ctx, create_named<SemaphoreObject>(arg(ctx, 0), arg(ctx, 1), [&] { return std::make_shared<SemaphoreObject>(c, l); }));
}
KFUNC(NtReleaseSemaphore) {
    auto s = get_as<SemaphoreObject>(arg(ctx, 0));
    if (!s) return ret(ctx, X_STATUS_INVALID_HANDLE);
    LONG prev = 0;
    if (!ReleaseSemaphore(s->h, LONG(arg(ctx, 1)), &prev)) return ret(ctx, X_STATUS_SEMAPHORE_LIMIT_EXCEEDED);
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), uint32_t(prev));
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(KeInitializeSemaphore) {
    const uint32_t p = arg(ctx, 0);
    mem::w8(p, 5);
    mem::w8(p + 2, 5);
    mem::w32(p + 4, arg(ctx, 1));
    mem::w32(p + 8, p + 8);
    mem::w32(p + 12, p + 8);
    mem::w32(p + 0x10, arg(ctx, 2));
    forget_guest_object(p);
    object_from_guest(p);
    ret(ctx, 0);
}
KFUNC(KeReleaseSemaphore) {
    // (semaphore, increment, adjustment, wait)
    auto s = std::dynamic_pointer_cast<SemaphoreObject>(object_from_guest(arg(ctx, 0)));
    LONG prev = 0;
    if (s) ReleaseSemaphore(s->h, LONG(arg(ctx, 2)), &prev);
    ret(ctx, uint32_t(prev));
}

KFUNC(NtCreateMutant) {
    const bool owned = arg(ctx, 2) != 0;
    ret(ctx, create_named<MutantObject>(arg(ctx, 0), arg(ctx, 1), [&] { return std::make_shared<MutantObject>(owned); }));
}
KFUNC(NtReleaseMutant) {
    auto m = get_as<MutantObject>(arg(ctx, 0));
    if (!m) return ret(ctx, X_STATUS_INVALID_HANDLE);
    ret(ctx, ReleaseMutex(m->h) ? X_STATUS_SUCCESS : X_STATUS_MUTANT_NOT_OWNED);
}

KFUNC(NtCreateTimer) {
    const bool manual = arg(ctx, 2) == 0;
    ret(ctx, create_named<TimerObject>(arg(ctx, 0), arg(ctx, 1), [&] { return std::make_shared<TimerObject>(manual); }));
}
KFUNC(NtSetTimerEx) {
    // (handle, due_time_ptr, apc_routine, apc_mode, apc_arg, resume, period_ms, prev_state_ptr)
    auto t = get_as<TimerObject>(arg(ctx, 0));
    if (!t) return ret(ctx, X_STATUS_INVALID_HANDLE);
    LARGE_INTEGER due;
    const int64_t d = int64_t(mem::r64(arg(ctx, 1)));
    // Xbox FILETIME epoch matches Windows (1601), relative values are negative 100ns units
    due.QuadPart = d;
    if (arg(ctx, 2)) LOGW("NtSetTimerEx: APC routines are not supported");
    SetWaitableTimer(t->h, &due, LONG(arg(ctx, 6)), nullptr, nullptr, FALSE);
    if (arg(ctx, 7)) mem::w32(arg(ctx, 7), 0);
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(NtCancelTimer) {
    auto t = get_as<TimerObject>(arg(ctx, 0));
    if (t) CancelWaitableTimer(t->h);
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), 0);
    ret(ctx, t ? X_STATUS_SUCCESS : X_STATUS_INVALID_HANDLE);
}

// ---------------------------------------------------------------------------------------------
// Exports: waits
KFUNC(NtWaitForSingleObjectEx) {
    // (handle, wait_mode, alertable, timeout_ptr)
    auto o = get_handle(arg(ctx, 0));
    ret(ctx, wait_single(o.get(), arg(ctx, 3), arg(ctx, 2) != 0));
}
KFUNC(NtWaitForMultipleObjectsEx) {
    // (count, handles_ptr, wait_type, wait_mode, alertable, timeout_ptr)
    const uint32_t n = arg(ctx, 0), hp = arg(ctx, 1);
    std::vector<std::shared_ptr<Object>> keep;
    std::vector<Object*> objs;
    for (uint32_t i = 0; i < n; i++) {
        keep.push_back(get_handle(mem::r32(hp + i * 4)));
        objs.push_back(keep.back().get());
    }
    ret(ctx, wait_multiple(objs, arg(ctx, 2) == 0, arg(ctx, 5), arg(ctx, 4) != 0));
}
KFUNC(KeWaitForSingleObject) {
    // (object, wait_reason, processor_mode, alertable, timeout_ptr)
    auto o = object_from_guest(arg(ctx, 0));
    ret(ctx, wait_single(o.get(), arg(ctx, 4), arg(ctx, 3) != 0));
}
KFUNC(KeWaitForMultipleObjects) {
    // (count, objects_ptr, wait_type, wait_reason, processor_mode, alertable, timeout_ptr, wait_blocks)
    const uint32_t n = arg(ctx, 0), op = arg(ctx, 1);
    std::vector<std::shared_ptr<Object>> keep;
    std::vector<Object*> objs;
    for (uint32_t i = 0; i < n; i++) {
        keep.push_back(object_from_guest(mem::r32(op + i * 4)));
        objs.push_back(keep.back().get());
    }
    ret(ctx, wait_multiple(objs, arg(ctx, 2) == 0, arg(ctx, 6), arg(ctx, 5) != 0));
}

// ---------------------------------------------------------------------------------------------
// Exports: handles & object manager
KFUNC(NtClose) { ret(ctx, close_handle(arg(ctx, 0)) ? X_STATUS_SUCCESS : X_STATUS_INVALID_HANDLE); }
KFUNC(NtDuplicateObject) {
    // (handle, out_handle_ptr, options)  options & 1 = close source
    auto o = get_handle(arg(ctx, 0));
    if (!o) return ret(ctx, X_STATUS_INVALID_HANDLE);
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), add_handle(o));
    if (arg(ctx, 2) & 1) close_handle(arg(ctx, 0));
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(ObReferenceObjectByHandle) {
    // (handle, object_type_ptr, out_object_ptr)
    auto o = get_handle(arg(ctx, 0));
    if (!o) return ret(ctx, X_STATUS_INVALID_HANDLE);
    uint32_t type = 0;
    switch (o->type) {
        case ObjType::Event: type = static_cast<EventObject*>(o.get())->manual ? 0 : 1; break;
        case ObjType::Mutant: type = 2; break;
        case ObjType::Semaphore: type = 5; break;
        case ObjType::Thread: type = 6; break;
        case ObjType::Timer: type = 8; break;
        default: type = 0; break;
    }
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), guest_object_for(o, type));
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(ObReferenceObject) { ret(ctx, 0); }
KFUNC(ObDereferenceObject) { ret(ctx, 0); }
KFUNC(ObOpenObjectByPointer) {
    auto o = object_from_guest(arg(ctx, 0));
    if (arg(ctx, 2)) mem::w32(arg(ctx, 2), add_handle(o));
    ret(ctx, X_STATUS_SUCCESS);
}
KFUNC(ObIsTitleObject) { ret(ctx, 1); }

// ---------------------------------------------------------------------------------------------
// Exports: critical sections (RTL_CRITICAL_SECTION, 28 bytes)
//  +0x00 DISPATCHER_HEADER (synchronization event)  +0x10 LockCount  +0x14 RecursionCount  +0x18 OwningThread
static inline uint32_t self_id() {
    ThreadObject* t = current_thread();
    return t ? t->kthread : (GetCurrentThreadId() | 0x80000000u);
}

static void cs_init(uint32_t cs, uint32_t spin) {
    mem::w8(cs, 1);
    mem::w8(cs + 2, uint8_t(spin));
    mem::w32(cs + 4, 0);
    mem::w32(cs + 8, cs + 8);
    mem::w32(cs + 12, cs + 8);
    mem::w32(cs + 0x10, 0xFFFFFFFF);
    mem::w32(cs + 0x14, 0);
    mem::w32(cs + 0x18, 0);
}

KFUNC(RtlInitializeCriticalSection) { cs_init(arg(ctx, 0), 0); }
KFUNC(RtlInitializeCriticalSectionAndSpinCount) {
    cs_init(arg(ctx, 0), std::min<uint32_t>(arg(ctx, 1), 255));
    ret(ctx, 1);
}

static void cs_enter(uint32_t cs) {
    const uint32_t me = _byteswap_ulong(self_id());
    volatile LONG* owner = reinterpret_cast<volatile LONG*>(mem::host(cs + 0x18));
    if (uint32_t(*owner) == me) {
        mem::w32(cs + 0x14, mem::r32(cs + 0x14) + 1);
        return;
    }
    int spins = 0;
    for (;;) {
        if (_InterlockedCompareExchange(owner, LONG(me), 0) == 0) break;
        if (++spins < 64) {
            _mm_pause();
            continue;
        }
        LONG seen = *owner;
        if (seen != 0) WaitOnAddress(owner, &seen, sizeof(LONG), 2);
    }
    mem::w32(cs + 0x14, 1);
    _InterlockedIncrement(reinterpret_cast<volatile LONG*>(mem::host(cs + 0x10)));
}

static void cs_leave(uint32_t cs) {
    const uint32_t rc = mem::r32(cs + 0x14);
    if (rc > 1) {
        mem::w32(cs + 0x14, rc - 1);
        return;
    }
    mem::w32(cs + 0x14, 0);
    _InterlockedDecrement(reinterpret_cast<volatile LONG*>(mem::host(cs + 0x10)));
    volatile LONG* owner = reinterpret_cast<volatile LONG*>(mem::host(cs + 0x18));
    _InterlockedExchange(owner, 0);
    WakeByAddressSingle((PVOID)owner);
}

KFUNC(RtlEnterCriticalSection) { cs_enter(arg(ctx, 0)); }
KFUNC(RtlLeaveCriticalSection) { cs_leave(arg(ctx, 0)); }
KFUNC(RtlTryEnterCriticalSection) {
    const uint32_t cs = arg(ctx, 0);
    const uint32_t me = _byteswap_ulong(self_id());
    volatile LONG* owner = reinterpret_cast<volatile LONG*>(mem::host(cs + 0x18));
    if (uint32_t(*owner) == me) {
        mem::w32(cs + 0x14, mem::r32(cs + 0x14) + 1);
        return ret(ctx, 1);
    }
    if (_InterlockedCompareExchange(owner, LONG(me), 0) == 0) {
        mem::w32(cs + 0x14, 1);
        return ret(ctx, 1);
    }
    ret(ctx, 0);
}

// ---------------------------------------------------------------------------------------------
// Exports: spinlocks / IRQL / critical regions
static thread_local uint32_t t_irql = 0;

static void spin_acquire(uint32_t lock) {
    volatile LONG* p = reinterpret_cast<volatile LONG*>(mem::host(lock));
    const LONG me = LONG(_byteswap_ulong(self_id()));
    while (_InterlockedCompareExchange(p, me, 0) != 0) _mm_pause();
}
static void spin_release(uint32_t lock) {
    _InterlockedExchange(reinterpret_cast<volatile LONG*>(mem::host(lock)), 0);
}

KFUNC(KfAcquireSpinLock) {
    spin_acquire(arg(ctx, 0));
    const uint32_t old = t_irql;
    t_irql = 2;
    ret(ctx, old);
}
KFUNC(KfReleaseSpinLock) {
    spin_release(arg(ctx, 0));
    t_irql = arg(ctx, 1);
}
KFUNC(KeAcquireSpinLockAtRaisedIrql) { spin_acquire(arg(ctx, 0)); }
KFUNC(KeReleaseSpinLockFromRaisedIrql) { spin_release(arg(ctx, 0)); }
KFUNC(KeTryToAcquireSpinLockAtRaisedIrql) {
    volatile LONG* p = reinterpret_cast<volatile LONG*>(mem::host(arg(ctx, 0)));
    ret(ctx, _InterlockedCompareExchange(p, LONG(_byteswap_ulong(self_id())), 0) == 0);
}
KFUNC(KeRaiseIrqlToDpcLevel) {
    const uint32_t old = t_irql;
    t_irql = 2;
    ret(ctx, old);
}
KFUNC(KfLowerIrql) { t_irql = arg(ctx, 0); }
KFUNC(KeEnterCriticalRegion) {}
KFUNC(KeLeaveCriticalRegion) {}
