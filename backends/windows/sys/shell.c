/*
 * sys.shell – Windows: GetModuleFileNameW, %APPDATA% (FOLDERID_RoamingAppData),
 * ShellExecuteW. Pfade nach außen in UTF-8 mit "\" wie unter Windows üblich.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include "nhal/features/sys/shell.h"
#include "common/sys/shell_util.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

static nhal_status put_wide(const wchar_t* w, char* buf, size_t cap) {
    char u[4 * MAX_PATH];
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u, (int)sizeof u, NULL, NULL))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Pfad ließ sich nicht nach UTF-8 wandeln");
    size_t n = strlen(u);
    while (n > 3 && (u[n - 1] == '\\' || u[n - 1] == '/')) u[--n] = '\0'; /* "C:\" bleibt */
    return nhal_shell_put(u, buf, cap);
}

static nhal_status program_dir(char* buf, size_t cap) {
    if (buf && cap) buf[0] = '\0';
    wchar_t path[32768];
    const DWORD n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof path / sizeof path[0]));
    if (!n || n >= sizeof path / sizeof path[0]) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "GetModuleFileNameW fehlgeschlagen");
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash) *slash = 0;
    return put_wide(path, buf, cap);
}

static nhal_status user_data_dir(const char* app, char* buf, size_t cap) {
    if (buf && cap) buf[0] = '\0';
    if (!nhal_shell_valid_app_name(app))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name leer, zu lang oder mit Schrägstrich");
    PWSTR base = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_RoamingAppData, KF_FLAG_CREATE, NULL, &base)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "AppData nicht gefunden");
    wchar_t wapp[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, app, -1, wapp, 256)) {
        CoTaskMemFree(base);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name ist kein gültiges UTF-8");
    }
    wchar_t path[MAX_PATH * 2];
    const int n = _snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", base, wapp);
    CoTaskMemFree(base);
    if (n < 0 || (size_t)n >= sizeof path / sizeof path[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad zu lang");
    if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return nhal_status_error(NHAL_ERR_IO, "Ordner für Nutzerdaten ließ sich nicht anlegen");
    return put_wide(path, buf, cap);
}

static nhal_status open_target(const char* target) {
    if (!target || !target[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel ist leer");
    wchar_t w[4096];
    if (!MultiByteToWideChar(CP_UTF8, 0, target, -1, w, (int)(sizeof w / sizeof w[0])))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel ist kein gültiges UTF-8 oder zu lang");
    if (!nhal_shell_is_url(target)) {
        for (wchar_t* p = w; *p; ++p) {
            if (*p == L'/') *p = L'\\';
        }
        if (GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES)
            return nhal_status_error(NHAL_ERR_NOT_FOUND, "Datei oder Ordner gibt es nicht");
    }
    const HINSTANCE r = ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das System hat kein Programm dafür geöffnet");
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_shell_v1 table = {
    sizeof(nhal_sys_shell_v1), program_dir, program_dir, user_data_dir, open_target,
};

const nhal_feature_impl nhal_impl_sys_shell = { 1u, feature_init, feature_shutdown, &table };
