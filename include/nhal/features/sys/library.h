/*
 * sys.library, Version 1: Bibliotheken zur Laufzeit laden (Plugins,
 * optionale Systembibliotheken).
 *
 * Semantik (gleich auf allen Plattformen):
 *   - open() lädt eine Bibliothek über ihren Pfad. Ein bloßer Dateiname
 *     (ohne Ordner) wird so gesucht, wie das System es tut (Systemordner,
 *     LD_LIBRARY_PATH bzw. PATH). Gibt es die Datei nicht: NHAL_ERR_NOT_FOUND;
 *     lässt sie sich nicht laden (falsche Architektur, fehlende
 *     Abhängigkeit): NHAL_ERR_UNAVAILABLE.
 *   - symbol() liefert die Adresse einer exportierten Funktion oder
 *     Variablen; fehlt sie: NHAL_ERR_NOT_FOUND. Den Zeiger in den passenden
 *     Funktionstyp umwandeln ist Sache der App.
 *   - close() gibt die Bibliothek frei; Zeiger daraus gelten danach nicht
 *     mehr. Mehrfaches open() derselben Datei zählt mit.
 *   - file_name() setzt den üblichen Dateinamen zusammen: "foo" wird zu
 *     "libfoo.dylib" (macOS), "libfoo.so" (Linux) bzw. "foo.dll" (Windows).
 *   - Symbole werden lokal geladen (RTLD_LOCAL) und sofort aufgelöst
 *     (RTLD_NOW): Fehlt etwas, scheitert schon open().
 *
 * Plattformabhängig:
 *   - macOS/Linux: dlopen/dlsym/dlclose.
 *   - Windows: LoadLibraryExW (Pfade UTF-8, mit Ordner: Abhängigkeiten auch
 *     aus dem Ordner der DLL), GetProcAddress, FreeLibrary.
 *   - Web und Xernel: abgelehnt. Programme sind dort statisch gelinkt;
 *     Emscripten könnte nur mit einem eigenen Build-Modus (MAIN_MODULE)
 *     nachladen, Xernel hat keinen Lader für Bibliotheken.
 */
#ifndef NHAL_FEATURES_SYS_LIBRARY_H
#define NHAL_FEATURES_SYS_LIBRARY_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_library nhal_library;

typedef struct nhal_sys_library_v1 {
    uint32_t struct_size;
    nhal_status (*open)(const char* path, nhal_library** out);
    nhal_status (*symbol)(nhal_library* library, const char* name, void** out);
    void (*close)(nhal_library* library);
    /* *length = Länge ohne Nullbyte; zu klein: NHAL_ERR_INVALID_ARGUMENT. */
    nhal_status (*file_name)(const char* base, char* buf, size_t capacity, size_t* length);
} nhal_sys_library_v1;

static inline const nhal_sys_library_v1* nhal_get_sys_library_v1(const nhal_context* ctx) {
    return (const nhal_sys_library_v1*)nhal_get(ctx, NHAL_FEATURE_SYS_LIBRARY, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_SYS_LIBRARY_H */
