/*
 * sys.crash_report – POSIX (macOS, Linux): Signal-Handler auf eigenem Stack.
 *
 * Im Handler nur async-signal-sichere Aufrufe (open, write, close, time,
 * getpid, sigaction, raise) und eigene Zahlenformatierung; backtrace() wird bei
 * install() einmal vorgewärmt, damit es im Handler nicht erst lädt.
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "nhal/features/sys/crash_report.h"
#include "nhal/nhal_backend.h"
#include "posix/fs/errors.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(__linux__)
#include <sys/prctl.h>
#endif

#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define HAVE_BACKTRACE 1
#endif

#define ALT_STACK (64u * 1024u)

static const int k_signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
#define SIGNAL_COUNT (sizeof k_signals / sizeof k_signals[0])

static struct {
    const nhal_allocator* alloc;
    bool installed;
    char dir[512];
    char app[49];
    char version[64];
    struct sigaction old[SIGNAL_COUNT];
    void* alt;
    stack_t old_alt;
    volatile sig_atomic_t in_handler;
    volatile sig_atomic_t sequence; /* laufende Nummer im Dateinamen */
} S;

/* ── async-signal-sichere Bausteine ────────────────────────────────────── */

static size_t cat(char* dst, size_t at, size_t cap, const char* s) {
    while (*s && at + 1 < cap) dst[at++] = *s++;
    dst[at] = '\0';
    return at;
}

static size_t cat_u64(char* dst, size_t at, size_t cap, uint64_t v) {
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < 23);
    while (n > 0 && at + 1 < cap) dst[at++] = tmp[--n];
    dst[at] = '\0';
    return at;
}

static size_t cat_hex(char* dst, size_t at, size_t cap, uintptr_t v) {
    at = cat(dst, at, cap, "0x");
    char tmp[2 * sizeof v];
    int n = 0;
    do {
        tmp[n++] = "0123456789abcdef"[v & 15u];
        v >>= 4;
    } while (v && n < (int)sizeof tmp);
    while (n > 0 && at + 1 < cap) dst[at++] = tmp[--n];
    dst[at] = '\0';
    return at;
}

static void put(int fd, const char* s) {
    size_t n = strlen(s);
    while (n) {
        const ssize_t w = write(fd, s, n);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}

static const char* signal_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV (Speicherzugriff)";
    case SIGBUS: return "SIGBUS (Busfehler)";
    case SIGILL: return "SIGILL (ungültiger Befehl)";
    case SIGFPE: return "SIGFPE (Rechenfehler)";
    case SIGABRT: return "SIGABRT (abort)";
    default: return "Signal";
    }
}

/* Schreibt einen Bericht; grund ist schon fertiger Text. Liefert fd-Fehler als −1. */
static int write_file(const char* reason, uintptr_t address, bool with_address, char* path, size_t cap) {
    char p[sizeof S.dir + 128];
    size_t at = cat(p, 0, sizeof p, S.dir);
    at = cat(p, at, sizeof p, "/");
    at = cat(p, at, sizeof p, S.app);
    at = cat(p, at, sizeof p, "-crash-");
    at = cat_u64(p, at, sizeof p, (uint64_t)time(NULL));
    at = cat(p, at, sizeof p, "-");
    at = cat_u64(p, at, sizeof p, (uint64_t)getpid());
    at = cat(p, at, sizeof p, "-");
    at = cat_u64(p, at, sizeof p, (uint64_t)++S.sequence);
    cat(p, at, sizeof p, ".txt");
    const int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    char line[256];
    put(fd, "NHAL-Absturzbericht\napp: ");
    put(fd, S.app);
    if (S.version[0]) {
        put(fd, " ");
        put(fd, S.version);
    }
    at = cat(line, 0, sizeof line, "\nzeit: ");
    at = cat_u64(line, at, sizeof line, (uint64_t)time(NULL));
    at = cat(line, at, sizeof line, " (Unix)\nprozess: ");
    at = cat_u64(line, at, sizeof line, (uint64_t)getpid());
    cat(line, at, sizeof line, "\ngrund: ");
    put(fd, line);
    put(fd, reason);
    if (with_address) {
        at = cat(line, 0, sizeof line, "\nadresse: ");
        cat_hex(line, at, sizeof line, address);
        put(fd, line);
    }
    put(fd, "\nstack:\n");
#if defined(HAVE_BACKTRACE)
    void* frames[64];
    const int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, fd);
#else
    put(fd, "(auf dieser Plattform nicht verfügbar)\n");
#endif
    close(fd);
    if (path && cap) {
        size_t i = 0;
        for (; p[i] && i + 1 < cap; ++i) path[i] = p[i];
        path[i] = '\0';
    }
    return 0;
}

static void handler(int sig, siginfo_t* info, void* uctx) {
    (void)uctx;
    if (!S.in_handler) { /* ein Absturz im Handler schreibt nicht noch einmal */
        S.in_handler = 1;
        const bool mem = sig == SIGSEGV || sig == SIGBUS;
        char reason[96];
        size_t at = cat(reason, 0, sizeof reason, "Signal ");
        at = cat_u64(reason, at, sizeof reason, (uint64_t)sig);
        at = cat(reason, at, sizeof reason, " ");
        cat(reason, at, sizeof reason, signal_name(sig));
        write_file(reason, info ? (uintptr_t)info->si_addr : 0, mem && info, NULL, 0);
    }
    /* Vorher installierten Handler wiederherstellen und das Signal erneut auslösen:
     * Andere Werkzeuge (Sanitizer, eigene Handler) laufen weiter; ohne sie endet
     * das Programm wie ohne NHAL. */
    for (size_t i = 0; i < SIGNAL_COUNT; ++i) {
        if (k_signals[i] == sig) sigaction(sig, &S.old[i], NULL);
    }
    raise(sig);
}

/* ── Schnittstelle ─────────────────────────────────────────────────────── */

static bool valid_app(const char* n) {
    if (!n || !n[0] || strlen(n) > 48) return false;
    for (const char* p = n; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return false;
    }
    return true;
}

static void cr_uninstall(void) {
    if (!S.installed) return;
    for (size_t i = 0; i < SIGNAL_COUNT; ++i) sigaction(k_signals[i], &S.old[i], NULL);
    if (S.alt) {
        sigaltstack(&S.old_alt, NULL);
        S.alloc->free(S.alloc->user, S.alt, ALT_STACK);
        S.alt = NULL;
    }
    S.installed = false;
}

static nhal_status cr_install(const nhal_crash_desc* d) {
    if (!d || !d->directory || !d->directory[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory fehlt");
    if (!valid_app(d->app_name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name: 1–48 Zeichen aus A–Z, a–z, 0–9, . _ -");
    if (strlen(d->directory) >= sizeof S.dir) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory zu lang");
    if (d->app_version && strlen(d->app_version) >= sizeof S.version)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_version zu lang");
    struct stat st;
    if (stat(d->directory, &st) != 0 || !S_ISDIR(st.st_mode))
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "directory gibt es nicht");
    cr_uninstall();
    strcpy(S.dir, d->directory);
    size_t n = strlen(S.dir);
    while (n > 1 && S.dir[n - 1] == '/') S.dir[--n] = '\0';
    strcpy(S.app, d->app_name);
    strcpy(S.version, d->app_version ? d->app_version : "");
#if defined(HAVE_BACKTRACE)
    void* warm[2];
    backtrace(warm, 2); /* lädt die Abwicklung jetzt statt im Handler */
#endif
    S.alt = S.alloc->alloc(S.alloc->user, ALT_STACK, 16);
    if (S.alt) {
        stack_t ss;
        memset(&ss, 0, sizeof ss);
        ss.ss_sp = S.alt;
        ss.ss_size = ALT_STACK;
        sigaltstack(&ss, &S.old_alt);
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < SIGNAL_COUNT; ++i) sigaction(k_signals[i], &sa, &S.old[i]);
    S.in_handler = 0;
    S.installed = true;
    return nhal_status_ok();
}

static nhal_status cr_write_report(const char* reason, char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!S.installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    if (write_file(reason && reason[0] ? reason : "(ohne Grund)", 0, false, path, cap) != 0) return nhal_posix_error(errno);
    return nhal_status_ok();
}

static nhal_status cr_previous(char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!S.installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    DIR* dir = opendir(S.dir);
    if (!dir) return nhal_posix_error(errno);
    char prefix[64], own[32];
    snprintf(prefix, sizeof prefix, "%s-crash-", S.app);
    snprintf(own, sizeof own, "-%ld-", (long)getpid());
    const size_t pl = strlen(prefix);
    char best[256] = { 0 };
    time_t best_time = 0;
    struct dirent* e;
    while ((e = readdir(dir)) != NULL) {
        const size_t len = strlen(e->d_name);
        if (len <= pl + 4 || strncmp(e->d_name, prefix, pl) != 0 || strcmp(e->d_name + len - 4, ".txt") != 0) continue;
        if (strstr(e->d_name + pl, own)) continue; /* von diesem Prozess (…-<zeit>-<pid>-<n>.txt) */
        char full[sizeof S.dir + 256];
        snprintf(full, sizeof full, "%s/%s", S.dir, e->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!best[0] || st.st_mtime >= best_time) {
            best_time = st.st_mtime;
            snprintf(best, sizeof best, "%s", e->d_name);
        }
    }
    closedir(dir);
    if (!best[0]) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Bericht eines früheren Laufs");
    const int n = snprintf(path, cap, "%s/%s", S.dir, best);
    if (!path || n < 0 || (size_t)n >= cap) {
        if (path && cap) path[0] = '\0';
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein für den Pfad");
    }
    return nhal_status_ok();
}

/* ── Speicherabzüge ────────────────────────────────────────────────────── */

/* Zustand beim ersten Start des Features (über mehrere Kontexte hinweg). */
static struct {
    bool captured;
    struct rlimit limit;
    int dumpable;
} g_core_start;

static nhal_status cr_set_core_dump(nhal_crash_core_dump mode) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_CORE, &rl) != 0) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "getrlimit(RLIMIT_CORE) fehlgeschlagen");
    switch (mode) {
        case NHAL_CRASH_CORE_DUMP_SYSTEM:
            if (!g_core_start.captured) return nhal_status_ok();
            rl.rlim_cur = g_core_start.limit.rlim_cur;
            if (rl.rlim_max != RLIM_INFINITY && rl.rlim_cur > rl.rlim_max) rl.rlim_cur = rl.rlim_max;
#if defined(__linux__)
            if (g_core_start.dumpable >= 0) prctl(PR_SET_DUMPABLE, (unsigned long)g_core_start.dumpable, 0, 0, 0);
#endif
            break;
        case NHAL_CRASH_CORE_DUMP_OFF: rl.rlim_cur = 0; break;
        case NHAL_CRASH_CORE_DUMP_ON:
            if (rl.rlim_max == 0)
                return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Hartes Limit RLIMIT_CORE ist 0 – das System verbietet Abzüge");
            rl.rlim_cur = rl.rlim_max;
#if defined(__linux__)
            prctl(PR_SET_DUMPABLE, 1ul, 0, 0, 0);
#endif
            break;
        default: return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Modus");
    }
    if (setrlimit(RLIMIT_CORE, &rl) != 0) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "setrlimit(RLIMIT_CORE) abgelehnt");
    return nhal_status_ok();
}

static void copy_text(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    size_t n = 0;
    while (src[n] && src[n] != '\n' && n + 1 < cap) {
        dst[n] = src[n];
        ++n;
    }
    dst[n] = '\0';
}

static nhal_status cr_core_dump_info(bool* enabled, char* location, size_t capacity) {
    if (location && capacity) location[0] = '\0';
    struct rlimit rl;
    bool on = getrlimit(RLIMIT_CORE, &rl) == 0 && rl.rlim_cur != 0;
    char where[512] = "";
#if defined(__linux__)
    if (prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) != 1) on = false;
    const int fd = open("/proc/sys/kernel/core_pattern", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        const ssize_t n = read(fd, where, sizeof where - 1);
        where[n > 0 ? n : 0] = '\0';
        close(fd);
    }
    /* Relatives Muster: Arbeitsverzeichnis des Prozesses */
    if (where[0] && where[0] != '/' && where[0] != '|') {
        char cwd[256], pattern[256];
        copy_text(pattern, sizeof pattern, where);
        if (getcwd(cwd, sizeof cwd)) snprintf(where, sizeof where, "%s/%s", cwd, pattern);
    }
#elif defined(__APPLE__)
    int flag = 0;
    size_t len = sizeof flag;
    if (sysctlbyname("kern.coredump", &flag, &len, NULL, 0) == 0 && flag == 0) on = false;
    len = sizeof where - 1;
    if (sysctlbyname("kern.corefile", where, &len, NULL, 0) != 0) where[0] = '\0';
    where[sizeof where - 1] = '\0';
    /* Ordner des Musters muss beschreibbar sein (meist /cores) */
    char dir[512];
    copy_text(dir, sizeof dir, where);
    char* slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (access(dir, W_OK) != 0) on = false;
    }
#endif
    if (enabled) *enabled = on;
    if (location && capacity) {
        copy_text(location, capacity, where);
        if (strcspn(where, "\n") >= capacity) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein für den Ort");
    }
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    memset(&S, 0, sizeof S);
    S.alloc = allocator;
    if (!g_core_start.captured && getrlimit(RLIMIT_CORE, &g_core_start.limit) == 0) {
#if defined(__linux__)
        g_core_start.dumpable = prctl(PR_GET_DUMPABLE, 0, 0, 0, 0);
#else
        g_core_start.dumpable = -1;
#endif
        g_core_start.captured = true;
    }
    return nhal_status_ok();
}

static void feature_shutdown(void) { cr_uninstall(); }

static const nhal_sys_crash_report_v1 table = {
    sizeof(nhal_sys_crash_report_v1), cr_install, cr_uninstall, cr_write_report, cr_previous, cr_set_core_dump,
    cr_core_dump_info,
};

const nhal_feature_impl nhal_impl_sys_crash_report = { 1u, feature_init, feature_shutdown, &table };
