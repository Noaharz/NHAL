/*
 * Hilfsprogramm für proc_test: tut, was das erste Argument sagt.
 *   args ...        jedes weitere Argument in eckigen Klammern, je Zeile
 *   env NAME        Wert der Umgebungsvariablen (oder "<fehlt>")
 *   cwd             Arbeitsordner
 *   echo            stdin bis zum Ende lesen, in Großbuchstaben zurück
 *   both            "aus" auf stdout, "fehler" auf stderr
 *   exit N          mit Code N enden
 *   sleep           ewig schlafen (bis jemand beendet)
 *   tree PROG       PROG sleep als Enkel starten, dessen PID ausgeben, schlafen
 *   tty             "tty ja|nein SPALTENxZEILEN" für stdin/stdout, dann eine Zeile
 *                   lesen und als "<ZEILE>" in Großbuchstaben zurückgeben
 * Ohne NHAL, nur mit der C-Bibliothek und dem Nötigsten des Systems.
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <process.h>
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#define getcwd _getcwd
static void sleep_forever(void) {
    for (;;) Sleep(1000);
}
#else
#include <spawn.h>
#include <sys/ioctl.h>
#include <unistd.h>
extern char** environ;
static void sleep_forever(void) {
    for (;;) sleep(1);
}
#endif

int main(int argc, char** argv) {
    if (argc < 2) return 99;
    const char* cmd = argv[1];
    if (strcmp(cmd, "args") == 0) {
#if defined(_WIN32)
        /* argv steht in der ANSI-Codepage; die echten Argumente als UTF-8 ausgeben. */
        int n = 0;
        wchar_t** w = CommandLineToArgvW(GetCommandLineW(), &n);
        for (int i = 2; w && i < n; ++i) {
            char buf[1024];
            const int len = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, buf, (int)sizeof buf, NULL, NULL);
            printf("[%s]\n", len > 0 ? buf : "?");
        }
        if (w) LocalFree(w);
#else
        for (int i = 2; i < argc; ++i) printf("[%s]\n", argv[i]);
#endif
        return 0;
    }
    if (strcmp(cmd, "env") == 0 && argc > 2) {
        const char* v = getenv(argv[2]);
        printf("%s\n", v ? v : "<fehlt>");
        return 0;
    }
    if (strcmp(cmd, "cwd") == 0) {
        char buf[4096];
        printf("%s\n", getcwd(buf, sizeof buf) ? buf : "?");
        return 0;
    }
    if (strcmp(cmd, "echo") == 0) {
        int c;
        while ((c = getchar()) != EOF) putchar(toupper(c));
        return 0;
    }
    if (strcmp(cmd, "both") == 0) {
        fputs("aus\n", stdout);
        fputs("fehler\n", stderr);
        return 0;
    }
    if (strcmp(cmd, "tty") == 0) {
        int cols = 0, rows = 0, is_tty = 0;
#if defined(_WIN32)
        DWORD mode = 0;
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        is_tty = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) && GetConsoleMode(out, &mode);
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (GetConsoleScreenBufferInfo(out, &info)) {
            cols = info.srWindow.Right - info.srWindow.Left + 1;
            rows = info.srWindow.Bottom - info.srWindow.Top + 1;
        }
#else
        is_tty = isatty(0) && isatty(1);
        struct winsize ws;
        if (ioctl(1, TIOCGWINSZ, &ws) == 0) {
            cols = ws.ws_col;
            rows = ws.ws_row;
        }
#endif
        printf("tty %s %dx%d\n", is_tty ? "ja" : "nein", cols, rows);
        fflush(stdout);
        char line[256];
        if (!fgets(line, sizeof line, stdin)) return 3;
        for (char* c = line; *c; ++c) {
            if (*c == '\r' || *c == '\n') *c = '\0';
            else *c = (char)toupper((unsigned char)*c);
        }
        printf("<%s>\n", line);
        fflush(stdout);
        return 0;
    }
    if (strcmp(cmd, "exit") == 0 && argc > 2) return atoi(argv[2]);
    if (strcmp(cmd, "sleep") == 0) sleep_forever();
    if (strcmp(cmd, "tree") == 0 && argc > 2) {
#if defined(_WIN32)
        const intptr_t h = _spawnl(_P_NOWAIT, argv[2], argv[2], "sleep", NULL);
        if (h == -1) return 98;
        printf("%lu\n", (unsigned long)GetProcessId((HANDLE)h));
#else
        pid_t pid;
        char* const a[] = { argv[2], (char*)"sleep", NULL };
        if (posix_spawn(&pid, argv[2], NULL, NULL, a, environ) != 0) return 98;
        printf("%ld\n", (long)pid);
#endif
        fflush(stdout);
        sleep_forever();
    }
    return 99;
}
