/*
 * proc.spawn – macOS/Linux (posix_spawn, eigene Prozessgruppe, poll()).
 *
 * Leitungen liegen auf der Seite der App nicht blockierend und mit CLOEXEC.
 * SIGPIPE beim Schreiben auf eine geschlossene Eingabe wird abgefangen
 * (macOS: F_SETNOSIGPIPE, Linux: Signal im schreibenden Thread blockieren
 * und ein ausgelöstes abholen). Das Ende fragt NHAL mit waitpid(WNOHANG) ab;
 * wait() schaut dafür alle 10 ms nach.
 *
 * Mit NHAL_PROC_PTY startet NHAL über fork/exec statt posix_spawn: Das Kind
 * braucht eine eigene Sitzung (setsid) mit dem Terminal als steuerndem
 * (TIOCSCTTY), das kann posix_spawn nicht überall. Zwischen fork und exec
 * laufen nur async-signal-sichere Aufrufe; ein Fehler bei exec kommt über
 * eine CLOEXEC-Leitung zurück.
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "nhal/features/proc/spawn.h"
#include "nhal/nhal_backend.h"
#include "posix/fs/errors.h"

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

struct nhal_proc {
    pid_t pid;
    uint32_t flags;
    int in, out, err; /* Seite der App, -1 = keine Leitung; PTY: out = Master, in = -1 */
    bool pty;
    bool out_eof, err_eof;
    bool exited;
    nhal_proc_exit exit;
    struct nhal_proc* next; /* Liste aller offenen Griffe (für shutdown) */
};

static const nhal_allocator* g_alloc;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct nhal_proc* g_all;
/* Weiterlaufende Programme nach close(): später einsammeln, damit keine Zombies bleiben. */
#define MAX_ORPHANS 64
static pid_t g_orphans[MAX_ORPHANS];

static nhal_status bad(const char* why) { return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why); }

static void reap_orphans(void) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_ORPHANS; ++i) {
        if (g_orphans[i] > 0 && waitpid(g_orphans[i], NULL, WNOHANG) != 0) g_orphans[i] = 0;
    }
    pthread_mutex_unlock(&g_lock);
}

static void add_orphan(pid_t pid) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_ORPHANS; ++i) {
        if (g_orphans[i] <= 0) {
            g_orphans[i] = pid;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
}

/* fd über 2 legen (dup2 auf sich selbst würde CLOEXEC nicht löschen) und CLOEXEC setzen. */
static int high_fd(int fd) {
    if (fd < 0 || fd > 2) {
        if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
        return fd;
    }
    const int n = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    close(fd);
    return n;
}

/* Leitung: [0] lesen, [1] schreiben; beide über 2 und mit CLOEXEC. */
static bool make_pipe(int p[2]) {
    if (pipe(p) != 0) return false;
    p[0] = high_fd(p[0]);
    p[1] = high_fd(p[1]);
    if (p[0] < 0 || p[1] < 0) {
        if (p[0] >= 0) close(p[0]);
        if (p[1] >= 0) close(p[1]);
        return false;
    }
    return true;
}

static void nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

static void close_fd(int* fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

/* ── Umgebung ───────────────────────────────────────────────────────────── */

static size_t name_len(const char* e) {
    const char* eq = strchr(e, '=');
    return eq ? (size_t)(eq - e) : strlen(e);
}

static bool overridden(const char* e, const char* const* env) {
    const size_t n = name_len(e);
    for (size_t i = 0; env[i]; ++i) {
        if (name_len(env[i]) == n && strncmp(env[i], e, n) == 0) return true;
    }
    return false;
}

/* Neue Umgebung: geerbte ohne die genannten Namen, dann die mit '='. Zeiger zeigen in die Quellen. */
static char** build_env(const char* const* env, size_t* bytes) {
    size_t n = 0, m = 0;
    for (char** e = environ; e && *e; ++e) ++n;
    for (size_t i = 0; env[i]; ++i) ++m;
    *bytes = (n + m + 1u) * sizeof(char*);
    char** out = (char**)g_alloc->alloc(g_alloc->user, *bytes, _Alignof(char*));
    if (!out) return NULL;
    size_t k = 0;
    for (char** e = environ; e && *e; ++e) {
        if (!overridden(*e, env)) out[k++] = *e;
    }
    for (size_t i = 0; env[i]; ++i) {
        if (strchr(env[i], '=')) out[k++] = (char*)env[i];
    }
    out[k] = NULL;
    return out;
}

/* ── Starten ────────────────────────────────────────────────────────────── */

static nhal_status open_append(const char* path, int* fd) {
    *fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (*fd < 0) return nhal_posix_error(errno);
    *fd = high_fd(*fd);
    return *fd < 0 ? nhal_posix_error(errno) : nhal_status_ok();
}

/* ── Pseudo-Terminal ────────────────────────────────────────────────────── */

static pthread_mutex_t g_ptsname_lock = PTHREAD_MUTEX_INITIALIZER;

/* Programm im PATH suchen (wie execvp, aber vor fork). */
static bool search_path(const char* name, const char* const* env, char* out, size_t cap) {
    const char* path = NULL;
    for (size_t i = 0; env && env[i]; ++i) {
        if (strncmp(env[i], "PATH=", 5) == 0) path = env[i] + 5;
    }
    if (!path) path = getenv("PATH");
    if (!path) path = "/usr/bin:/bin";
    while (*path) {
        const char* end = strchr(path, ':');
        const size_t len = end ? (size_t)(end - path) : strlen(path);
        const int n = len ? snprintf(out, cap, "%.*s/%s", (int)len, path, name) : snprintf(out, cap, "./%s", name);
        struct stat sb;
        if (n > 0 && (size_t)n < cap && stat(out, &sb) == 0 && S_ISREG(sb.st_mode) && access(out, X_OK) == 0) return true;
        if (!end) break;
        path = end + 1;
    }
    return false;
}

static nhal_status spawn_pty(const nhal_proc_desc* d, const char* program, nhal_proc* p) {
    const uint16_t cols = d->struct_size >= offsetof(nhal_proc_desc, pty_cols) + sizeof d->pty_cols && d->pty_cols ? d->pty_cols : 80;
    const uint16_t rows = d->struct_size >= offsetof(nhal_proc_desc, pty_rows) + sizeof d->pty_rows && d->pty_rows ? d->pty_rows : 24;
    char resolved[PATH_MAX];
    if ((d->flags & NHAL_PROC_SEARCH_PATH) && !strchr(program, '/')) {
        if (!search_path(program, d->env, resolved, sizeof resolved)) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Programm nicht gefunden");
        program = resolved;
    }
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Pseudo-Terminal frei (posix_openpt)");
    master = high_fd(master);
    char slave_name[128];
    pthread_mutex_lock(&g_ptsname_lock);
    const char* name = (master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0) ? ptsname(master) : NULL;
    const bool named = name && strlen(name) < sizeof slave_name;
    if (named) memcpy(slave_name, name, strlen(name) + 1);
    pthread_mutex_unlock(&g_ptsname_lock);
    if (!named) {
        if (master >= 0) close(master);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Pseudo-Terminal ließ sich nicht einrichten");
    }
    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    ws.ws_col = cols;
    ws.ws_row = rows;
    ioctl(master, TIOCSWINSZ, &ws);

    /* Alles, was das Kind braucht, vor fork vorbereiten. */
    size_t n = 0;
    while (d->args && d->args[n]) ++n;
    const size_t argv_bytes = (n + 2u) * sizeof(char*);
    char** argv = (char**)g_alloc->alloc(g_alloc->user, argv_bytes, _Alignof(char*));
    char** envp = environ;
    size_t env_bytes = 0;
    if (argv && d->env) envp = build_env(d->env, &env_bytes);
    int report[2] = { -1, -1 };
    if (!argv || !envp || !make_pipe(report)) {
        if (argv) g_alloc->free(g_alloc->user, argv, argv_bytes);
        if (envp && envp != environ) g_alloc->free(g_alloc->user, envp, env_bytes);
        close(master);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Start");
    }
    argv[0] = (char*)d->program;
    for (size_t i = 0; i < n; ++i) argv[i + 1] = (char*)d->args[i];
    argv[n + 1] = NULL;
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536) max_fd = 65536;

    const pid_t pid = fork();
    if (pid == 0) {
        /* Kind: nur async-signal-sichere Aufrufe bis exec. */
        setsid();
        const int slave = open(slave_name, O_RDWR);
        int e = 0;
        if (slave < 0) e = errno;
        if (!e && ioctl(slave, TIOCSCTTY, 0) != 0 && errno != EPERM) e = errno; /* Linux: open hat es schon getan */
        if (!e) ioctl(slave, TIOCSWINSZ, &ws); /* macOS vergisst die Größe vom Master beim ersten Öffnen */
        if (!e && (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0)) e = errno;
        if (!e && d->cwd && chdir(d->cwd) != 0) e = errno;
        if (!e) {
            for (int fd = 3; fd < max_fd; ++fd) {
                if (fd != report[1]) close(fd);
            }
            struct sigaction dfl;
            memset(&dfl, 0, sizeof dfl);
            dfl.sa_handler = SIG_DFL;
            for (int sig = 1; sig < NSIG; ++sig) {
                if (sig != SIGKILL && sig != SIGSTOP) sigaction(sig, &dfl, NULL);
            }
            sigset_t none;
            sigemptyset(&none);
            sigprocmask(SIG_SETMASK, &none, NULL);
            execve(program, argv, envp);
            e = errno;
        }
        ssize_t w = write(report[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }
    const int fork_errno = errno;
    close(report[1]);
    g_alloc->free(g_alloc->user, argv, argv_bytes);
    if (envp != environ) g_alloc->free(g_alloc->user, envp, env_bytes);
    if (pid < 0) {
        close(report[0]);
        close(master);
        return nhal_posix_error(fork_errno);
    }
    int child_errno = 0;
    ssize_t got;
    do {
        got = read(report[0], &child_errno, sizeof child_errno);
    } while (got < 0 && errno == EINTR);
    close(report[0]);
    if (got == (ssize_t)sizeof child_errno) { /* exec gescheitert: Kind endet mit 127 */
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
        close(master);
        if (child_errno == ENOENT) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Programm nicht gefunden");
        if (child_errno == EACCES) return nhal_status_error(NHAL_ERR_IO, "Programm ist nicht ausführbar");
        if (child_errno == ENOEXEC) return bad("Datei ist kein Programm");
        return nhal_posix_error(child_errno);
    }
    nonblock(master);
    p->pid = pid;
    p->pty = true;
    p->out = master;
    return nhal_status_ok();
}

static nhal_status ps_resize(nhal_proc* p, uint16_t cols, uint16_t rows) {
    if (!p) return bad("p ist NULL");
    if (!p->pty) return bad("Ohne NHAL_PROC_PTY gestartet");
    if (!cols || !rows) return bad("cols und rows müssen größer als 0 sein");
    if (p->out < 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Terminal ist schon zu");
    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    ws.ws_col = cols;
    ws.ws_row = rows;
    if (ioctl(p->out, TIOCSWINSZ, &ws) != 0) return nhal_posix_error(errno);
    return nhal_status_ok();
}

static nhal_status ps_spawn(const nhal_proc_desc* d, nhal_proc** out) {
    if (!out) return bad("out ist NULL");
    *out = NULL;
    if (!d || d->struct_size < NHAL_PROC_DESC_MIN_SIZE) return bad("desc fehlt oder struct_size zu klein");
    if (!d->program || !d->program[0]) return bad("program fehlt");
    const uint32_t f = d->flags;
    if ((f & NHAL_PROC_PTY) && ((f & (NHAL_PROC_PIPE_STDIN | NHAL_PROC_PIPE_STDOUT | NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR)) ||
                                d->stdout_file || d->stderr_file))
        return bad("NHAL_PROC_PTY nicht zusammen mit Leitungen oder Dateien");
    if ((f & NHAL_PROC_PIPE_STDOUT) && d->stdout_file) return bad("PIPE_STDOUT und stdout_file schließen sich aus");
    if ((f & NHAL_PROC_PIPE_STDERR) && (f & NHAL_PROC_MERGE_STDERR)) return bad("PIPE_STDERR und MERGE_STDERR schließen sich aus");
    if (d->stderr_file && (f & (NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR)))
        return bad("stderr_file mit PIPE_STDERR oder MERGE_STDERR");
    reap_orphans();

    struct stat sb;
    if (d->cwd && (stat(d->cwd, &sb) != 0 || !S_ISDIR(sb.st_mode)))
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "Arbeitsordner gibt es nicht");
    /* Relativer Pfad gilt vom Ordner der App aus, nicht vom neuen Arbeitsordner. */
    char abs_program[PATH_MAX];
    const char* program = d->program;
    const bool search = (f & NHAL_PROC_SEARCH_PATH) && !strchr(program, '/');
    if (!search) {
        if (stat(program, &sb) != 0) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Programm nicht gefunden");
        if (S_ISDIR(sb.st_mode)) return bad("program ist ein Ordner");
        if (program[0] != '/' && d->cwd) {
            if (!realpath(program, abs_program)) return nhal_posix_error(errno);
            program = abs_program;
        }
    }

    nhal_proc* p = (nhal_proc*)g_alloc->alloc(g_alloc->user, sizeof *p, _Alignof(nhal_proc));
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Prozess");
    memset(p, 0, sizeof *p);
    p->in = p->out = p->err = -1;
    p->flags = f;
    if (f & NHAL_PROC_PTY) {
        const nhal_status pst = spawn_pty(d, program, p);
        if (pst.code) {
            g_alloc->free(g_alloc->user, p, sizeof *p);
            return pst;
        }
        pthread_mutex_lock(&g_lock);
        p->next = g_all;
        g_all = p;
        pthread_mutex_unlock(&g_lock);
        *out = p;
        return nhal_status_ok();
    }

    int in[2] = { -1, -1 }, po[2] = { -1, -1 }, pe[2] = { -1, -1 }, fo = -1, fe = -1;
    nhal_status st = nhal_status_ok();
    if ((f & NHAL_PROC_PIPE_STDIN) && !make_pipe(in)) st = nhal_posix_error(errno);
    if (!st.code && (f & NHAL_PROC_PIPE_STDOUT) && !make_pipe(po)) st = nhal_posix_error(errno);
    if (!st.code && (f & NHAL_PROC_PIPE_STDERR) && !make_pipe(pe)) st = nhal_posix_error(errno);
    if (!st.code && d->stdout_file) st = open_append(d->stdout_file, &fo);
    if (!st.code && d->stderr_file) st = open_append(d->stderr_file, &fe);

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    bool fa_ok = false, at_ok = false;
    char** envp = environ;
    size_t env_bytes = 0;
    if (!st.code && d->env) {
        envp = build_env(d->env, &env_bytes);
        if (!envp) st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Umgebung");
    }
    if (!st.code) fa_ok = posix_spawn_file_actions_init(&fa) == 0;
    if (!st.code) at_ok = posix_spawnattr_init(&at) == 0;
    if (!st.code && (!fa_ok || !at_ok)) st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "posix_spawn-Attribute");

    if (!st.code) {
        /* stdin */
        if (in[0] >= 0) posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        else posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        /* stdout, dann stderr (MERGE kopiert das fertige stdout) */
        if (po[1] >= 0) posix_spawn_file_actions_adddup2(&fa, po[1], 1);
        else if (fo >= 0) posix_spawn_file_actions_adddup2(&fa, fo, 1);
#if defined(__APPLE__)
        else posix_spawn_file_actions_addinherit_np(&fa, 1);
#endif
        if (f & NHAL_PROC_MERGE_STDERR) posix_spawn_file_actions_adddup2(&fa, 1, 2);
        else if (pe[1] >= 0) posix_spawn_file_actions_adddup2(&fa, pe[1], 2);
        else if (fe >= 0) posix_spawn_file_actions_adddup2(&fa, fe, 2);
#if defined(__APPLE__)
        else posix_spawn_file_actions_addinherit_np(&fa, 2);
#endif
        if (d->cwd) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
            posix_spawn_file_actions_addchdir_np(&fa, d->cwd);
#pragma GCC diagnostic pop
        }
        /* Eigene Gruppe (für terminate), Signale wie frisch, keine Maske. */
        short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
#if defined(__APPLE__)
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT; /* nur 0–2 erben */
#endif
        posix_spawnattr_setflags(&at, flags);
        posix_spawnattr_setpgroup(&at, 0);
        sigset_t all, none;
        sigfillset(&all);
        sigdelset(&all, SIGKILL);
        sigdelset(&all, SIGSTOP);
        sigemptyset(&none);
        posix_spawnattr_setsigdefault(&at, &all);
        posix_spawnattr_setsigmask(&at, &none);

        /* argv: Programm, Argumente, NULL */
        size_t n = 0;
        while (d->args && d->args[n]) ++n;
        const size_t argv_bytes = (n + 2u) * sizeof(char*);
        char** argv = (char**)g_alloc->alloc(g_alloc->user, argv_bytes, _Alignof(char*));
        if (!argv) {
            st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Argumente");
        } else {
            argv[0] = (char*)d->program;
            for (size_t i = 0; i < n; ++i) argv[i + 1] = (char*)d->args[i];
            argv[n + 1] = NULL;
            const int e = search ? posix_spawnp(&p->pid, program, &fa, &at, argv, envp)
                                 : posix_spawn(&p->pid, program, &fa, &at, argv, envp);
            g_alloc->free(g_alloc->user, argv, argv_bytes);
            if (e == ENOENT) st = nhal_status_error(NHAL_ERR_NOT_FOUND, "Programm nicht gefunden");
            else if (e == EACCES) st = nhal_status_error(NHAL_ERR_IO, "Programm ist nicht ausführbar");
            else if (e == ENOEXEC) st = bad("Datei ist kein Programm");
            else if (e) st = nhal_posix_error(e);
        }
    }
    if (fa_ok) posix_spawn_file_actions_destroy(&fa);
    if (at_ok) posix_spawnattr_destroy(&at);
    if (envp != environ && envp) g_alloc->free(g_alloc->user, envp, env_bytes);
    /* Seiten des Kindes schließen. */
    close_fd(&in[0]);
    close_fd(&po[1]);
    close_fd(&pe[1]);
    close_fd(&fo);
    close_fd(&fe);
    if (st.code) {
        close_fd(&in[1]);
        close_fd(&po[0]);
        close_fd(&pe[0]);
        g_alloc->free(g_alloc->user, p, sizeof *p);
        return st;
    }
    p->in = in[1];
    p->out = po[0];
    p->err = pe[0];
    if (p->in >= 0) {
        nonblock(p->in);
#if defined(F_SETNOSIGPIPE)
        fcntl(p->in, F_SETNOSIGPIPE, 1);
#endif
    }
    if (p->out >= 0) nonblock(p->out);
    if (p->err >= 0) nonblock(p->err);
    pthread_mutex_lock(&g_lock);
    p->next = g_all;
    g_all = p;
    pthread_mutex_unlock(&g_lock);
    *out = p;
    return nhal_status_ok();
}

static uint64_t ps_pid(const nhal_proc* p) { return p ? (uint64_t)p->pid : 0u; }

/* ── Ende abfragen ──────────────────────────────────────────────────────── */

static bool poll_exit(nhal_proc* p) {
    if (p->exited) return true;
    int ws = 0;
    const pid_t r = waitpid(p->pid, &ws, WNOHANG);
    if (r == 0) return false;
    p->exited = true;
    if (r < 0) { /* schon von jemand anderem eingesammelt (z. B. SIGCHLD ignoriert) */
        p->exit.exit_code = -1;
        p->exit.signal = 0;
    } else if (WIFSIGNALED(ws)) {
        p->exit.exit_code = -1;
        p->exit.signal = WTERMSIG(ws);
    } else {
        p->exit.exit_code = WIFEXITED(ws) ? WEXITSTATUS(ws) : -1;
        p->exit.signal = 0;
    }
    return true;
}

static nhal_status ps_status(nhal_proc* p, nhal_proc_exit* out) {
    if (!p) return bad("p ist NULL");
    if (!poll_exit(p)) return nhal_status_error(NHAL_ERR_BUSY, "Läuft noch");
    if (out) *out = p->exit;
    return nhal_status_ok();
}

/* ── Leitungen ──────────────────────────────────────────────────────────── */

static ssize_t write_nosigpipe(int fd, const void* data, size_t size) {
#if defined(F_SETNOSIGPIPE)
    return write(fd, data, size);
#else
    sigset_t pipe_set, old;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    sigset_t pending;
    sigpending(&pending);
    const bool was_pending = sigismember(&pending, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old);
    const ssize_t n = write(fd, data, size);
    const int saved = errno;
    if (n < 0 && saved == EPIPE && !was_pending) {
        const struct timespec zero = { 0, 0 };
        while (sigtimedwait(&pipe_set, NULL, &zero) < 0 && errno == EINTR) {}
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    errno = saved;
    return n;
#endif
}

static nhal_status ps_write(nhal_proc* p, const void* data, size_t size, size_t* written) {
    if (written) *written = 0;
    if (!p || (!data && size)) return bad("p oder data fehlt");
    const int fd = p->pty ? p->out : p->in;
    if (p->pty && fd < 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Terminal ist zu (Programm beendet)");
    if (fd < 0) return bad("Ohne NHAL_PROC_PIPE_STDIN oder Eingabe schon geschlossen");
    if (!size) return nhal_status_ok();
    for (;;) {
        const ssize_t n = write_nosigpipe(fd, data, size);
        if (n >= 0) {
            if (written) *written = (size_t)n;
            return nhal_status_ok();
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Leitung gerade voll");
        if (errno == EPIPE || (p->pty && errno == EIO)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Programm liest nicht mehr (beendet)");
        return nhal_posix_error(errno);
    }
}

static nhal_status ps_close_stdin(nhal_proc* p) {
    if (!p) return bad("p ist NULL");
    if (p->pty) return bad("Mit NHAL_PROC_PTY: Dateiende als Strg+D (0x04) schreiben");
    if (p->in < 0 && !(p->flags & NHAL_PROC_PIPE_STDIN)) return bad("Ohne NHAL_PROC_PIPE_STDIN");
    close_fd(&p->in);
    return nhal_status_ok();
}

static int* stream_fd(nhal_proc* p, nhal_proc_stream s, bool** eof) {
    if (s == NHAL_PROC_STDOUT) {
        *eof = &p->out_eof;
        return &p->out;
    }
    *eof = &p->err_eof;
    return &p->err;
}

static nhal_status ps_read(nhal_proc* p, nhal_proc_stream s, void* buffer, size_t capacity, size_t* received) {
    if (received) *received = 0;
    if (!p || (!buffer && capacity)) return bad("p oder buffer fehlt");
    if (s != NHAL_PROC_STDOUT && s != NHAL_PROC_STDERR) return bad("Unbekannte Leitung");
    if (p->pty && s == NHAL_PROC_STDERR) return bad("Mit NHAL_PROC_PTY kommt alles über NHAL_PROC_STDOUT");
    bool* eof;
    int* fd = stream_fd(p, s, &eof);
    if (*fd < 0) {
        if (*eof) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Leitung zu und leer");
        return bad(s == NHAL_PROC_STDOUT ? "Ohne NHAL_PROC_PIPE_STDOUT" : "Ohne NHAL_PROC_PIPE_STDERR");
    }
    if (!capacity) return nhal_status_ok();
    for (;;) {
        const ssize_t n = read(*fd, buffer, capacity);
        if (n > 0) {
            if (received) *received = (size_t)n;
            return nhal_status_ok();
        }
        if (n == 0 || (p->pty && errno == EIO)) { /* PTY: EIO, sobald niemand mehr das Terminal offen hat */
            close_fd(fd);
            *eof = true;
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Leitung zu und leer");
        }
        if (errno == EINTR) continue;
        if ((errno == EAGAIN || errno == EWOULDBLOCK) && p->pty && poll_exit(p)) {
            /* macOS meldet am Master kein Ende; ist das Programm fort und nichts mehr da, ist es zu. */
            close_fd(fd);
            *eof = true;
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Leitung zu und leer");
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
        return nhal_posix_error(errno);
    }
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static nhal_status ps_wait(nhal_proc* p, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!p) return bad("p ist NULL");
    const uint32_t known = NHAL_PROC_READABLE_STDOUT | NHAL_PROC_READABLE_STDERR | NHAL_PROC_EXITED;
    if (!events || (events & ~known)) return bad("events leer oder unbekannt");
    if ((events & NHAL_PROC_READABLE_STDOUT) && p->out < 0 && !p->out_eof) return bad("Ohne NHAL_PROC_PIPE_STDOUT");
    if ((events & NHAL_PROC_READABLE_STDERR) && p->err < 0 && !p->err_eof) return bad("Ohne NHAL_PROC_PIPE_STDERR");
    const uint64_t start = now_ns();
    /* PTY: Linux meldet am Master nach dem Ende POLLHUP; macOS meldet weiter nichts, darum dort mit dem Ende als lesbar zählen. */
    for (;;) {
        uint32_t r = 0;
        /* Zu und leer zählt als lesbar: read() meldet dann UNAVAILABLE statt ewig zu warten. */
        if ((events & NHAL_PROC_READABLE_STDOUT) && p->out_eof) r |= NHAL_PROC_READABLE_STDOUT;
        if ((events & NHAL_PROC_READABLE_STDERR) && p->err_eof) r |= NHAL_PROC_READABLE_STDERR;
        if ((events & NHAL_PROC_EXITED) && poll_exit(p)) r |= NHAL_PROC_EXITED;
        if (p->pty && (events & NHAL_PROC_READABLE_STDOUT) && p->out >= 0 && poll_exit(p)) r |= NHAL_PROC_READABLE_STDOUT;
        struct pollfd fds[2];
        nfds_t nf = 0;
        if ((events & NHAL_PROC_READABLE_STDOUT) && p->out >= 0) fds[nf++] = (struct pollfd){ p->out, POLLIN, 0 };
        if ((events & NHAL_PROC_READABLE_STDERR) && p->err >= 0) fds[nf++] = (struct pollfd){ p->err, POLLIN, 0 };
        const uint64_t spent = now_ns() - start;
        int ms = 0;
        if (!r && spent < timeout_ns) {
            const uint64_t left = timeout_ns - spent;
            const uint64_t left_ms = (left + 999999u) / 1000000u;
            ms = left_ms > 1000u ? 1000 : (int)left_ms;
            if ((events & NHAL_PROC_EXITED) && ms > 10) ms = 10; /* Ende alle 10 ms prüfen */
        }
        const int pr = nf ? poll(fds, nf, ms) : (ms ? (usleep((useconds_t)ms * 1000u), 0) : 0);
        if (pr < 0 && errno != EINTR) return nhal_posix_error(errno);
        for (nfds_t i = 0; pr > 0 && i < nf; ++i) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            r |= fds[i].fd == p->out ? NHAL_PROC_READABLE_STDOUT : NHAL_PROC_READABLE_STDERR;
        }
        if (r) {
            if (ready) *ready = r;
            return nhal_status_ok();
        }
        if (now_ns() - start >= timeout_ns) return nhal_status_error(NHAL_ERR_BUSY, "Zeit um");
    }
}

/* ── Beenden ────────────────────────────────────────────────────────────── */

static nhal_status ps_terminate(nhal_proc* p, bool force) {
    if (!p) return bad("p ist NULL");
    const int sig = force ? SIGKILL : SIGTERM;
    /* Die Gruppe lebt, solange eines ihrer Mitglieder lebt; ihre ID wird so lange nicht neu vergeben. */
    if (kill(-p->pid, sig) == 0) return nhal_status_ok();
    if (errno == ESRCH) {
        if (!p->exited && kill(p->pid, sig) != 0 && errno != ESRCH) return nhal_posix_error(errno);
        return nhal_status_ok(); /* schon alles beendet */
    }
    return nhal_posix_error(errno);
}

static void unlink_proc(nhal_proc* p) {
    pthread_mutex_lock(&g_lock);
    for (nhal_proc** q = &g_all; *q; q = &(*q)->next) {
        if (*q == p) {
            *q = p->next;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
}

/* Griff abbauen: ohne KEEP_RUNNING Gruppe hart beenden und einsammeln. */
static void finish(nhal_proc* p) {
    close_fd(&p->in);
    close_fd(&p->out);
    close_fd(&p->err);
    if (!(p->flags & NHAL_PROC_KEEP_RUNNING)) {
        kill(-p->pid, SIGKILL);
        if (!p->exited) {
            kill(p->pid, SIGKILL);
            while (waitpid(p->pid, NULL, 0) < 0 && errno == EINTR) {}
        }
    } else if (!poll_exit(p)) {
        add_orphan(p->pid);
    }
    g_alloc->free(g_alloc->user, p, sizeof *p);
}

static void ps_close(nhal_proc* p) {
    if (!p) return;
    unlink_proc(p);
    finish(p);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    g_all = NULL;
    memset(g_orphans, 0, sizeof g_orphans);
    return nhal_status_ok();
}

/* Offene Griffe abbauen (sie gelten danach nicht mehr). */
static void feature_shutdown(void) {
    pthread_mutex_lock(&g_lock);
    nhal_proc* p = g_all;
    g_all = NULL;
    pthread_mutex_unlock(&g_lock);
    while (p) {
        nhal_proc* next = p->next;
        finish(p);
        p = next;
    }
    reap_orphans();
}

static const nhal_proc_spawn_v1 table = {
    sizeof(nhal_proc_spawn_v1), ps_spawn, ps_pid, ps_write, ps_close_stdin, ps_read, ps_wait, ps_status, ps_terminate, ps_close,
    ps_resize,
};

const nhal_feature_impl nhal_impl_proc_spawn = { 1u, feature_init, feature_shutdown, &table };
