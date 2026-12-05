/*
 * sys.crash_report – Windows: SetUnhandledExceptionFilter.
 *
 * Der Filter schreibt den Bericht mit Win32-Aufrufen ohne Heap (CreateFileW,
 * WriteFile, eigene Zahlenformatierung) und gibt dann an den vorher
 * installierten Filter weiter; ohne ihn endet das Programm wie ohne NHAL
 * (Windows-Fehlerberichterstattung). Der Stack-Abzug nennt je Rahmen Modul
 * und Versatz (RtlCaptureStackBackTrace, ohne Symbole). Bei Ausnahmen liegt
 * daneben ein Minidump (<name>.dmp, MiniDumpWriteDump aus dbghelp.dll, die
 * install() vorab lädt); der Bericht nennt ihn in der Zeile "minidump:".
 * Ein Stapelüberlauf läuft auf einem eigenen Thread, weil auf dem
 * übergelaufenen Stack kein Platz mehr ist.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nhal/features/sys/crash_report.h"
#include "nhal/nhal_backend.h"

#include <dbghelp.h>
#include <stdio.h>
#include <string.h>

typedef BOOL(WINAPI* dump_fn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                              PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

static struct {
    bool installed;
    wchar_t dir[512];
    char app[49];
    char version[64];
    LPTOP_LEVEL_EXCEPTION_FILTER old;
    volatile LONG in_handler;
    volatile LONG sequence;
    dump_fn dump;        /* NULL ohne dbghelp.dll */
    DWORD crash_thread;  /* Thread der Ausnahme (für den Dump vom Hilfs-Thread aus) */
    volatile LONG no_dump; /* set_core_dump(OFF) */
} S;

static size_t cat(char* dst, size_t at, size_t cap, const char* s) {
    while (*s && at + 1 < cap) dst[at++] = *s++;
    dst[at < cap ? at : cap - 1] = '\0';
    return at;
}

static size_t cat_u64(char* dst, size_t at, size_t cap, uint64_t v) {
    char t[24];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n && at + 1 < cap) dst[at++] = t[--n];
    dst[at < cap ? at : cap - 1] = '\0';
    return at;
}

static size_t cat_hex(char* dst, size_t at, size_t cap, uint64_t v) {
    static const char d[] = "0123456789abcdef";
    at = cat(dst, at, cap, "0x");
    char t[16];
    int n = 0;
    do {
        t[n++] = d[v & 15u];
        v >>= 4;
    } while (v);
    while (n && at + 1 < cap) dst[at++] = t[--n];
    dst[at < cap ? at : cap - 1] = '\0';
    return at;
}

static void put(HANDLE f, const char* s) {
    DWORD w;
    WriteFile(f, s, (DWORD)strlen(s), &w, NULL);
}

static uint64_t unix_time(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return t / 10000000u - 11644473600u;
}

static const char* code_name(DWORD c) {
    switch (c) {
    case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION (SIGSEGV)";
    case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR (SIGBUS)";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT (SIGBUS)";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION (SIGILL)";
    case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION (SIGILL)";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO (SIGFPE)";
    case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
    case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
    default: return "unbekannte Ausnahme";
    }
}

static void module_of(void* addr, char* out, size_t cap, uint64_t* offset) {
    HMODULE m = NULL;
    out[0] = '\0';
    *offset = (uint64_t)(uintptr_t)addr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &m))
        return;
    wchar_t w[MAX_PATH];
    const DWORD n = GetModuleFileNameW(m, w, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    const wchar_t* base = wcsrchr(w, L'\\');
    base = base ? base + 1 : w;
    if (!WideCharToMultiByte(CP_UTF8, 0, base, -1, out, (int)cap, NULL, NULL)) out[0] = '\0';
    *offset = (uint64_t)((uintptr_t)addr - (uintptr_t)m);
}

/* Minidump für die Ausnahme ep nach p (Endung .txt wird zu .dmp); true = geschrieben. */
static bool write_dump(const wchar_t* report, EXCEPTION_POINTERS* ep) {
    if (!S.dump || !ep || S.no_dump) return false;
    wchar_t p[600];
    wcsncpy(p, report, 599);
    p[599] = 0;
    const size_t n = wcslen(p);
    if (n < 4) return false;
    wcscpy(p + n - 4, L".dmp");
    const HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    MINIDUMP_EXCEPTION_INFORMATION mei;
    mei.ThreadId = S.crash_thread ? S.crash_thread : GetCurrentThreadId();
    mei.ExceptionPointers = ep;
    mei.ClientPointers = FALSE;
    const BOOL ok = S.dump(GetCurrentProcess(), GetCurrentProcessId(), f,
                           (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithThreadInfo), &mei, NULL, NULL);
    CloseHandle(f);
    if (!ok) DeleteFileW(p);
    return ok != FALSE;
}

static int write_file(const char* reason, uint64_t address, bool with_address, void* const* frames, unsigned count,
                      char* path, size_t cap, EXCEPTION_POINTERS* ep) {
    wchar_t p[600];
    char name[160];
    size_t at = cat(name, 0, sizeof name, S.app);
    at = cat(name, at, sizeof name, "-crash-");
    at = cat_u64(name, at, sizeof name, unix_time());
    at = cat(name, at, sizeof name, "-");
    at = cat_u64(name, at, sizeof name, GetCurrentProcessId());
    at = cat(name, at, sizeof name, "-");
    at = cat_u64(name, at, sizeof name, (uint64_t)InterlockedIncrement(&S.sequence));
    cat(name, at, sizeof name, ".txt");
    wchar_t wname[160];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 160)) return -1;
    _snwprintf(p, 600, L"%ls\\%ls", S.dir, wname);
    p[599] = 0;
    const HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    char line[512];
    put(f, "NHAL-Absturzbericht\r\napp: ");
    put(f, S.app);
    if (S.version[0]) {
        put(f, " ");
        put(f, S.version);
    }
    at = cat(line, 0, sizeof line, "\r\nzeit: ");
    at = cat_u64(line, at, sizeof line, unix_time());
    at = cat(line, at, sizeof line, " (Unix)\r\nprozess: ");
    at = cat_u64(line, at, sizeof line, GetCurrentProcessId());
    cat(line, at, sizeof line, "\r\ngrund: ");
    put(f, line);
    put(f, reason);
    if (with_address) {
        at = cat(line, 0, sizeof line, "\r\nadresse: ");
        cat_hex(line, at, sizeof line, address);
        put(f, line);
    }
    if (write_dump(p, ep)) {
        at = cat(line, 0, sizeof line, "\r\nminidump: ");
        at = cat(line, at, sizeof line, name);
        if (at >= 4) cat(line, at - 4, sizeof line, ".dmp");
        put(f, line);
    }
    put(f, "\r\nstack:\r\n");
    void* own[62];
    if (!frames) {
        count = RtlCaptureStackBackTrace(1, 62, own, NULL);
        frames = own;
    }
    for (unsigned i = 0; i < count; ++i) {
        char mod[200];
        uint64_t off;
        module_of(frames[i], mod, sizeof mod, &off);
        at = cat_u64(line, 0, sizeof line, i);
        at = cat(line, at, sizeof line, "  ");
        at = cat(line, at, sizeof line, mod[0] ? mod : "?");
        at = cat(line, at, sizeof line, " + ");
        at = cat_hex(line, at, sizeof line, off);
        cat(line, at, sizeof line, "\r\n");
        put(f, line);
    }
    CloseHandle(f);
    if (path && cap && !WideCharToMultiByte(CP_UTF8, 0, p, -1, path, (int)cap, NULL, NULL)) path[0] = '\0';
    return 0;
}


static void report_exception(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    char reason[128];
    size_t at = cat(reason, 0, sizeof reason, "Ausnahme ");
    at = cat_hex(reason, at, sizeof reason, r->ExceptionCode);
    at = cat(reason, at, sizeof reason, " ");
    cat(reason, at, sizeof reason, code_name(r->ExceptionCode));
    const bool mem = (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && r->NumberParameters >= 2;
    void* frames[1] = { r->ExceptionAddress };
    /* Rahmen 0 ist die Absturzstelle; der Rest stammt aus dem Filter selbst. */
    write_file(reason, mem ? (uint64_t)r->ExceptionInformation[1] : 0, mem, frames, 1, NULL, 0, ep);
}

static DWORD WINAPI overflow_thread(LPVOID arg) {
    report_exception((EXCEPTION_POINTERS*)arg);
    return 0;
}

static LONG WINAPI filter(EXCEPTION_POINTERS* ep) {
    if (InterlockedCompareExchange(&S.in_handler, 1, 0) == 0) {
        S.crash_thread = GetCurrentThreadId();
        if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
            const HANDLE t = CreateThread(NULL, 256u * 1024u, overflow_thread, ep, 0, NULL);
            if (t) {
                WaitForSingleObject(t, 5000);
                CloseHandle(t);
            }
        } else {
            report_exception(ep);
        }
    }
    return S.old ? S.old(ep) : EXCEPTION_CONTINUE_SEARCH;
}

static bool valid_app(const char* n) {
    if (!n || !n[0] || strlen(n) > 48) return false;
    for (const char* p = n; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static void cr_uninstall(void) {
    if (!S.installed) return;
    SetUnhandledExceptionFilter(S.old);
    S.old = NULL;
    S.installed = false;
}

static nhal_status cr_install(const nhal_crash_desc* d) {
    if (!d || !d->directory || !d->directory[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory fehlt");
    if (!valid_app(d->app_name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name: 1–48 Zeichen aus A–Z, a–z, 0–9, . _ -");
    if (d->app_version && strlen(d->app_version) >= sizeof S.version)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_version zu lang");
    wchar_t dir[512];
    if (!MultiByteToWideChar(CP_UTF8, 0, d->directory, -1, dir, 512))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory zu lang oder kein UTF-8");
    for (wchar_t* p = dir; *p; ++p) {
        if (*p == L'/') *p = L'\\';
    }
    size_t n = wcslen(dir);
    while (n > 3 && dir[n - 1] == L'\\') dir[--n] = 0;
    const DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "directory gibt es nicht");
    cr_uninstall();
    memcpy(S.dir, dir, sizeof dir);
    strcpy(S.app, d->app_name);
    strcpy(S.version, d->app_version ? d->app_version : "");
    ULONG guarantee = 32u * 1024u; /* Platz für den Filter nach einem Stapelüberlauf */
    SetThreadStackGuarantee(&guarantee);
    if (!S.dump) { /* jetzt laden: im Filter wäre LoadLibrary riskant */
        const HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
        if (dbghelp) S.dump = (dump_fn)(void (*)(void))GetProcAddress(dbghelp, "MiniDumpWriteDump");
    }
    S.old = SetUnhandledExceptionFilter(filter);
    S.in_handler = 0;
    S.installed = true;
    return nhal_status_ok();
}

static nhal_status cr_write_report(const char* reason, char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!S.installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    if (write_file(reason && reason[0] ? reason : "(ohne Grund)", 0, false, NULL, 0, path, cap, NULL) != 0)
        return nhal_status_error(NHAL_ERR_IO, "Bericht ließ sich nicht schreiben");
    return nhal_status_ok();
}

static nhal_status cr_previous(char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!S.installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    wchar_t pattern[600], wapp[64], own[32];
    MultiByteToWideChar(CP_UTF8, 0, S.app, -1, wapp, 64);
    _snwprintf(pattern, 600, L"%ls\\%ls-crash-*.txt", S.dir, wapp);
    pattern[599] = 0;
    _snwprintf(own, 32, L"-%lu-", (unsigned long)GetCurrentProcessId());
    own[31] = 0;
    const size_t pl = wcslen(wapp) + 7; /* "<app>-crash-" */
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Bericht eines früheren Laufs");
    wchar_t best[MAX_PATH] = { 0 };
    ULONGLONG best_time = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (wcslen(fd.cFileName) > pl && wcsstr(fd.cFileName + pl, own)) continue; /* von diesem Prozess */
        const ULONGLONG t = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        if (!best[0] || t >= best_time) {
            best_time = t;
            wcsncpy(best, fd.cFileName, MAX_PATH - 1);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!best[0]) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Bericht eines früheren Laufs");
    wchar_t full[600 + MAX_PATH];
    _snwprintf(full, 600 + MAX_PATH, L"%ls\\%ls", S.dir, best);
    full[600 + MAX_PATH - 1] = 0;
    if (!path || !cap || !WideCharToMultiByte(CP_UTF8, 0, full, -1, path, (int)cap, NULL, NULL)) {
        if (path && cap) path[0] = '\0';
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein für den Pfad");
    }
    return nhal_status_ok();
}

static nhal_status cr_set_core_dump(nhal_crash_core_dump mode) {
    if (mode != NHAL_CRASH_CORE_DUMP_SYSTEM && mode != NHAL_CRASH_CORE_DUMP_OFF && mode != NHAL_CRASH_CORE_DUMP_ON)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Modus");
    InterlockedExchange(&S.no_dump, mode == NHAL_CRASH_CORE_DUMP_OFF ? 1 : 0);
    return nhal_status_ok();
}

/* Der Minidump entsteht nur mit install() und dbghelp.dll, neben dem Bericht. */
static nhal_status cr_core_dump_info(bool* enabled, char* location, size_t capacity) {
    if (enabled) *enabled = S.installed && S.dump && !S.no_dump;
    if (location && capacity) {
        location[0] = '\0';
        if (S.installed && !WideCharToMultiByte(CP_UTF8, 0, S.dir, -1, location, (int)capacity, NULL, NULL)) {
            location[0] = '\0';
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein für den Ort");
        }
    }
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    memset((void*)&S, 0, sizeof S);
    return nhal_status_ok();
}

static void feature_shutdown(void) { cr_uninstall(); }

static const nhal_sys_crash_report_v1 table = {
    sizeof(nhal_sys_crash_report_v1), cr_install, cr_uninstall, cr_write_report, cr_previous, cr_set_core_dump,
    cr_core_dump_info,
};

const nhal_feature_impl nhal_impl_sys_crash_report = { 1u, feature_init, feature_shutdown, &table };
