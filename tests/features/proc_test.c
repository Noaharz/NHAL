/*
 * proc.spawn: Programme starten und beaufsichtigen – mit dem Hilfsprogramm
 * proc_child (NHAL_PROC_CHILD). Prüft Argumente ohne Shell, Umgebung,
 * Arbeitsordner, Leitungen in beide Richtungen, Exit-Codes, Beenden der
 * ganzen Gruppe samt Enkel, Ausgabe in Dateien, KEEP_RUNNING und die
 * Fehlerwege.
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "nhal/features/proc/spawn.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#define mkdir_one(p) _mkdir(p)
#define usleep(us) Sleep((DWORD)((us) / 1000))
#else
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#define mkdir_one(p) mkdir(p, 0755)
#endif

#ifndef NHAL_PROC_CHILD
#error "NHAL_PROC_CHILD (Pfad zu proc_child) fehlt"
#endif

static const nhal_proc_spawn_v1* P;
static const uint64_t SEC = 1000000000ull;

static bool alive(uint64_t pid) {
#if defined(_WIN32)
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return false;
    const bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return running;
#else
    if (kill((pid_t)pid, 0) != 0) return false;
#if defined(__linux__)
    /* Beendet, aber nicht eingesammelt (Zombie): zählt als weg. In Containern
     * sammelt PID 1 verwaiste Prozesse oft nicht ein. */
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/%llu/stat", (unsigned long long)pid);
    FILE* f = fopen(path, "r");
    if (f) {
        const size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = '\0';
        const char* close_paren = strrchr(buf, ')');
        if (close_paren && close_paren[1] == ' ' && close_paren[2] == 'Z') return false;
    }
#endif
    return true;
#endif
}

static void kill_pid(uint64_t pid) {
#if defined(_WIN32)
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (h) {
        TerminateProcess(h, 1);
        CloseHandle(h);
    }
#else
    kill((pid_t)pid, SIGKILL);
#endif
}

/* Bis zu 2 s darauf warten, dass pid weg ist (Einsammeln durch init dauert kurz). */
static bool gone_soon(uint64_t pid) {
    for (int i = 0; i < 200; ++i) {
        if (!alive(pid)) return true;
        usleep(10000);
    }
    return false;
}

static nhal_proc* start(const char* const* args, uint32_t flags) {
    const nhal_proc_desc d = { sizeof d, NHAL_PROC_CHILD, args, NULL, NULL, flags, NULL, NULL };
    nhal_proc* p = NULL;
    CHECK_OK(P->spawn(&d, &p));
    return p;
}

/* Ganze Leitung lesen, bis sie zu ist (höchstens 10 s). \r fällt weg (Windows-Konsole). */
static void read_all(nhal_proc* p, nhal_proc_stream s, char* out, size_t cap) {
    size_t n = 0;
    out[0] = '\0';
    const uint32_t ev = s == NHAL_PROC_STDOUT ? NHAL_PROC_READABLE_STDOUT : NHAL_PROC_READABLE_STDERR;
    for (int i = 0; i < 1000; ++i) {
        char buf[256];
        size_t got = 0;
        const nhal_status st = P->read(p, s, buf, sizeof buf, &got);
        if (st.code == NHAL_ERR_UNAVAILABLE) break;
        if (st.code == NHAL_ERR_BUSY) {
            uint32_t r = 0;
            P->wait(p, ev, SEC / 100, &r);
            continue;
        }
        CHECK_OK(st);
        for (size_t k = 0; k < got && n + 1 < cap; ++k) {
            if (buf[k] != '\r') out[n++] = buf[k];
        }
        out[n] = '\0';
    }
}

static nhal_proc_exit wait_exit(nhal_proc* p) {
    nhal_proc_exit e = { -2, -2 };
    uint32_t r = 0;
    CHECK_OK(P->wait(p, NHAL_PROC_EXITED, 10 * SEC, &r));
    CHECK(r == NHAL_PROC_EXITED);
    CHECK_OK(P->status(p, &e));
    return e;
}

static void errors(void) {
    nhal_proc* p = NULL;
    CHECK(P->spawn(NULL, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    const nhal_proc_desc small = { 4, NHAL_PROC_CHILD, NULL, NULL, NULL, 0, NULL, NULL };
    CHECK(P->spawn(&small, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    const nhal_proc_desc missing = { sizeof missing, "gibt-es-nicht/programm", NULL, NULL, NULL, 0, NULL, NULL };
    CHECK(P->spawn(&missing, &p).code == NHAL_ERR_NOT_FOUND && !p);
    const nhal_proc_desc nowhere = { sizeof nowhere, "nhal-gibt-es-nicht", NULL, NULL, NULL, NHAL_PROC_SEARCH_PATH, NULL, NULL };
    CHECK(P->spawn(&nowhere, &p).code == NHAL_ERR_NOT_FOUND && !p);
    const nhal_proc_desc no_cwd = { sizeof no_cwd, NHAL_PROC_CHILD, NULL, "gibt-es-nicht-ordner", NULL, 0, NULL, NULL };
    CHECK(P->spawn(&no_cwd, &p).code == NHAL_ERR_NOT_FOUND && !p);
    const nhal_proc_desc clash = { sizeof clash, NHAL_PROC_CHILD, NULL, NULL, NULL, NHAL_PROC_PIPE_STDOUT, "x.log", NULL };
    CHECK(P->spawn(&clash, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    const nhal_proc_desc clash2 = { sizeof clash2, NHAL_PROC_CHILD, NULL, NULL, NULL,
                                    NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR, NULL, NULL };
    CHECK(P->spawn(&clash2, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    /* Ohne Leitung: read/write melden das. */
    const char* const a[] = { "exit", "0", NULL };
    p = start(a, 0);
    if (!p) return;
    char buf[8];
    size_t n = 0;
    CHECK(P->read(p, NHAL_PROC_STDOUT, buf, sizeof buf, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(P->write(p, "x", 1, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(wait_exit(p).exit_code == 0);
    P->close(p);
    printf("proc_test: Fehlerwege (fehlendes Programm, fehlender Ordner, widersprüchliche Flags)\n");
}

static void arguments(void) {
    /* Ohne Shell: Leerzeichen, Anführungszeichen, $, ;, leere und Umlaute kommen unverändert an. */
    const char* const a[] = { "args", "a b", "\"q\"", "$HOME", "x;y", "", "grüß", "back\\slash\\", NULL };
    nhal_proc* p = start(a, NHAL_PROC_PIPE_STDOUT);
    if (!p) return;
    char out[512];
    read_all(p, NHAL_PROC_STDOUT, out, sizeof out);
    CHECK(strcmp(out, "[a b]\n[\"q\"]\n[$HOME]\n[x;y]\n[]\n[grüß]\n[back\\slash\\]\n") == 0);
    if (strcmp(out, "[a b]\n[\"q\"]\n[$HOME]\n[x;y]\n[]\n[grüß]\n[back\\slash\\]\n") != 0) fprintf(stderr, "Ausgabe: %s\n", out);
    CHECK(wait_exit(p).exit_code == 0);
    CHECK(P->pid(p) != 0);
    P->close(p);
    printf("proc_test: Argumente ohne Shell unverändert\n");
}

static void environment_and_cwd(void) {
#if defined(_WIN32)
    _putenv("NHAL_PROC_GONE=1");
#else
    setenv("NHAL_PROC_GONE", "1", 1);
#endif
    const char* const env[] = { "NHAL_PROC_X=hallo welt", "NHAL_PROC_GONE", NULL };
    const char* const a1[] = { "env", "NHAL_PROC_X", NULL };
    const char* const a2[] = { "env", "NHAL_PROC_GONE", NULL };
    char out[256];
    for (int i = 0; i < 2; ++i) {
        const nhal_proc_desc d = { sizeof d, NHAL_PROC_CHILD, i ? a2 : a1, NULL, env, NHAL_PROC_PIPE_STDOUT, NULL, NULL };
        nhal_proc* p = NULL;
        CHECK_OK(P->spawn(&d, &p));
        if (!p) return;
        read_all(p, NHAL_PROC_STDOUT, out, sizeof out);
        CHECK(strcmp(out, i ? "<fehlt>\n" : "hallo welt\n") == 0);
        wait_exit(p);
        P->close(p);
    }
    mkdir_one("nhal-proc-ordner");
    const char* const a3[] = { "cwd", NULL };
    const nhal_proc_desc d = { sizeof d, NHAL_PROC_CHILD, a3, "nhal-proc-ordner", NULL, NHAL_PROC_PIPE_STDOUT, NULL, NULL };
    nhal_proc* p = NULL;
    CHECK_OK(P->spawn(&d, &p)); /* relativer Programmpfad gilt trotz cwd vom Ordner der App aus */
    if (!p) return;
    read_all(p, NHAL_PROC_STDOUT, out, sizeof out);
    CHECK(strstr(out, "nhal-proc-ordner\n") != NULL);
    wait_exit(p);
    P->close(p);
    printf("proc_test: Umgebung (setzen, entfernen) und Arbeitsordner\n");
}

static void pipes(void) {
    const char* const echo[] = { "echo", NULL };
    nhal_proc* p = start(echo, NHAL_PROC_PIPE_STDIN | NHAL_PROC_PIPE_STDOUT);
    if (!p) return;
    const char* msg = "hallo welt\n";
    size_t sent = 0;
    for (int i = 0; i < 100 && sent < strlen(msg); ++i) {
        size_t n = 0;
        const nhal_status st = P->write(p, msg + sent, strlen(msg) - sent, &n);
        if (st.code == NHAL_ERR_BUSY) continue;
        CHECK_OK(st);
        sent += n;
    }
    CHECK_OK(P->close_stdin(p));
    char out[256];
    read_all(p, NHAL_PROC_STDOUT, out, sizeof out);
    CHECK(strcmp(out, "HALLO WELT\n") == 0);
    CHECK(wait_exit(p).exit_code == 0);
    P->close(p);

    const char* const both[] = { "both", NULL };
    p = start(both, NHAL_PROC_PIPE_STDOUT | NHAL_PROC_PIPE_STDERR);
    if (!p) return;
    char err[64];
    read_all(p, NHAL_PROC_STDOUT, out, sizeof out);
    read_all(p, NHAL_PROC_STDERR, err, sizeof err);
    CHECK(strcmp(out, "aus\n") == 0 && strcmp(err, "fehler\n") == 0);
    wait_exit(p);
    P->close(p);

    p = start(both, NHAL_PROC_PIPE_STDOUT | NHAL_PROC_MERGE_STDERR);
    if (!p) return;
    read_all(p, NHAL_PROC_STDOUT, out, sizeof out);
    CHECK(strstr(out, "aus\n") && strstr(out, "fehler\n"));
    wait_exit(p);
    P->close(p);
    printf("proc_test: Leitungen (Eingabe, Ausgabe, Fehler getrennt und zusammen)\n");
}

static void exit_codes(void) {
    const char* const a[] = { "exit", "7", NULL };
    nhal_proc* p = start(a, NHAL_PROC_PIPE_STDIN);
    if (!p) return;
    const nhal_proc_exit e = wait_exit(p);
    CHECK(e.exit_code == 7 && e.signal == 0);
    /* Eingabe eines beendeten Programms: UNAVAILABLE, kein Absturz durch SIGPIPE. */
    size_t n = 0;
    nhal_status w = P->write(p, "x", 1, &n);
    for (int i = 0; i < 10 && w.code == NHAL_OK; ++i) w = P->write(p, "x", 1, &n);
    CHECK(w.code == NHAL_ERR_UNAVAILABLE);
    P->close(p);

    /* Im PATH gesucht: die Shell des Systems. */
#if defined(_WIN32)
    const char* const sh_args[] = { "/c", "exit 3", NULL };
    const nhal_proc_desc d = { sizeof d, "cmd", sh_args, NULL, NULL, NHAL_PROC_SEARCH_PATH, NULL, NULL };
#else
    const char* const sh_args[] = { "-c", "exit 3", NULL };
    const nhal_proc_desc d = { sizeof d, "sh", sh_args, NULL, NULL, NHAL_PROC_SEARCH_PATH, NULL, NULL };
#endif
    p = NULL;
    CHECK_OK(P->spawn(&d, &p));
    if (!p) return;
    CHECK(wait_exit(p).exit_code == 3);
    P->close(p);
    printf("proc_test: Exit-Codes, Schreiben nach dem Ende, Suche im PATH\n");
}

static void supervise(void) {
    /* Läuft noch: status BUSY, wait mit kurzer Zeit BUSY. */
    const char* const sl[] = { "sleep", NULL };
    nhal_proc* p = start(sl, 0);
    if (!p) return;
    nhal_proc_exit e;
    uint32_t r = 0;
    CHECK(P->status(p, &e).code == NHAL_ERR_BUSY);
    CHECK(P->wait(p, NHAL_PROC_EXITED, SEC / 20, &r).code == NHAL_ERR_BUSY && r == 0);
    const nhal_status soft = P->terminate(p, false);
#if defined(_WIN32)
    CHECK(soft.code == NHAL_ERR_UNSUPPORTED); /* kein Fenster: höflich geht nicht */
    CHECK_OK(P->terminate(p, true));
    e = wait_exit(p);
    CHECK(e.signal == 0);
#else
    CHECK_OK(soft);
    e = wait_exit(p);
    CHECK(e.signal == SIGTERM);
#endif
    CHECK_OK(P->terminate(p, true)); /* schon beendet: OK */
    P->close(p);

    /* Ganze Gruppe: Enkel endet mit. */
    const char* const tree[] = { "tree", NHAL_PROC_CHILD, NULL };
    p = start(tree, NHAL_PROC_PIPE_STDOUT);
    if (!p) return;
    char line[64] = { 0 };
    size_t n = 0, got = 0;
    for (int i = 0; i < 500 && !strchr(line, '\n'); ++i) {
        const nhal_status st = P->read(p, NHAL_PROC_STDOUT, line + n, sizeof line - 1 - n, &got);
        if (st.code == NHAL_OK) n += got;
        else P->wait(p, NHAL_PROC_READABLE_STDOUT, SEC / 50, &r);
    }
    const uint64_t grandchild = strtoull(line, NULL, 10);
    CHECK(grandchild != 0 && alive(grandchild));
    CHECK_OK(P->terminate(p, true));
    wait_exit(p);
    CHECK(grandchild && gone_soon(grandchild));
    P->close(p);

    /* close() eines laufenden Programms beendet es; mit KEEP_RUNNING nicht. */
    p = start(sl, 0);
    if (!p) return;
    const uint64_t pid = P->pid(p);
    P->close(p);
    CHECK(gone_soon(pid));
    p = start(sl, NHAL_PROC_KEEP_RUNNING);
    if (!p) return;
    const uint64_t keep = P->pid(p);
    P->close(p);
    usleep(100000);
    CHECK(alive(keep));
    kill_pid(keep); /* das Einsammeln übernimmt NHAL beim nächsten spawn bzw. shutdown */
    printf("proc_test: Aufsicht (höflich und hart beenden, Enkel endet mit, close, KEEP_RUNNING)\n");
}

static void to_files(void) {
    remove("nhal-proc.log");
    const char* const a[] = { "args", "x", NULL };
    for (int i = 0; i < 2; ++i) {
        const nhal_proc_desc d = { sizeof d, NHAL_PROC_CHILD, a, NULL, NULL, NHAL_PROC_MERGE_STDERR, "nhal-proc.log", NULL };
        nhal_proc* p = NULL;
        CHECK_OK(P->spawn(&d, &p));
        if (!p) return;
        CHECK(wait_exit(p).exit_code == 0);
        P->close(p);
    }
    FILE* f = fopen("nhal-proc.log", "rb");
    CHECK(f != NULL);
    if (!f) return;
    char buf[64] = { 0 }, clean[64] = { 0 };
    const size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    for (size_t i = 0, k = 0; i < n; ++i) {
        if (buf[i] != '\r') clean[k++] = buf[i];
    }
    CHECK(strcmp(clean, "[x]\n[x]\n") == 0); /* angehängt, nicht überschrieben */
    remove("nhal-proc.log");
    printf("proc_test: Ausgabe an eine Datei angehängt\n");
}

/* Pseudo-Terminal: das Kind sieht ein Terminal mit der verlangten Größe, liest eine getippte Zeile. */
static void pty(void) {
    CHECK(nhal_proc_has_pty(P));
    if (!nhal_proc_has_pty(P)) return;
    const char* const a[] = { "tty", NULL };
    nhal_proc_desc d = { sizeof d, NHAL_PROC_CHILD, a, NULL, NULL, NHAL_PROC_PTY, NULL, NULL, 100, 30 };
    nhal_proc* p = NULL;
    const nhal_status st = P->spawn(&d, &p);
#if defined(_WIN32)
    if (st.code == NHAL_ERR_UNSUPPORTED) {
        printf("proc_test: PTY hier nicht verfügbar (%s)\n", st.reason);
        return;
    }
#endif
    CHECK_OK(st);
    if (!p) return;
    /* Erste Zeile abwarten, dann tippen. Das Terminal gibt Getipptes zurück (Echo). */
    char out[2048];
    size_t n = 0;
    out[0] = '\0';
    bool typed = false;
    for (int i = 0; i < 1000; ++i) {
        char buf[256];
        size_t got = 0;
        const nhal_status r = P->read(p, NHAL_PROC_STDOUT, buf, sizeof buf, &got);
        if (r.code == NHAL_ERR_UNAVAILABLE) break;
        if (r.code == NHAL_ERR_BUSY) {
            uint32_t ev = 0;
            P->wait(p, NHAL_PROC_READABLE_STDOUT, SEC / 100, &ev);
            continue;
        }
        CHECK_OK(r);
        for (size_t k = 0; k < got && n + 1 < sizeof out; ++k) out[n++] = buf[k];
        out[n] = '\0';
        if (!typed && strstr(out, "tty ")) {
            CHECK_OK(P->resize(p, 120, 40)); /* während es läuft */
            size_t w = 0;
            CHECK_OK(P->write(p, "hallo pty\r", 10, &w));
            CHECK(w == 10);
            typed = true;
        }
    }
    CHECK(strstr(out, "tty ja 100x30") != NULL);
    CHECK(strstr(out, "<HALLO PTY>") != NULL);
    if (!strstr(out, "<HALLO PTY>") || !strstr(out, "tty ja 100x30")) fprintf(stderr, "PTY-Ausgabe: %s\n", out);
    CHECK(wait_exit(p).exit_code == 0);
    size_t got = 0;
    char buf[8];
    CHECK(P->read(p, NHAL_PROC_STDERR, buf, sizeof buf, &got).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(P->close_stdin(p).code == NHAL_ERR_INVALID_ARGUMENT);
    P->close(p);

    /* PTY verträgt sich nicht mit Leitungen; resize ohne PTY ist ein Fehler */
    d.flags = NHAL_PROC_PTY | NHAL_PROC_PIPE_STDOUT;
    CHECK(P->spawn(&d, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    const char* const e[] = { "exit", "0", NULL };
    p = start(e, 0);
    if (p) {
        CHECK(P->resize(p, 80, 24).code == NHAL_ERR_INVALID_ARGUMENT);
        wait_exit(p);
        P->close(p);
    }
    /* Alter Aufrufer: struct_size ohne die PTY-Felder gilt weiter */
    nhal_proc_desc old = { NHAL_PROC_DESC_MIN_SIZE, NHAL_PROC_CHILD, e, NULL, NULL, 0, NULL, NULL, 0, 0 };
    CHECK_OK(P->spawn(&old, &p));
    if (p) {
        wait_exit(p);
        P->close(p);
    }
    printf("proc_test: Pseudo-Terminal (Größe, Eingabe, resize), alte struct_size\n");
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_PROC_SPAWN, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    P = nhal_get_proc_spawn_v1(ctx);
    if (!P) return check_report("proc_test");
    errors();
    arguments();
    environment_and_cwd();
    pipes();
    exit_codes();
    supervise();
    to_files();
    pty();
    /* Ein noch laufendes Programm räumt nhal_shutdown ab. */
    const char* const sl[] = { "sleep", NULL };
    nhal_proc* left = start(sl, 0);
    const uint64_t pid = left ? P->pid(left) : 0;
    nhal_shutdown(ctx);
    CHECK(!pid || gone_soon(pid));
    printf("proc_test: nhal_shutdown beendet offene Programme\n");
    return check_report("proc_test");
}
