/*
 * sys.crash_report. Desktop: Ein Kindprozess stürzt mit SIGSEGV ab. NHAL
 * schreibt den Bericht und ruft dann den vorher installierten Handler – hier
 * einer, der mit Code 42 endet (so entsteht kein Absturzbericht des Systems).
 * Der Elternprozess findet den Bericht über previous().
 * Web: Bericht von Hand und über ein simuliertes Fehlerereignis.
 */
#include "nhal/features/sys/crash_report.h"
#include "check.h"

#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#include <sys/wait.h>
#endif

#define DIR_NAME "nhal_crash_test_dir"

static const nhal_sys_crash_report_v1* C;

static bool file_contains(const char* path, const char* needle) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    static char buf[16384];
    const size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static int count_reports(void) {
    DIR* d = opendir(DIR_NAME);
    if (!d) return -1;
    int n = 0;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) n += strstr(e->d_name, "-crash-") != NULL;
    closedir(d);
    return n;
}

static void cleanup(void) {
    DIR* d = opendir(DIR_NAME);
    if (!d) return;
    struct dirent* e;
    char p[512];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", DIR_NAME, e->d_name);
        remove(p);
    }
    closedir(d);
    rmdir(DIR_NAME);
}

#ifndef __EMSCRIPTEN__
static void earlier_handler(int sig) {
    (void)sig;
    _exit(42);
}
#endif

static nhal_context* start(void) {
    const nhal_request req = { NHAL_FEATURE_SYS_CRASH_REPORT, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    C = nhal_get_sys_crash_report_v1(ctx);
    return ctx;
}

int main(void) {
    cleanup();
    mkdir(DIR_NAME, 0700);
    const nhal_crash_desc desc = { DIR_NAME, "crash-test", "1.2" };
    char path[512];

#ifndef __EMSCRIPTEN__
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {
        signal(SIGSEGV, earlier_handler); /* steht vor NHAL in der Kette */
        start();
        if (!C || C->install(&desc).code != NHAL_OK) _exit(3);
        raise(SIGSEGV);
        _exit(4); /* nie erreicht */
    }
    int status = 0;
    CHECK(child > 0 && waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42); /* früherer Handler lief nach NHAL */
#endif

    nhal_context* ctx = start();
    if (!C) return check_report("crash_test");
    CHECK(C->write_report("x", path, sizeof path).code == NHAL_ERR_UNAVAILABLE); /* ohne install */
    const nhal_crash_desc bad = { DIR_NAME, "../böse", NULL };
    CHECK(C->install(&bad).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_crash_desc missing = { DIR_NAME "/gibt_es_nicht", "crash-test", NULL };
    CHECK(C->install(&missing).code == NHAL_ERR_NOT_FOUND);
    CHECK_OK(C->install(&desc));

#ifndef __EMSCRIPTEN__
    CHECK_OK(C->previous(path, sizeof path));
    CHECK(file_contains(path, "SIGSEGV") && file_contains(path, "app: crash-test 1.2"));
    CHECK(file_contains(path, "stack:"));
    printf("crash_test: Bericht des abgestürzten Kindprozesses gefunden\n");
    char own[512];
    CHECK_OK(C->write_report("Testgrund", own, sizeof own));
    CHECK(file_contains(own, "grund: Testgrund"));
    char again[512];
    CHECK_OK(C->previous(again, sizeof again));
    CHECK(strcmp(again, path) == 0); /* eigener Bericht zählt nicht als früherer Lauf */
    CHECK(count_reports() == 2);
#else
    CHECK_OK(C->write_report("Testgrund", path, sizeof path));
    CHECK(file_contains(path, "grund: Testgrund"));
    const int in_page = EM_ASM_INT({
        if (typeof dispatchEvent === "undefined" || typeof ErrorEvent === "undefined") return 0;
        dispatchEvent(new ErrorEvent("error", { message: "Testfehler" }));
        return 1;
    });
    CHECK(count_reports() == (in_page ? 2 : 1));
    const nhal_status p = C->previous(path, sizeof path);
    CHECK(p.code == NHAL_OK || p.code == NHAL_ERR_NOT_FOUND); /* eigene Sitzung zählt nicht */
    printf("crash_test: Bericht von Hand%s geprüft\n", in_page ? " und über ein Fehlerereignis" : "");
#endif
    C->uninstall();
    nhal_shutdown(ctx);
    cleanup();
    return check_report("crash_test");
}
