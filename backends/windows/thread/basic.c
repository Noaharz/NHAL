/*
 * thread.basic – Windows (Win32-Threads, SRWLOCK, CONDITION_VARIABLE).
 * Namen über SetThreadDescription (Windows 10 1607+; ohne die Funktion bleibt
 * der Thread namenlos). sleep_ns rundet auf Millisekunden auf, außer ein
 * hochauflösender Wartezeitgeber ist verfügbar (Windows 10 1803+).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>

#include "nhal/features/thread/basic.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

static const nhal_allocator* g_alloc;

struct nhal_os_thread {
    HANDLE handle;
    DWORD id;
    nhal_thread_fn fn;
    void* user;
    int result;
    wchar_t name[16];
};

struct nhal_os_mutex {
    SRWLOCK lock;
};

struct nhal_os_cond {
    CONDITION_VARIABLE cv;
};

typedef HRESULT(WINAPI* set_description_fn)(HANDLE, PCWSTR);

static void* zalloc(size_t size) {
    void* p = g_alloc->alloc(g_alloc->user, size, 16);
    if (p) memset(p, 0, size);
    return p;
}

static void zfree(void* p, size_t size) {
    if (p) g_alloc->free(g_alloc->user, p, size);
}

static void set_name_w(const wchar_t* name) {
    static set_description_fn fn;
    static bool looked;
    if (!looked) {
        fn = (set_description_fn)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription");
        looked = true;
    }
    if (fn && name && name[0]) fn(GetCurrentThread(), name);
}

static void to_wide15(const char* name, wchar_t out[16]) {
    memset(out, 0, 16 * sizeof(wchar_t));
    if (!name) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, out, 16);
    if (n <= 0) {
        out[0] = 0;
        return;
    }
    out[15] = 0; /* wie Linux: höchstens 15 Zeichen */
}

static void th_set_name(const char* name) {
    wchar_t w[16];
    to_wide15(name, w);
    set_name_w(w);
}

static unsigned __stdcall trampoline(void* arg) {
    nhal_os_thread* t = (nhal_os_thread*)arg;
    set_name_w(t->name);
    t->result = t->fn(t->user);
    return 0;
}

static nhal_status th_create(nhal_thread_fn fn, void* user, const nhal_thread_desc* d, nhal_os_thread** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!fn) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "fn ist NULL");
    if (d && d->stack_size && d->stack_size < 65536u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "stack_size: 0 oder mindestens 64 KiB");
    nhal_os_thread* t = (nhal_os_thread*)zalloc(sizeof *t);
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Thread");
    t->fn = fn;
    t->user = user;
    if (d) to_wide15(d->name, t->name);
    const unsigned stack = d && d->stack_size ? (unsigned)(d->stack_size > 0x7fffffffu ? 0x7fffffffu : d->stack_size) : 0u;
    unsigned id = 0;
    const uintptr_t h = _beginthreadex(NULL, stack, trampoline, t, STACK_SIZE_PARAM_IS_A_RESERVATION, &id);
    if (!h) {
        zfree(t, sizeof *t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "_beginthreadex fehlgeschlagen");
    }
    t->handle = (HANDLE)h;
    t->id = id;
    *out = t;
    return nhal_status_ok();
}

static nhal_status th_join(nhal_os_thread* t, int* result) {
    if (!t) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Thread ist NULL");
    if (t->id == GetCurrentThreadId()) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Thread wartet auf sich selbst");
    WaitForSingleObject(t->handle, INFINITE);
    CloseHandle(t->handle);
    if (result) *result = t->result;
    zfree(t, sizeof *t);
    return nhal_status_ok();
}

/* Wie unter POSIX: ein kleiner Wächter wartet und gibt die Verwaltung frei. */
static unsigned __stdcall reaper(void* arg) {
    nhal_os_thread* t = (nhal_os_thread*)arg;
    WaitForSingleObject(t->handle, INFINITE);
    CloseHandle(t->handle);
    zfree(t, sizeof *t);
    return 0;
}

static void th_detach(nhal_os_thread* t) {
    if (!t) return;
    const uintptr_t r = _beginthreadex(NULL, 65536u, reaper, t, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (r) {
        CloseHandle((HANDLE)r);
    } else {
        CloseHandle(t->handle); /* kein Wächter: Verwaltung bleibt liegen */
    }
}

static uint64_t th_current_id(void) { return (uint64_t)GetCurrentThreadId(); }

static void th_sleep_ns(uint64_t ns) {
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)((ns + 99u) / 100u); /* relativ, in 100 ns */
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
        CloseHandle(timer);
        return;
    }
    const uint64_t ms = (ns + 999999u) / 1000000u;
    Sleep(ms > 0xFFFFFFFEu ? 0xFFFFFFFEu : (DWORD)ms);
}

static void th_yield(void) { SwitchToThread(); }

static uint32_t th_hardware(void) {
    const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (uint32_t)n : 1u;
}

static nhal_status mx_create(nhal_os_mutex** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = (nhal_os_mutex*)zalloc(sizeof **out);
    if (!*out) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Mutex");
    InitializeSRWLock(&(*out)->lock);
    return nhal_status_ok();
}

static void mx_destroy(nhal_os_mutex* m) { zfree(m, sizeof *m); }
static void mx_lock(nhal_os_mutex* m) { AcquireSRWLockExclusive(&m->lock); }
static bool mx_try_lock(nhal_os_mutex* m) { return TryAcquireSRWLockExclusive(&m->lock) != 0; }
static void mx_unlock(nhal_os_mutex* m) { ReleaseSRWLockExclusive(&m->lock); }

static nhal_status cv_create(nhal_os_cond** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = (nhal_os_cond*)zalloc(sizeof **out);
    if (!*out) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Bedingung");
    InitializeConditionVariable(&(*out)->cv);
    return nhal_status_ok();
}

static void cv_destroy(nhal_os_cond* c) { zfree(c, sizeof *c); }
static void cv_wait(nhal_os_cond* c, nhal_os_mutex* m) { SleepConditionVariableSRW(&c->cv, &m->lock, INFINITE, 0); }

static nhal_status cv_wait_ns(nhal_os_cond* c, nhal_os_mutex* m, uint64_t ns) {
    const uint64_t ms = (ns + 999999u) / 1000000u;
    if (SleepConditionVariableSRW(&c->cv, &m->lock, ms >= INFINITE ? INFINITE - 1u : (DWORD)ms, 0)) return nhal_status_ok();
    return GetLastError() == ERROR_TIMEOUT ? nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen") : nhal_status_ok();
}

static void cv_signal(nhal_os_cond* c) { WakeConditionVariable(&c->cv); }
static void cv_broadcast(nhal_os_cond* c) { WakeAllConditionVariable(&c->cv); }

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_thread_basic_v1 table = {
    sizeof(nhal_thread_basic_v1),
    th_create, th_join, th_detach, th_current_id, th_set_name, th_sleep_ns, th_yield, th_hardware,
    mx_create, mx_destroy, mx_lock, mx_try_lock, mx_unlock,
    cv_create, cv_destroy, cv_wait, cv_wait_ns, cv_signal, cv_broadcast,
};

const nhal_feature_impl nhal_impl_thread_basic = { 1u, feature_init, feature_shutdown, &table };
