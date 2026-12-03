/*
 * sys.shell – Xernel.
 *
 *   program_dir, resource_dir  "/": Apps sind Boot-Images ohne eigenen Ordner;
 *                              mitgelieferte Dateien liegen auf der Ramdisk.
 *   user_data_dir              $XERNEL_DATA_DIR/<app> (init setzt /data; der
 *                              Bereich überlebt seit Xernel 0.41 den Neustart).
 *   open                       UNSUPPORTED – Xernel kennt keine Standardprogramme.
 */
#include "nhal/features/sys/shell.h"
#include "nhal/nhal_backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static nhal_status copy_out(const char* s, char* buf, size_t cap) {
    if (!buf || !cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer fehlt");
    buf[0] = '\0';
    const size_t n = strlen(s);
    if (n >= cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein");
    memcpy(buf, s, n + 1);
    return nhal_status_ok();
}

static nhal_status sh_program_dir(char* buf, size_t cap) { return copy_out("/", buf, cap); }
static nhal_status sh_resource_dir(char* buf, size_t cap) { return copy_out("/", buf, cap); }

static bool valid_app(const char* a) {
    if (!a || !a[0] || !strcmp(a, ".") || !strcmp(a, "..")) return false;
    for (const char* p = a; *p; ++p) {
        if (*p == '/' || *p == '\\') return false;
    }
    return strlen(a) <= 128;
}

static nhal_status sh_user_data_dir(const char* app, char* buf, size_t cap) {
    if (buf && cap) buf[0] = '\0';
    if (!valid_app(app)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name: ohne Schrägstriche, nicht . oder ..");
    const char* base = getenv("XERNEL_DATA_DIR");
    if (!base || !base[0]) base = "/data";
    char path[512];
    if (snprintf(path, sizeof path, "%s/%s", base, app) >= (int)sizeof path)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad zu lang");
    struct stat st;
    if (stat(base, &st) != 0 || !S_ISDIR(st.st_mode))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Datenbereich (XERNEL_DATA_DIR fehlt oder ist kein Ordner)");
    if (mkdir(path, 0700) != 0 && errno != EEXIST)
        return nhal_status_error(NHAL_ERR_IO, "Ordner für Nutzerdaten ließ sich nicht anlegen");
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
        return nhal_status_error(NHAL_ERR_IO, "Ordner für Nutzerdaten fehlt nach dem Anlegen");
    return copy_out(path, buf, cap);
}

static nhal_status sh_open(const char* target) {
    if (!target || !target[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel fehlt");
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt keine Standardprogramme zum Öffnen");
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_shell_v1 table = {
    sizeof(nhal_sys_shell_v1), sh_program_dir, sh_resource_dir, sh_user_data_dir, sh_open,
};

const nhal_feature_impl nhal_impl_sys_shell = { 1u, feature_init, feature_shutdown, &table };
