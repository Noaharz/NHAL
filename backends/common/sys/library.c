/*
 * sys.library – macOS/Linux (dlopen) und Windows (LoadLibraryExW).
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "nhal/features/sys/library.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include "windows/fs/path.h"
#else
#include <dlfcn.h>
#include <errno.h>
#include <sys/stat.h>
#endif

static const nhal_allocator* g_alloc;

static bool has_dir(const char* path) {
    for (const char* p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') return true;
    }
    return false;
}

static nhal_status lib_open(const char* path, nhal_library** out) {
    if (out) *out = NULL;
    if (!path || !*path || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad und out sind nötig");
#if defined(_WIN32)
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, path, &wbytes);
    if (!wpath) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist kein gültiges UTF-8");
    /* Mit Ordner: Abhängigkeiten auch neben der DLL suchen. LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR verlangt
     * einen absoluten Pfad, darum vorher vervollständigen. */
    wchar_t full[MAX_PATH * 4];
    const bool dir = has_dir(path);
    const DWORD full_len = dir ? GetFullPathNameW(wpath, (DWORD)(sizeof full / sizeof full[0]), full, NULL) : 0;
    const bool absolute = full_len > 0 && full_len < sizeof full / sizeof full[0];
    const wchar_t* load = absolute ? full : wpath;
    const DWORD flags = absolute ? (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) : 0;
    const UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    HMODULE h = LoadLibraryExW(load, NULL, flags);
    const DWORD err = GetLastError();
    SetErrorMode(old_mode);
    const DWORD attr = h ? 0 : GetFileAttributesW(load);
    nhal_win_free_wide(g_alloc, wpath, wbytes);
    if (!h) {
        /* Mit Ordner entscheidet, ob die Datei da ist; ohne Ordner sucht Windows selbst. */
        if (dir ? attr == INVALID_FILE_ATTRIBUTES : err == ERROR_MOD_NOT_FOUND)
            return nhal_status_error(NHAL_ERR_NOT_FOUND, "Bibliothek nicht gefunden");
        if (err == ERROR_MOD_NOT_FOUND)
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Bibliothek gefunden, aber eine ihrer Abhängigkeiten fehlt");
        if (err == ERROR_BAD_EXE_FORMAT) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Bibliothek passt nicht zu dieser Architektur");
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Bibliothek ließ sich nicht laden");
    }
    *out = (nhal_library*)h;
#else
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        /* dlerror liefert nur Text; ob die Datei fehlt, sagt stat (mit Ordner). */
        if (has_dir(path)) {
            struct stat st;
            if (stat(path, &st) != 0) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Bibliothek nicht gefunden");
            return nhal_status_error(NHAL_ERR_UNAVAILABLE,
                                     "Bibliothek ließ sich nicht laden (Architektur, Format oder fehlende Abhängigkeit)");
        }
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "Bibliothek nicht gefunden oder nicht ladbar");
    }
    *out = (nhal_library*)h;
#endif
    return nhal_status_ok();
}

static nhal_status lib_symbol(nhal_library* lib, const char* name, void** out) {
    if (out) *out = NULL;
    if (!lib || !name || !*name || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bibliothek, Name und out sind nötig");
#if defined(_WIN32)
    FARPROC p = GetProcAddress((HMODULE)lib, name);
    if (!p) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Symbol nicht gefunden");
    memcpy(out, &p, sizeof p < sizeof *out ? sizeof p : sizeof *out);
#else
    dlerror();
    void* p = dlsym(lib, name);
    if (!p && dlerror()) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Symbol nicht gefunden");
    *out = p;
#endif
    return nhal_status_ok();
}

static void lib_close(nhal_library* lib) {
    if (!lib) return;
#if defined(_WIN32)
    FreeLibrary((HMODULE)lib);
#else
    dlclose(lib);
#endif
}

static nhal_status lib_file_name(const char* base, char* buf, size_t cap, size_t* length) {
    if (length) *length = 0;
    if (buf && cap) buf[0] = '\0';
    if (!base || !*base || !length || (!buf && cap)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name und length sind nötig");
#if defined(_WIN32)
    const char *pre = "", *suf = ".dll";
#elif defined(__APPLE__)
    const char *pre = "lib", *suf = ".dylib";
#else
    const char *pre = "lib", *suf = ".so";
#endif
    const int n = snprintf(buf, cap, "%s%s%s", pre, base, suf);
    if (n < 0) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name ließ sich nicht zusammensetzen");
    *length = (size_t)n;
    if ((size_t)n + 1 > cap) {
        if (buf && cap) buf[0] = '\0';
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein (length nennt die Länge)");
    }
    return nhal_status_ok();
}

static nhal_status lib_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static const nhal_sys_library_v1 table = { sizeof(nhal_sys_library_v1), lib_open, lib_symbol, lib_close, lib_file_name };

const nhal_feature_impl nhal_impl_sys_library = { 1u, lib_init, NULL, &table };
