/*
 * sys.crash_report, Version 1: Absturzberichte schreiben und beim nächsten
 * Start finden.
 *
 *   install(desc)   Ab jetzt schreibt ein Absturz (SIGSEGV, SIGBUS, SIGILL,
 *                   SIGFPE, SIGABRT bzw. im Web ein nicht gefangener Fehler)
 *                   einen Textbericht nach desc.directory. Danach ruft NHAL
 *                   den vorher installierten Handler (andere Werkzeuge
 *                   laufen weiter); ohne einen endet das Programm wie ohne
 *                   NHAL (gleiches Signal).
 *   write_report    Schreibt sofort einen Bericht mit Grund und Stack, ohne
 *                   zu beenden (z. B. für "sollte nie passieren").
 *   previous        Pfad des neuesten Absturzberichts eines früheren Laufs
 *                   (nicht dieses Prozesses) – zum Anzeigen oder Hochladen.
 *                   NHAL lädt nichts selbst hoch.
 *
 * Bericht: Textdatei <app>-crash-<unixzeit>-<pid>-<nr>.txt mit App, Version, Zeit,
 * Prozess, Grund, Adresse (bei Speicherfehlern) und Stack (Symbole, soweit
 * vorhanden). Der Handler läuft auf einem eigenen Stack (auch bei
 * Stapelüberlauf) und nutzt nur async-signal-sichere Aufrufe – bis auf die
 * Stack-Auflösung, die bestmöglich ist.
 *
 * Plattformabhängig:
 *   - macOS/Linux: Signal-Handler; Stack über backtrace() (Linux: glibc).
 *   - Web: window "error" und "unhandledrejection" (auch Wasm-Traps). Der
 *     Bericht landet im virtuellen FS und zusätzlich im localStorage, damit
 *     previous() ihn nach dem Neuladen der Seite findet. Der Stack ist der
 *     JavaScript-Stack des Fehlers.
 */
#ifndef NHAL_FEATURES_SYS_CRASH_REPORT_H
#define NHAL_FEATURES_SYS_CRASH_REPORT_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_crash_desc {
    const char* directory;   /* muss existieren, z. B. sys.shell user_data_dir */
    const char* app_name;    /* 1–48 Zeichen aus A–Z, a–z, 0–9, . _ - */
    const char* app_version; /* NULL erlaubt */
} nhal_crash_desc;

typedef struct nhal_sys_crash_report_v1 {
    uint32_t struct_size;
    nhal_status (*install)(const nhal_crash_desc* desc);
    void (*uninstall)(void);
    /* path (darf NULL sein) bekommt den Pfad des Berichts. */
    nhal_status (*write_report)(const char* reason, char* path, size_t capacity);
    /* NHAL_ERR_NOT_FOUND = kein Bericht eines früheren Laufs. */
    nhal_status (*previous)(char* path, size_t capacity);
} nhal_sys_crash_report_v1;

static inline const nhal_sys_crash_report_v1* nhal_get_sys_crash_report_v1(const nhal_context* ctx) {
    return (const nhal_sys_crash_report_v1*)nhal_get(ctx, NHAL_FEATURE_SYS_CRASH_REPORT, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_SYS_CRASH_REPORT_H */
