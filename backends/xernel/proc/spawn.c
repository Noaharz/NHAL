/*
 * proc.spawn – Xernel (xlibc: xernel_spawnv, xernel_wait, xernel_kill).
 *
 * Was geht:
 *   - Programme starten: program ist der Name eines Boot-Images (z. B.
 *     "app1.elf"); ein führendes "/" wird ignoriert. Xernel startet nur
 *     Images vom Boot-Medium, keine Dateien aus dem Dateisystem. Gibt es das
 *     Image nicht: NHAL_ERR_NOT_FOUND.
 *   - Argumente (argv[0] = program) und Umgebung (erben, setzen, entfernen).
 *     Das Kind bekommt den Namensdienst der App (XERNEL_NAMES, damit es
 *     Dateien und Sockets öffnen kann) und, wenn möglich, 1 KiB Budget.
 *   - wait/status/terminate/close: ein Thread je Programm wartet mit
 *     xernel_wait auf das Ende. Exit-Code 256 heißt: an einem Fehler
 *     abgestürzt.
 *
 * Was nicht geht (NHAL_ERR_UNSUPPORTED, mit Grund):
 *   - Leitungen (PIPE_*, MERGE_STDERR) und Ausgabe in Dateien: xlibc hat
 *     keine Pipes und kein dup. Die Ausgabe des Kindes geht wie die der App
 *     auf die Konsole.
 *   - cwd: Xernel kennt kein Arbeitsverzeichnis.
 *   - KEEP_RUNNING: das Kind hängt an der Process-Capability der App; endet
 *     die App, endet Xernel es mit.
 *   - PTY: Xernel hat keine Pseudo-Terminals.
 *
 * Unterschiede:
 *   - terminate() beendet sofort, auch mit force = false: Xernel kennt keine
 *     Signal-Handler, KILL(15) und KILL(9) wirken gleich. Getroffen wird nur
 *     das Programm selbst, nicht Programme, die es seinerseits gestartet hat.
 *   - Nach terminate() meldet status() signal = 15 bzw. 9 (Xernel liefert
 *     die Nummer als Exit-Code).
 *   - SEARCH_PATH ist ohne Wirkung: Es gibt keinen PATH, nur Image-Namen.
 */
#include "nhal/features/proc/spawn.h"
#include "nhal/nhal_backend.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h> /* environ */
#include <xernel/proc.h>

#define MAX_PROCS 32
#define CHILD_BUDGET 1024u
#define EXIT_FAULT 256

struct nhal_proc {
    xernel_slot_t slot;
    long pid;
    uint32_t flags;
    pthread_t waiter;
    bool waiter_started;
    bool exited;         /* unter g_lock */
    long code;           /* Exit-Code von xernel_wait */
    int killed_with;     /* 0 oder 15/9, wenn terminate() es beendet hat */
    bool closed;         /* close() ist durch, der Waiter räumt auf */
};

static const nhal_allocator* g_alloc;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER; /* xlibc: Fristen auf CLOCK_MONOTONIC */
static nhal_proc* g_open[MAX_PROCS];
static int g_orphans; /* abgegebene Prozesse, deren Waiter noch läuft */

static nhal_status err(nhal_code c, const char* why) { return nhal_status_error(c, why); }

static void free_proc(nhal_proc* p) {
    if (p->slot != XERNEL_NO_CAP) xernel_slot_free(p->slot);
    g_alloc->free(g_alloc->user, p, sizeof *p);
}

static void* waiter_main(void* arg) {
    nhal_proc* p = (nhal_proc*)arg;
    const long code = xernel_wait(p->slot);
    pthread_mutex_lock(&g_lock);
    p->code = code < 0 ? -1 : code;
    p->exited = true;
    const bool closed = p->closed;
    if (closed) {
        free_proc(p); /* close() hat den Griff schon abgegeben */
        --g_orphans;
    }
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

/* ── Umgebung ─────────────────────────────────────────────────────────────── */

static size_t name_len(const char* entry) {
    const char* eq = strchr(entry, '=');
    return eq ? (size_t)(eq - entry) : strlen(entry);
}

static bool overridden(const char* entry, const char* const* changes) {
    const size_t n = name_len(entry);
    for (size_t i = 0; changes && changes[i]; ++i) {
        if (name_len(changes[i]) == n && strncmp(changes[i], entry, n) == 0) return true;
    }
    return false;
}

/* Liste aus environ plus Änderungen (Zeiger in beide, nichts kopiert). */
static char** build_env(const char* const* changes, size_t* count_out) {
    size_t n = 0, c = 0;
    for (char** e = environ; e && *e; ++e) ++n;
    for (size_t i = 0; changes && changes[i]; ++i) ++c;
    char** env = (char**)g_alloc->alloc(g_alloc->user, (n + c + 1) * sizeof(char*), _Alignof(char*));
    if (!env) return NULL;
    size_t k = 0;
    for (char** e = environ; e && *e; ++e) {
        if (!overridden(*e, changes)) env[k++] = *e;
    }
    for (size_t i = 0; i < c; ++i) {
        if (strchr(changes[i], '=')) env[k++] = (char*)changes[i];
    }
    env[k] = NULL;
    *count_out = n + c + 1;
    return env;
}

/* ── Tabelle ──────────────────────────────────────────────────────────────── */

static nhal_status pr_spawn(const nhal_proc_desc* d, nhal_proc** out) {
    if (out) *out = NULL;
    if (!d || !out || d->struct_size < NHAL_PROC_DESC_MIN_SIZE || !d->program || !d->program[0])
        return err(NHAL_ERR_INVALID_ARGUMENT, "desc (mit struct_size und program) und out sind nötig");
    if ((d->flags & NHAL_PROC_PIPE_STDOUT) && d->stdout_file)
        return err(NHAL_ERR_INVALID_ARGUMENT, "PIPE_STDOUT und stdout_file schließen sich aus");
    if ((d->flags & (NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR)) == (NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR) ||
        (d->stderr_file && (d->flags & (NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR))))
        return err(NHAL_ERR_INVALID_ARGUMENT, "stderr hat mehr als ein Ziel");
    if (d->flags & NHAL_PROC_PTY) return err(NHAL_ERR_UNSUPPORTED, "Xernel hat keine Pseudo-Terminals");
    if (d->flags & (NHAL_PROC_PIPE_STDIN | NHAL_PROC_PIPE_STDOUT | NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR))
        return err(NHAL_ERR_UNSUPPORTED, "Xernel: keine Leitungen (xlibc hat keine Pipes), die Ausgabe geht auf die Konsole");
    if (d->stdout_file || d->stderr_file)
        return err(NHAL_ERR_UNSUPPORTED, "Xernel: Ausgabe in Dateien geht nicht (xlibc hat kein dup)");
    if (d->cwd) return err(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein Arbeitsverzeichnis");
    if (d->flags & NHAL_PROC_KEEP_RUNNING)
        return err(NHAL_ERR_UNSUPPORTED, "Xernel: Kinder enden mit der App (KEEP_RUNNING geht nicht)");

    const char* image = d->program;
    while (*image == '/') ++image;
    if (!*image || strchr(image, '/'))
        return err(NHAL_ERR_NOT_FOUND, "Xernel startet nur Boot-Images (Name ohne Ordner, z. B. app1.elf)");

    size_t argc = 1;
    for (size_t i = 0; d->args && d->args[i]; ++i) ++argc;
    char** argv = (char**)g_alloc->alloc(g_alloc->user, (argc + 1) * sizeof(char*), _Alignof(char*));
    size_t env_count = 0;
    char** envp = build_env(d->env, &env_count);
    nhal_proc* p = (nhal_proc*)g_alloc->alloc(g_alloc->user, sizeof *p, _Alignof(nhal_proc));
    if (!argv || !envp || !p) {
        if (argv) g_alloc->free(g_alloc->user, argv, (argc + 1) * sizeof(char*));
        if (envp) g_alloc->free(g_alloc->user, envp, env_count * sizeof(char*));
        if (p) g_alloc->free(g_alloc->user, p, sizeof *p);
        return err(NHAL_ERR_OUT_OF_MEMORY, "kein Speicher für den Start");
    }
    argv[0] = (char*)image;
    for (size_t i = 1; i < argc; ++i) argv[i] = (char*)d->args[i - 1];
    argv[argc] = NULL;
    memset(p, 0, sizeof *p);
    p->slot = XERNEL_NO_CAP;
    p->flags = d->flags;

    xernel_slot_t slot = XERNEL_NO_CAP;
    errno = 0;
    const long pid = xernel_spawnv(image, argv, envp, XERNEL_SPAWN_SUSPENDED, &slot);
    const int spawn_errno = errno;
    g_alloc->free(g_alloc->user, argv, (argc + 1) * sizeof(char*));
    g_alloc->free(g_alloc->user, envp, env_count * sizeof(char*));
    if (pid <= 0) {
        g_alloc->free(g_alloc->user, p, sizeof *p);
        if (spawn_errno == ENOENT) return err(NHAL_ERR_NOT_FOUND, "Xernel: kein Boot-Image mit diesem Namen");
        if (spawn_errno == ENOMEM) return err(NHAL_ERR_OUT_OF_MEMORY, "Xernel: zu wenig Budget für einen Prozess");
        return err(NHAL_ERR_IO, "xernel_spawnv schlug fehl");
    }
    p->slot = slot;
    p->pid = pid;

    /* Namensdienst und etwas Budget weitergeben, dann loslaufen lassen. */
    const char* names = getenv("XERNEL_NAMES");
    if (names && names[0]) {
        const xernel_slot_t ns = (xernel_slot_t)strtoull(names, NULL, 10);
        (void)xernel_cap_grant(slot, ns, ns);
    }
    xernel_slot_t budget = XERNEL_NO_CAP;
    if (xernel_budget_split(XERNEL_BUDGET_SLOT, CHILD_BUDGET, &budget) == 0) {
        (void)xernel_cap_grant(slot, budget, XERNEL_BUDGET_SLOT);
    }
    if (xernel_resume(slot) != 0) {
        xernel_kill(slot, 9);
        xernel_wait(slot);
        free_proc(p);
        return err(NHAL_ERR_IO, "xernel_resume schlug fehl");
    }

    pthread_mutex_lock(&g_lock);
    size_t free_index = MAX_PROCS;
    for (size_t i = 0; i < MAX_PROCS; ++i) {
        if (!g_open[i]) {
            free_index = i;
            break;
        }
    }
    if (free_index == MAX_PROCS || pthread_create(&p->waiter, NULL, waiter_main, p) != 0) {
        pthread_mutex_unlock(&g_lock);
        xernel_kill(slot, 9);
        xernel_wait(slot);
        free_proc(p);
        return err(NHAL_ERR_BUSY, "Xernel: zu viele beaufsichtigte Programme (höchstens 32, je ein Thread)");
    }
    p->waiter_started = true;
    pthread_detach(p->waiter);
    g_open[free_index] = p;
    pthread_mutex_unlock(&g_lock);
    *out = p;
    return nhal_status_ok();
}

static uint64_t pr_pid(const nhal_proc* p) { return p ? (uint64_t)p->pid : 0u; }

static nhal_status pr_write(nhal_proc* p, const void* data, size_t size, size_t* written) {
    (void)data;
    (void)size;
    if (written) *written = 0;
    if (!p) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess fehlt");
    return err(NHAL_ERR_INVALID_ARGUMENT, "ohne NHAL_PROC_PIPE_STDIN gestartet");
}

static nhal_status pr_close_stdin(nhal_proc* p) {
    if (!p) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess fehlt");
    return err(NHAL_ERR_INVALID_ARGUMENT, "ohne NHAL_PROC_PIPE_STDIN gestartet");
}

static nhal_status pr_read(nhal_proc* p, nhal_proc_stream s, void* buf, size_t cap, size_t* got) {
    (void)s;
    (void)buf;
    (void)cap;
    if (got) *got = 0;
    if (!p) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess fehlt");
    return err(NHAL_ERR_INVALID_ARGUMENT, "ohne Leitung für diese Ausgabe gestartet");
}

static void deadline_after(uint64_t ns, struct timespec* ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
    const uint64_t total = (uint64_t)ts->tv_nsec + ns % 1000000000ull;
    ts->tv_sec += (time_t)(ns / 1000000000ull + total / 1000000000ull);
    ts->tv_nsec = (long)(total % 1000000000ull);
}

static nhal_status pr_wait(nhal_proc* p, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!p || !ready) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess und ready sind nötig");
    if (events & (NHAL_PROC_READABLE_STDOUT | NHAL_PROC_READABLE_STDERR))
        return err(NHAL_ERR_INVALID_ARGUMENT, "ohne Leitung gestartet");
    if (!(events & NHAL_PROC_EXITED)) return err(NHAL_ERR_INVALID_ARGUMENT, "events ist leer");
    struct timespec until;
    if (timeout_ns != UINT64_MAX) deadline_after(timeout_ns, &until);
    pthread_mutex_lock(&g_lock);
    while (!p->exited) {
        if (timeout_ns == 0) break;
        if (timeout_ns == UINT64_MAX) {
            pthread_cond_wait(&g_cond, &g_lock);
        } else if (pthread_cond_timedwait(&g_cond, &g_lock, &until) != 0) {
            break;
        }
    }
    const bool done = p->exited;
    pthread_mutex_unlock(&g_lock);
    if (!done) return err(NHAL_ERR_BUSY, "Zeit um");
    *ready = NHAL_PROC_EXITED;
    return nhal_status_ok();
}

static nhal_status pr_status(nhal_proc* p, nhal_proc_exit* out) {
    if (!p || !out) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess und out sind nötig");
    pthread_mutex_lock(&g_lock);
    const bool done = p->exited;
    const long code = p->code;
    const int killed = p->killed_with;
    pthread_mutex_unlock(&g_lock);
    if (!done) return err(NHAL_ERR_BUSY, "läuft noch");
    out->exit_code = (int32_t)code;
    out->signal = 0;
    if (killed && code == killed) {
        out->exit_code = 0;
        out->signal = killed;
    }
    return nhal_status_ok();
}

static nhal_status pr_terminate(nhal_proc* p, bool force) {
    if (!p) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess fehlt");
    pthread_mutex_lock(&g_lock);
    if (p->exited) {
        pthread_mutex_unlock(&g_lock);
        return nhal_status_ok();
    }
    p->killed_with = force ? 9 : 15;
    pthread_mutex_unlock(&g_lock);
    if (xernel_kill(p->slot, force ? 9 : 15) != 0) {
        pthread_mutex_lock(&g_lock);
        const bool done = p->exited;
        if (!done) p->killed_with = 0;
        pthread_mutex_unlock(&g_lock);
        if (!done) return err(NHAL_ERR_IO, "xernel_kill schlug fehl");
    }
    return nhal_status_ok();
}

static void pr_close(nhal_proc* p) {
    if (!p) return;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < MAX_PROCS; ++i) {
        if (g_open[i] == p) g_open[i] = NULL;
    }
    if (!p->exited) {
        p->killed_with = 9;
        xernel_kill(p->slot, 9);
        /* Der Waiter sieht gleich das Ende; danach räumt er auf. */
        p->closed = true;
        ++g_orphans;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    pthread_mutex_unlock(&g_lock);
    free_proc(p);
}

static nhal_status pr_resize(nhal_proc* p, uint16_t cols, uint16_t rows) {
    (void)cols;
    (void)rows;
    if (!p) return err(NHAL_ERR_INVALID_ARGUMENT, "Prozess fehlt");
    return err(NHAL_ERR_INVALID_ARGUMENT, "Ohne NHAL_PROC_PTY gestartet");
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    memset(g_open, 0, sizeof g_open);
    g_orphans = 0;
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    for (size_t i = 0; i < MAX_PROCS; ++i) {
        nhal_proc* p = g_open[i];
        if (!p) continue;
        pr_close(p);
    }
    /* Die Waiter abgegebener Prozesse geben deren Speicher frei. Warten, bis
     * alle durch sind (KILL wirkt sofort), damit nach nhal_shutdown kein
     * Thread mehr den Allocator benutzt; höchstens 5 s. */
    struct timespec until;
    deadline_after(5000000000ull, &until);
    pthread_mutex_lock(&g_lock);
    while (g_orphans > 0) {
        if (pthread_cond_timedwait(&g_cond, &g_lock, &until) != 0) break;
    }
    pthread_mutex_unlock(&g_lock);
}

static const nhal_proc_spawn_v1 table = {
    sizeof(nhal_proc_spawn_v1),
    pr_spawn,
    pr_pid,
    pr_write,
    pr_close_stdin,
    pr_read,
    pr_wait,
    pr_status,
    pr_terminate,
    pr_close,
    pr_resize,
};

const nhal_feature_impl nhal_impl_proc_spawn = { 1u, feature_init, feature_shutdown, &table };
