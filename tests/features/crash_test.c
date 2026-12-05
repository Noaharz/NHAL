/*
 * sys.crash_report. Desktop: Ein Kindprozess stürzt mit SIGSEGV ab. NHAL
 * schreibt den Bericht und ruft dann den vorher installierten Handler – hier
 * einer, der mit Code 42 endet (so entsteht kein Absturzbericht des Systems).
 * Der Elternprozess findet den Bericht über previous().
 * Windows: Der Test startet sich selbst als Kindprozess (--kind), der mit
 * einer Zugriffsverletzung abstürzt; der frühere Filter endet mit Code 42.
 * Xernel: Das Programm läuft zweimal in derselben Sitzung (die Ramdisk bleibt).
 * Lauf 1 legt eine Marke an und stürzt ab; crashd schreibt den Bericht. Lauf 2
 * findet ihn über previous() und prüft ihn.
 * Web: Bericht von Hand und über ein simuliertes Fehlerereignis.
 */
#include "nhal/features/sys/crash_report.h"
#include "check.h"

#if defined(_WIN32)
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#define rmdir _rmdir
#else
#include <dirent.h>
#endif
#if !defined(NHAL_PLATFORM_XERNEL)
#include <signal.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#elif !defined(_WIN32) && !defined(NHAL_PLATFORM_XERNEL)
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

/* Ruft fn für jeden Eintrag im Testordner (ohne "." und ".."). */
static void each_entry(void (*fn)(const char* name, void* user), void* user) {
#if defined(_WIN32)
    WIN32_FIND_DATAA fd;
    const HANDLE h = FindFirstFileA(DIR_NAME "\\*", &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] != '.') fn(fd.cFileName, user);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(DIR_NAME);
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] != '.') fn(e->d_name, user);
    }
    closedir(d);
#endif
}

static void count_one(const char* name, void* user) {
    const size_t n = strlen(name);
    *(int*)user += strstr(name, "-crash-") != NULL && n > 4 && !strcmp(name + n - 4, ".txt"); /* nur Berichte, keine Dumps */
}

static int count_reports(void) {
    int n = 0;
    each_entry(count_one, &n);
    return n;
}

static void remove_one(const char* name, void* user) {
    (void)user;
    char p[512];
    snprintf(p, sizeof p, "%s/%s", DIR_NAME, name);
    remove(p);
}

static void cleanup(void) {
    each_entry(remove_one, NULL);
    rmdir(DIR_NAME);
}

#if defined(_WIN32)
static LONG WINAPI earlier_filter(EXCEPTION_POINTERS* ep) {
    (void)ep;
    ExitProcess(42);
}
#elif !defined(__EMSCRIPTEN__) && !defined(NHAL_PLATFORM_XERNEL)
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

/* set_core_dump / core_dump_info (hinten an der Tabelle). Nach install() aufrufen. */
static void core_dump_checks(void) {
    if (C->struct_size < sizeof(nhal_sys_crash_report_v1)) {
        printf("crash_test: Tabelle ohne Core-Dump-Steuerung\n");
        return;
    }
    bool on = true;
    char where[512];
    CHECK(C->set_core_dump((nhal_crash_core_dump)99).code == NHAL_ERR_INVALID_ARGUMENT);
#if defined(__EMSCRIPTEN__) || defined(NHAL_PLATFORM_XERNEL)
    CHECK(C->set_core_dump(NHAL_CRASH_CORE_DUMP_ON).code == NHAL_ERR_UNSUPPORTED);
    CHECK_OK(C->set_core_dump(NHAL_CRASH_CORE_DUMP_SYSTEM));
    CHECK_OK(C->core_dump_info(&on, where, sizeof where));
    CHECK(!on && where[0] == '\0');
    printf("crash_test: keine Speicherabzüge auf dieser Plattform\n");
#else
    CHECK_OK(C->set_core_dump(NHAL_CRASH_CORE_DUMP_OFF));
    CHECK_OK(C->core_dump_info(&on, where, sizeof where));
    CHECK(!on);
    const nhal_status s = C->set_core_dump(NHAL_CRASH_CORE_DUMP_ON);
    CHECK(s.code == NHAL_OK || s.code == NHAL_ERR_UNSUPPORTED);
    CHECK_OK(C->core_dump_info(&on, where, sizeof where));
#if defined(_WIN32)
    CHECK(on && where[0]); /* Minidump neben dem Bericht */
#endif
    char tiny[2];
    if (strlen(where) >= sizeof tiny) CHECK(C->core_dump_info(NULL, tiny, sizeof tiny).code == NHAL_ERR_INVALID_ARGUMENT);
    printf("crash_test: Speicherabzug AN: %s (%s), Ort „%s“\n", s.code == NHAL_OK ? "gesetzt" : s.reason,
           on ? "würde geschrieben" : "System schreibt keinen", where);
    CHECK_OK(C->set_core_dump(NHAL_CRASH_CORE_DUMP_SYSTEM));
#endif
}

#if defined(NHAL_PLATFORM_XERNEL)
#define MARK DIR_NAME "/lauf1"

static int xernel_main(void) {
    const nhal_crash_desc desc = { DIR_NAME, "crash-test", "1.2" };
    struct stat st;
    if (stat(MARK, &st) != 0) { /* Lauf 1: Marke setzen, anmelden, abstürzen */
        cleanup();
        mkdir(DIR_NAME, 0700);
        FILE* f = fopen(MARK, "w");
        if (f) fclose(f);
        start();
        if (!C || C->install(&desc).code != NHAL_OK) {
            printf("crash_test: Lauf 1 – install fehlgeschlagen\n");
            return 3;
        }
        printf("crash_test: Lauf 1 stürzt jetzt absichtlich ab\n");
        *(volatile int*)(uintptr_t)8 = 1;
        return 4; /* nie erreicht */
    }
    nhal_context* ctx = start(); /* Lauf 2 */
    if (!C) return check_report("crash_test");
    char path[512], own[512];
    CHECK(C->previous(path, sizeof path).code == NHAL_ERR_UNAVAILABLE); /* ohne install */
    CHECK_OK(C->install(&desc));
    nhal_status s = C->previous(path, sizeof path);
    for (int i = 0; i < 40 && s.code == NHAL_ERR_NOT_FOUND; ++i) { /* crashd schreibt asynchron */
        usleep(50000);
        s = C->previous(path, sizeof path);
    }
    CHECK_OK(s);
    if (!s.code) {
        CHECK(file_contains(path, "app: crash-test") && file_contains(path, "version: 1.2"));
        CHECK(file_contains(path, "kind: page_fault"));
        printf("crash_test: Bericht des abgestürzten Laufs gefunden (%s)\n", path);
        remove(path);
    }
    CHECK_OK(C->write_report("Testgrund", own, sizeof own));
    CHECK(file_contains(own, "grund: Testgrund"));
    CHECK(C->previous(path, sizeof path).code == NHAL_ERR_NOT_FOUND); /* eigener Bericht zählt nicht */
    core_dump_checks();
    C->uninstall();
    nhal_shutdown(ctx);
    cleanup();
    return check_report("crash_test");
}
#endif

int main(int argc, char** argv) {
#if defined(NHAL_PLATFORM_XERNEL)
    (void)argc;
    (void)argv;
    return xernel_main();
#else
#if defined(_WIN32)
    if (argc > 1 && !strcmp(argv[1], "--kind")) {
        const nhal_crash_desc kd = { DIR_NAME, "crash-test", "1.2" };
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        SetUnhandledExceptionFilter(earlier_filter); /* steht vor NHAL in der Kette */
        start();
        if (!C || C->install(&kd).code != NHAL_OK) return 3;
        *(volatile int*)(uintptr_t)8 = 1; /* Zugriffsverletzung */
        return 4;
    }
#else
    (void)argc;
    (void)argv;
#endif
    cleanup();
    mkdir(DIR_NAME, 0700);
    const nhal_crash_desc desc = { DIR_NAME, "crash-test", "1.2" };
    char path[512];

#if defined(_WIN32)
    fflush(stdout);
    {
        char cmd[1024];
        snprintf(cmd, sizeof cmd, "\"%s\" --kind", argv[0]);
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        DWORD code = 0;
        const BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        CHECK(ok);
        if (ok) {
            WaitForSingleObject(pi.hProcess, 30000);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        CHECK(code == 42); /* früherer Filter lief nach NHAL */
    }
#elif !defined(__EMSCRIPTEN__)
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {
        signal(SIGSEGV, earlier_handler); /* steht vor NHAL in der Kette */
        start();
        if (!C || C->install(&desc).code != NHAL_OK) _exit(3);
        if (C->struct_size >= sizeof *C) C->set_core_dump(NHAL_CRASH_CORE_DUMP_OFF); /* keine Core-Datei hinterlassen */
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
#if defined(_WIN32)
    { /* Minidump neben dem Bericht, beginnt mit "MDMP" */
        CHECK(file_contains(path, "minidump: "));
        char dmp[512];
        snprintf(dmp, sizeof dmp, "%s", path);
        const size_t n = strlen(dmp);
        if (n > 4) strcpy(dmp + n - 4, ".dmp");
        FILE* f = fopen(dmp, "rb");
        char sig[4] = { 0 };
        CHECK(f && fread(sig, 1, 4, f) == 4 && !memcmp(sig, "MDMP", 4));
        if (f) fclose(f);
        printf("crash_test: Minidump %s geprüft\n", dmp);
    }
#endif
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
    core_dump_checks();
    C->uninstall();
    nhal_shutdown(ctx);
    cleanup();
    return check_report("crash_test");
#endif
}
