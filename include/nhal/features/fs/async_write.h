/*
 * fs.async_write, Version 1: Dateien asynchron schreiben.
 *
 * Gleiches Modell wie fs.async_read (Version 2): Rückruf über poll() oder
 * Handle mit wait()/result().
 *
 * Semantik (gleich auf allen Plattformen):
 *   - `src` muss gültig bleiben, bis done() gelaufen bzw. result() abgeholt
 *     ist; NHAL kopiert die Daten nicht.
 *   - Reihenfolge: Alle Schreibaufträge laufen nacheinander in der Reihenfolge
 *     von submit() auf genau einem I/O-Thread (io_threads() = 1). Ein späterer
 *     Auftrag sieht also, was frühere geschrieben haben – auch bei APPEND.
 *   - `bytes` in done()/result() ist die Zahl geschriebener Bytes; bei Erfolg
 *     immer size.
 *   - Flags: CREATE legt die Datei an (Ordner nicht), TRUNCATE kürzt sie vor
 *     dem Schreiben auf 0, APPEND hängt an (offset wird ignoriert), SYNC
 *     wartet, bis die Daten auf dem Datenträger sind (fsync).
 *   - Beim nhal_shutdown() werden eingereichte Aufträge noch geschrieben, aber
 *     nicht mehr gemeldet.
 *
 * Plattformabhängig:
 *   - Web (ohne pthreads), emuliert: geschrieben wird in poll()/wait()/drain(),
 *     ins virtuelle Dateisystem von Emscripten (also nicht dauerhaft, außer
 *     die App bindet ein dauerhaftes Dateisystem ein). URLs gehen nicht.
 */
#ifndef NHAL_FEATURES_FS_ASYNC_WRITE_H
#define NHAL_FEATURES_FS_ASYNC_WRITE_H

#include "nhal/features/fs/async_read.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NHAL_WRITE_CREATE = 1u << 0,
    NHAL_WRITE_TRUNCATE = 1u << 1,
    NHAL_WRITE_APPEND = 1u << 2,
    NHAL_WRITE_SYNC = 1u << 3
};

typedef void (*nhal_write_done_fn)(void* user, nhal_status status, size_t bytes);

typedef struct nhal_fs_async_write_v1 {
    uint32_t struct_size;
    nhal_status (*submit)(const char* path, uint64_t offset, const void* src, size_t size, uint32_t flags,
                          nhal_write_done_fn done, void* user, nhal_fs_request* out);
    size_t (*poll)(size_t max);
    void (*drain)(void);
    size_t (*pending)(void);
    nhal_status (*wait)(nhal_fs_request request, uint64_t timeout_ns);
    nhal_status (*result)(nhal_fs_request request, size_t* bytes);
    uint32_t (*io_threads)(void);
    /* Neu (hinten angehängt; vorhanden, wenn struct_size es abdeckt): Auftrag
     * abbrechen, solange er noch wartet. NHAL_OK = er schreibt nie, done()
     * läuft nie, der Handle ist frei, src gehört sofort wieder dem Aufrufer.
     * NHAL_ERR_BUSY = schreibt gerade oder ist schon fertig – das Ergebnis
     * kommt wie sonst über poll() bzw. result(). NOT_FOUND = unbekannt. */
    nhal_status (*cancel)(nhal_fs_request request);
} nhal_fs_async_write_v1;

static inline const nhal_fs_async_write_v1* nhal_get_fs_async_write_v1(const nhal_context* ctx) {
    return (const nhal_fs_async_write_v1*)nhal_get(ctx, NHAL_FEATURE_FS_ASYNC_WRITE, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_FS_ASYNC_WRITE_H */
