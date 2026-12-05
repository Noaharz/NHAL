/*
 * sys.crash_report – Xernel (ab 0.35.0) über den Systemdienst crashd.
 *
 * install() meldet den Prozess bei crashd an (xernel_crashd_install). Stürzt
 * er ab, schreibt crashd den Bericht nach /var/crash/<app>-<pid>.txt – mit
 * app, version, pid, kind (page_fault, protection, …), addr, ip, code und
 * vector, aber ohne Stack-Abzug. previous() sucht dort nach Berichten anderer
 * Prozesse derselben App (der mit der höchsten pid gilt als jüngster).
 *
 * Unterschiede, die NHAL beschreibt statt versteckt:
 *   - Absturzberichte liegen in /var/crash, nicht in desc.directory; dorthin
 *     schreibt nur write_report().
 *   - Die Ramdisk ist flüchtig: Berichte überleben den Prozess, aber keinen
 *     Neustart von Xernel.
 *   - uninstall() hebt nur NHALs Zustand auf; die Anmeldung bei crashd gilt
 *     bis zum Ende des Prozesses (Xernel kennt kein Abmelden).
 */
#include "nhal/features/sys/crash_report.h"
#include "nhal/nhal_backend.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xernel/crashd.h>

static struct {
    bool installed, announced;
    char dir[512];
    char app[49];
    char version[64];
    unsigned sequence;
} S;

static bool valid_app(const char* n) {
    if (!n || !n[0] || strlen(n) > 48) return false;
    for (const char* p = n; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static nhal_status cr_install(const nhal_crash_desc* d) {
    if (!d || !d->directory || !d->directory[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory fehlt");
    if (!valid_app(d->app_name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name: 1–48 Zeichen aus A–Z, a–z, 0–9, . _ -");
    if (strlen(d->directory) >= sizeof S.dir) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory zu lang");
    if (d->app_version && strlen(d->app_version) >= sizeof S.version)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_version zu lang");
    struct stat st;
    if (stat(d->directory, &st) != 0 || !S_ISDIR(st.st_mode)) return nhal_status_error(NHAL_ERR_NOT_FOUND, "directory gibt es nicht");
    if (!S.announced) {
        if (xernel_crashd_install(d->app_name, d->app_version ? d->app_version : "") != 0)
            return errno == ENOENT ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Absturzdienst (crashd) erreichbar")
                                   : nhal_status_error(NHAL_ERR_IO, "crashd lehnt die Anmeldung ab");
        S.announced = true; /* Xernel kennt kein Abmelden; Name und Version gelten bis zum Prozessende */
    }
    strcpy(S.dir, d->directory);
    size_t n = strlen(S.dir);
    while (n > 1 && S.dir[n - 1] == '/') S.dir[--n] = '\0';
    strcpy(S.app, d->app_name);
    strcpy(S.version, d->app_version ? d->app_version : "");
    S.installed = true;
    return nhal_status_ok();
}

static void cr_uninstall(void) { S.installed = false; }

static nhal_status cr_write_report(const char* reason, char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!S.installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    char p[sizeof S.dir + 96];
    snprintf(p, sizeof p, "%s/%s-crash-%lu-%u.txt", S.dir, S.app, (unsigned long)getpid(), ++S.sequence);
    FILE* f = fopen(p, "w");
    if (!f) return nhal_status_error(NHAL_ERR_IO, "Bericht ließ sich nicht schreiben");
    fprintf(f, "NHAL-Absturzbericht\napp: %s%s%s\nprozess: %lu\ngrund: %s\nstack:\n(auf Xernel nicht verfügbar)\n", S.app,
            S.version[0] ? " " : "", S.version, (unsigned long)getpid(), reason && reason[0] ? reason : "(ohne Grund)");
    fclose(f);
    if (path && cap) snprintf(path, cap, "%s", p);
    return nhal_status_ok();
}

static nhal_status cr_previous(char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!S.installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    DIR* dir = opendir(XERNEL_CRASH_DIR);
    if (!dir) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Bericht eines früheren Laufs");
    char prefix[64];
    snprintf(prefix, sizeof prefix, "%s-", S.app);
    const size_t pl = strlen(prefix);
    const unsigned long own = (unsigned long)getpid();
    unsigned long best = 0;
    struct dirent* e;
    while ((e = readdir(dir)) != NULL) {
        const size_t len = strlen(e->d_name);
        if (len <= pl + 4 || strncmp(e->d_name, prefix, pl) != 0 || strcmp(e->d_name + len - 4, ".txt") != 0) continue;
        char* end = NULL;
        const unsigned long pid = strtoul(e->d_name + pl, &end, 10);
        if (!end || strcmp(end, ".txt") != 0 || pid == own) continue; /* "<app>-<pid>.txt", nicht von diesem Prozess */
        if (pid > best) best = pid;
    }
    closedir(dir);
    if (!best) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Bericht eines früheren Laufs");
    const int n = snprintf(path, cap, "%s/%s%lu.txt", XERNEL_CRASH_DIR, prefix, best);
    if (!path || n < 0 || (size_t)n >= cap) {
        if (path && cap) path[0] = '\0';
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein für den Pfad");
    }
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    const bool announced = S.announced;
    memset(&S, 0, sizeof S);
    S.announced = announced;
    return nhal_status_ok();
}

static void feature_shutdown(void) { cr_uninstall(); }

/* Keine Speicherabzüge auf dieser Plattform. */
static nhal_status cr_set_core_dump(nhal_crash_core_dump mode) {
    if (mode == NHAL_CRASH_CORE_DUMP_SYSTEM) return nhal_status_ok();
    if (mode != NHAL_CRASH_CORE_DUMP_OFF && mode != NHAL_CRASH_CORE_DUMP_ON)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Modus");
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Keine Speicherabzüge auf dieser Plattform");
}

static nhal_status cr_core_dump_info(bool* enabled, char* location, size_t capacity) {
    if (enabled) *enabled = false;
    if (location && capacity) location[0] = '\0';
    return nhal_status_ok();
}

static const nhal_sys_crash_report_v1 table = {
    sizeof(nhal_sys_crash_report_v1), cr_install, cr_uninstall, cr_write_report, cr_previous, cr_set_core_dump,
    cr_core_dump_info,
};

const nhal_feature_impl nhal_impl_sys_crash_report = { 1u, feature_init, feature_shutdown, &table };
