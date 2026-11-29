/*
 * sys.shell – Linux: /proc/self/exe, XDG-Verzeichnisse, xdg-open.
 */
#define _GNU_SOURCE

#include "nhal/features/sys/shell.h"
#include "common/sys/shell_util.h"
#include "posix/fs/errors.h"

#include <errno.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

static nhal_status program_dir(char* buf, size_t cap) {
    char path[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n <= 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "/proc/self/exe nicht lesbar");
    path[n] = '\0';
    char* slash = strrchr(path, '/');
    if (slash) *(slash == path ? slash + 1 : slash) = '\0';
    return nhal_shell_put(path, buf, cap);
}

/* mkdir -p für einen absoluten Pfad. */
static bool make_dirs(char* path) {
    for (char* p = path + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        const int rc = mkdir(path, 0700);
        *p = '/';
        if (rc != 0 && errno != EEXIST) return false;
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

static nhal_status user_data_dir(const char* app, char* buf, size_t cap) {
    if (buf && cap) buf[0] = '\0';
    if (!nhal_shell_valid_app_name(app))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name leer, zu lang oder mit Schrägstrich");
    char path[PATH_MAX];
    const char* xdg = getenv("XDG_DATA_HOME");
    const char* home = getenv("HOME");
    int n;
    if (xdg && xdg[0] == '/') {
        n = snprintf(path, sizeof path, "%s/%s", xdg, app);
    } else if (home && home[0] == '/') {
        n = snprintf(path, sizeof path, "%s/.local/share/%s", home, app);
    } else {
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Weder XDG_DATA_HOME noch HOME gesetzt");
    }
    if (n < 0 || (size_t)n >= sizeof path) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad zu lang");
    if (!make_dirs(path)) return nhal_status_error(NHAL_ERR_IO, "Ordner für Nutzerdaten ließ sich nicht anlegen");
    return nhal_shell_put(path, buf, cap);
}

static nhal_status open_target(const char* target) {
    if (!target || !target[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel ist leer");
    if (!nhal_shell_is_url(target)) {
        struct stat st;
        if (stat(target, &st) != 0) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Datei oder Ordner gibt es nicht");
    }
    char* argv[] = { (char*)"xdg-open", (char*)target, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "xdg-open", NULL, NULL, argv, environ) != 0)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "xdg-open fehlt (Paket xdg-utils)");
    /* xdg-open übergibt an das Standardprogramm und endet schnell; Ergebnis abholen, damit kein Zombie bleibt. */
    int status = 0;
    if (waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) != 0)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das System hat kein Programm dafür geöffnet");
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
