/*
 * proc.spawn auf Xernel: Xernel startet nur Boot-Images, darum startet der
 * Test sich selbst (argv[0] ist der Image-Name) mit einem Auftrag als erstem
 * Argument. Prüft Exit-Code, Argumente, Umgebung, Warten mit Frist,
 * terminate, close eines laufenden Programms und die abgelehnten Wege
 * (Leitungen, Dateien, Arbeitsordner, KEEP_RUNNING).
 */
#include "nhal/features/proc/spawn.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const nhal_proc_spawn_v1* P;
static const uint64_t SEC = 1000000000ull;
static const char* g_self;

/* Kindrolle: Auftrag in argv[1]. */
static int child(int argc, char** argv) {
    const char* cmd = argv[1];
    if (!strcmp(cmd, "--exit") && argc == 3) return atoi(argv[2]);
    if (!strcmp(cmd, "--args")) {
        /* Erwartet: "a b", "", "grüß" */
        return argc == 5 && !strcmp(argv[2], "a b") && !strcmp(argv[3], "") && !strcmp(argv[4], "grüß") ? 0 : 1;
    }
    if (!strcmp(cmd, "--env") && argc == 3) {
        /* argv[2]: Variable, die der Elternprozess hatte und hier entfernt ist ("-" = keine) */
        const char* x = getenv("NHAL_PROC_X");
        const bool gone = !strcmp(argv[2], "-") || getenv(argv[2]) == NULL;
        return x && !strcmp(x, "hallo welt") && gone ? 0 : 1;
    }
    if (!strcmp(cmd, "--sleep")) {
        for (;;) sleep(1);
    }
    return 99;
}

static nhal_proc* start(const char* const* args, const char* const* env) {
    const nhal_proc_desc d = { sizeof d, g_self, args, NULL, env, 0, NULL, NULL };
    nhal_proc* p = NULL;
    CHECK_OK(P->spawn(&d, &p));
    return p;
}

static nhal_proc_exit wait_exit(nhal_proc* p) {
    nhal_proc_exit e = { -2, -2 };
    uint32_t r = 0;
    CHECK_OK(P->wait(p, NHAL_PROC_EXITED, 30 * SEC, &r));
    CHECK(r == NHAL_PROC_EXITED);
    CHECK_OK(P->status(p, &e));
    return e;
}

static void exit_codes_and_args(void) {
    const char* const a[] = { "--exit", "7", NULL };
    nhal_proc* p = start(a, NULL);
    if (!p) return;
    CHECK(P->pid(p) != 0);
    nhal_proc_exit e = wait_exit(p);
    CHECK(e.exit_code == 7 && e.signal == 0);
    P->close(p);

    const char* const b[] = { "--args", "a b", "", "grüß", NULL };
    p = start(b, NULL);
    if (!p) return;
    CHECK(wait_exit(p).exit_code == 0);
    P->close(p);

    /* Entfernen prüfen an einer Variable, die init dieser App wirklich gegeben hat. */
    const char* drop = getenv("XERNEL_DATA_DIR") ? "XERNEL_DATA_DIR" : getenv("XERNEL_NAMES") ? "XERNEL_NAMES" : NULL;
    if (!drop) printf("proc_xernel_test: keine Umgebung von init – Entfernen nicht geprüft\n");
    const char* const env[] = { "NHAL_PROC_X=hallo welt", drop, NULL };
    const char* const c[] = { "--env", drop ? drop : "-", NULL };
    p = start(c, env);
    if (!p) return;
    CHECK(wait_exit(p).exit_code == 0);
    P->close(p);
    printf("proc_xernel_test: Exit-Code, Argumente und Umgebung\n");
}

static void supervise(void) {
    const char* const a[] = { "--sleep", NULL };
    nhal_proc* p = start(a, NULL);
    if (!p) return;
    uint32_t r = 7;
    nhal_proc_exit e;
    CHECK(P->wait(p, NHAL_PROC_EXITED, SEC / 5, &r).code == NHAL_ERR_BUSY && r == 0);
    CHECK(P->status(p, &e).code == NHAL_ERR_BUSY);
    CHECK_OK(P->terminate(p, false));
    e = wait_exit(p);
    CHECK(e.signal == 15);
    CHECK_OK(P->terminate(p, true)); /* schon beendet: OK */
    P->close(p);

    /* close eines laufenden Programms beendet es (kein Hängen, kein Leck). */
    p = start(a, NULL);
    if (p) P->close(p);
    printf("proc_xernel_test: Warten mit Frist, terminate, close beim Laufen\n");
}

static void rejected(void) {
    const char* const a[] = { "--exit", "0", NULL };
    const uint32_t bad_flags[] = { NHAL_PROC_PIPE_STDOUT, NHAL_PROC_PIPE_STDIN, NHAL_PROC_MERGE_STDERR, NHAL_PROC_KEEP_RUNNING, NHAL_PROC_PTY };
    nhal_proc* p = NULL;
    for (size_t i = 0; i < sizeof bad_flags / sizeof bad_flags[0]; ++i) {
        const nhal_proc_desc d = { sizeof d, g_self, a, NULL, NULL, bad_flags[i], NULL, NULL };
        CHECK(P->spawn(&d, &p).code == NHAL_ERR_UNSUPPORTED && !p);
    }
    const nhal_proc_desc file = { sizeof file, g_self, a, NULL, NULL, 0, "/x.log", NULL };
    CHECK(P->spawn(&file, &p).code == NHAL_ERR_UNSUPPORTED && !p);
    const nhal_proc_desc cwd = { sizeof cwd, g_self, a, "/data", NULL, 0, NULL, NULL };
    CHECK(P->spawn(&cwd, &p).code == NHAL_ERR_UNSUPPORTED && !p);
    const nhal_proc_desc missing = { sizeof missing, "gibt-es-nicht.elf", NULL, NULL, NULL, 0, NULL, NULL };
    CHECK(P->spawn(&missing, &p).code == NHAL_ERR_NOT_FOUND && !p);
    const nhal_proc_desc path = { sizeof path, "/bin/ls", NULL, NULL, NULL, 0, NULL, NULL };
    CHECK(P->spawn(&path, &p).code == NHAL_ERR_NOT_FOUND && !p);
    CHECK(P->spawn(NULL, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    printf("proc_xernel_test: Leitungen, Dateien, Ordner, KEEP_RUNNING, PTY abgelehnt; fehlendes Image\n");
}

int main(int argc, char** argv) {
    if (argc >= 2 && argv[1][0] == '-' && argv[1][1] == '-') return child(argc, argv);
    g_self = argc > 0 && argv[0] && argv[0][0] ? argv[0] : NULL;
    nhal_context* ctx = NULL;
    const nhal_request req[] = { { NHAL_FEATURE_PROC_SPAWN, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &ctx));
    P = nhal_get_proc_spawn_v1(ctx);
    CHECK(P != NULL);
    CHECK(g_self != NULL);
    if (P && g_self) {
        printf("proc_xernel_test: eigenes Image %s\n", g_self);
        rejected();
        exit_codes_and_args();
        supervise();
    }
    nhal_shutdown(ctx);
    return check_report("proc_xernel_test");
}
