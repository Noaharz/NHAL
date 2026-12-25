/*
 * sys.stop_request – Windows.
 *   INTERRUPT, CLOSE    SetConsoleCtrlHandler (Strg+C/Strg+Pause, Konsolenfenster zu)
 *   LOGOFF, SHUTDOWN    unsichtbares Fenster auf eigenem Thread (WM_QUERYENDSESSION,
 *                       WM_ENDSESSION); Konsolen-Handler bekommen diese Ereignisse
 *                       nicht, sobald user32 geladen ist.
 * Bei CLOSE, LOGOFF und SHUTDOWN endet der Prozess, sobald der Handler
 * zurückkehrt. Er kehrt darum nicht zurück: Die App räumt in der Frist auf,
 * die Windows lässt, und beendet sich selbst.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nhal/features/sys/stop_request.h"
#include "nhal/nhal_backend.h"

#define CONSOLE_REASONS (NHAL_STOP_INTERRUPT | NHAL_STOP_CLOSE)
#define SESSION_REASONS (NHAL_STOP_LOGOFF | NHAL_STOP_SHUTDOWN)
#define SUPPORTED (CONSOLE_REASONS | SESSION_REASONS)

static volatile LONG g_pending;
static volatile LONG g_enabled;
static HANDLE g_event;
static bool g_console_handler;
static HANDLE g_window_thread;
static HWND g_window;
static CRITICAL_SECTION g_lock;

static void signal_reason(uint32_t reason) {
    InterlockedOr(&g_pending, (LONG)reason);
    SetEvent(g_event);
}

static BOOL WINAPI on_console(DWORD type) {
    uint32_t reason = 0;
    switch (type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT: reason = NHAL_STOP_INTERRUPT; break;
        case CTRL_CLOSE_EVENT: reason = NHAL_STOP_CLOSE; break;
        default: return FALSE;
    }
    if (!((uint32_t)g_enabled & reason)) return FALSE; /* Standard: Prozess endet */
    signal_reason(reason);
    if (reason == NHAL_STOP_CLOSE) Sleep(INFINITE); /* Rückkehr hieße: sofort beenden */
    return TRUE;
}

static LRESULT CALLBACK on_window(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_QUERYENDSESSION) {
        const uint32_t reason = (lp & ENDSESSION_LOGOFF) ? NHAL_STOP_LOGOFF : NHAL_STOP_SHUTDOWN;
        if ((uint32_t)g_enabled & reason) signal_reason(reason);
        return TRUE; /* nicht aufhalten */
    }
    if (msg == WM_ENDSESSION && wp) {
        const uint32_t reason = (lp & ENDSESSION_LOGOFF) ? NHAL_STOP_LOGOFF : NHAL_STOP_SHUTDOWN;
        if ((uint32_t)g_enabled & reason) {
            signal_reason(reason);
            Sleep(INFINITE); /* nach der Rückkehr endet die Sitzung samt Prozess */
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static DWORD WINAPI window_main(LPVOID ready) {
    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc = on_window;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"nhal_stop_request";
    RegisterClassW(&wc);
    /* Oberstes Fenster (kein HWND_MESSAGE): nur solche bekommen WM_QUERYENDSESSION. */
    g_window = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    SetEvent((HANDLE)ready);
    if (!g_window) return 1;
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DestroyWindow(g_window);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

static uint32_t sr_supported(void) { return SUPPORTED; }

static nhal_status sr_enable(uint32_t reasons) {
    if (!reasons) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reasons ist leer");
    if (reasons & ~(uint32_t)SUPPORTED)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Windows meldet nur INTERRUPT, CLOSE, LOGOFF und SHUTDOWN");
    EnterCriticalSection(&g_lock);
    nhal_status st = nhal_status_ok();
    if ((reasons & CONSOLE_REASONS) && !g_console_handler) {
        if (SetConsoleCtrlHandler(on_console, TRUE)) g_console_handler = true;
        else st = nhal_status_error(NHAL_ERR_IO, "SetConsoleCtrlHandler schlug fehl");
    }
    if (nhal_ok(st) && (reasons & SESSION_REASONS) && !g_window_thread) {
        HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_window_thread = ready ? CreateThread(NULL, 0, window_main, ready, 0, NULL) : NULL;
        if (g_window_thread) WaitForSingleObject(ready, INFINITE);
        if (ready) CloseHandle(ready);
        if (!g_window_thread || !g_window) {
            if (g_window_thread) {
                WaitForSingleObject(g_window_thread, INFINITE);
                CloseHandle(g_window_thread);
                g_window_thread = NULL;
            }
            st = nhal_status_error(NHAL_ERR_IO, "Unsichtbares Fenster für Abmelden/Herunterfahren ließ sich nicht anlegen");
        }
    }
    if (nhal_ok(st)) InterlockedOr(&g_enabled, (LONG)reasons);
    LeaveCriticalSection(&g_lock);
    return st;
}

static nhal_status sr_disable(uint32_t reasons) {
    if (reasons & ~(uint32_t)SUPPORTED)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Windows meldet nur INTERRUPT, CLOSE, LOGOFF und SHUTDOWN");
    InterlockedAnd(&g_enabled, ~(LONG)reasons); /* Handler bleiben, lehnen dann aber ab */
    return nhal_status_ok();
}

static nhal_status sr_take(uint32_t* reasons) {
    if (!reasons) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reasons fehlt");
    *reasons = (uint32_t)InterlockedExchange(&g_pending, 0);
    return nhal_status_ok();
}

static nhal_status sr_wait(uint64_t timeout_ns, uint32_t* reasons) {
    if (!reasons) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reasons fehlt");
    *reasons = 0;
    const ULONGLONG start = GetTickCount64();
    const ULONGLONG total_ms = timeout_ns == UINT64_MAX ? 0 : (timeout_ns + 999999u) / 1000000u;
    for (;;) {
        const uint32_t got = (uint32_t)InterlockedExchange(&g_pending, 0);
        if (got) {
            *reasons = got;
            return nhal_status_ok();
        }
        DWORD ms = INFINITE;
        if (timeout_ns != UINT64_MAX) {
            const ULONGLONG spent = GetTickCount64() - start;
            if (spent >= total_ms) return nhal_status_error(NHAL_ERR_BUSY, "Zeit um");
            const ULONGLONG left = total_ms - spent;
            ms = left >= INFINITE ? INFINITE - 1 : (DWORD)left;
        }
        WaitForSingleObject(g_event, ms);
    }
}

static nhal_status sr_init(const nhal_allocator* allocator) {
    (void)allocator;
    InitializeCriticalSection(&g_lock);
    g_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_event) {
        DeleteCriticalSection(&g_lock);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreateEvent schlug fehl");
    }
    g_pending = 0;
    g_enabled = 0;
    return nhal_status_ok();
}

static void sr_shutdown(void) {
    InterlockedExchange(&g_enabled, 0);
    if (g_console_handler) SetConsoleCtrlHandler(on_console, FALSE);
    g_console_handler = false;
    if (g_window_thread) {
        PostMessageW(g_window, WM_QUIT, 0, 0);
        WaitForSingleObject(g_window_thread, 2000);
        CloseHandle(g_window_thread);
        g_window_thread = NULL;
        g_window = NULL;
    }
    CloseHandle(g_event);
    g_event = NULL;
    DeleteCriticalSection(&g_lock);
}

static const nhal_sys_stop_request_v1 table = {
    sizeof(nhal_sys_stop_request_v1), sr_supported, sr_enable, sr_disable, sr_take, sr_wait,
};

const nhal_feature_impl nhal_impl_sys_stop_request = { 1u, sr_init, sr_shutdown, &table };
