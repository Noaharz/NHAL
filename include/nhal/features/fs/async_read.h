/*
 * fs.async_read, Version 2: Dateibereiche asynchron lesen.
 *
 * Ablauf mit Rückruf:
 *   submit(path, offset, size, dst, done, user, NULL)  // kehrt sofort zurück
 *   poll(max)                                          // ruft done() für fertige Aufträge
 * Ablauf mit Handle (Neu in Version 2):
 *   submit(path, offset, size, dst, NULL, NULL, &req)
 *   wait(req, timeout_ns)                              // optional blockierend warten
 *   result(req, &bytes)                                // Ergebnis abholen, gibt req frei
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Der Aufrufer stellt den Zielpuffer `dst` (mindestens `size` Bytes). Er
 *     muss gültig bleiben, bis done() gelaufen bzw. result() abgeholt ist.
 *     NHAL allokiert pro Auftrag nur seine Verwaltung.
 *   - done() läuft NIE innerhalb von submit() und NIE auf einem fremden
 *     Thread, sondern immer in poll() bzw. drain() des Aufrufers. Damit braucht
 *     die App für ihre Daten keine eigenen Sperren.
 *   - Ohne done() ist der Handle Pflicht; poll() liefert solche Aufträge nicht
 *     aus, sie warten auf result().
 *   - `bytes` ist < size, wenn die Datei vorher endet; das ist kein Fehler.
 *     Ein Offset hinter dem Ende liefert bytes = 0.
 *   - submit(), poll(), wait() und result() dürfen aus beliebigen Threads kommen.
 *   - Beim nhal_shutdown() werden eingereichte Aufträge noch ausgeführt, aber
 *     nicht mehr gemeldet. Wer alle Ergebnisse braucht, ruft vorher drain().
 *
 * I/O-Threads (festgelegt): io_threads() sagt, wie viele Threads lesen.
 * Desktop: genau zwei, nur für dieses Feature; Lesen läuft nie im Thread
 * des Aufrufers. Web (ohne pthreads): 0 – gelesen wird in poll(), wait(),
 * result() und drain() (lokale Dateien synchron, URLs per fetch).
 *
 * URLs (nur Web): Pfade mit http://, https:// oder url: (relativ zur Seite,
 * z. B. "url:assets/level.bin") liest NHAL mit fetch und einer HTTP-Range-
 * Anfrage – nur die gewünschten Bytes. Antwortet der Server ohne Range (200),
 * schneidet NHAL den Bereich aus; 404 liefert NHAL_ERR_NOT_FOUND. Solche
 * Aufträge werden erst in der Ereignisschleife fertig: wait() liefert bis
 * dahin NHAL_ERR_BUSY, drain() wartet nicht auf sie. Auf dem Desktop lehnt
 * submit() URLs mit NHAL_ERR_UNSUPPORTED ab.
 */
#ifndef NHAL_FEATURES_FS_ASYNC_READ_H
#define NHAL_FEATURES_FS_ASYNC_READ_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t nhal_fs_request; /* 0 = keiner */
#define NHAL_FS_WAIT_FOREVER UINT64_MAX

typedef void (*nhal_read_done_fn)(void* user, nhal_status status, size_t bytes);

typedef struct nhal_fs_async_read_v2 {
    uint32_t struct_size;
    /* done oder out (oder beide); out bekommt den Handle. */
    nhal_status (*submit)(const char* path, uint64_t offset, size_t size, void* dst, nhal_read_done_fn done,
                          void* user, nhal_fs_request* out);
    /* Liefert bis zu `max` fertige Aufträge mit done() aus; gibt die Anzahl zurück. */
    size_t (*poll)(size_t max);
    /* Wartet, bis alle Aufträge mit done() ausgeliefert und alle anderen fertig sind. */
    void (*drain)(void);
    /* Eingereicht, aber noch nicht ausgeliefert bzw. abgeholt. */
    size_t (*pending)(void);
    /* NHAL_OK = fertig; NHAL_ERR_BUSY = nach timeout_ns noch nicht; NOT_FOUND = unbekannt. */
    nhal_status (*wait)(nhal_fs_request request, uint64_t timeout_ns);
    /* Ergebnis eines Auftrags ohne done(); NHAL_ERR_BUSY = läuft noch. Gibt den Handle frei. */
    nhal_status (*result)(nhal_fs_request request, size_t* bytes);
    uint32_t (*io_threads)(void);
    /* Neu (hinten angehängt; vorhanden, wenn struct_size es abdeckt): Auftrag
     * abbrechen, der noch nicht gelesen wurde. NHAL_OK = entfernt: done()
     * läuft nie, der Handle ist frei, dst blieb unberührt und gehört sofort
     * wieder dem Aufrufer. Im Web gilt das auch für ein laufendes fetch (es
     * wird abgebrochen und schreibt nicht mehr). NHAL_ERR_BUSY = liest gerade
     * oder ist schon fertig – das Ergebnis kommt wie sonst über poll() bzw.
     * result(). NOT_FOUND = unbekannt oder schon ausgeliefert. */
    nhal_status (*cancel)(nhal_fs_request request);
} nhal_fs_async_read_v2;

static inline const nhal_fs_async_read_v2* nhal_get_fs_async_read_v2(const nhal_context* ctx) {
    return (const nhal_fs_async_read_v2*)nhal_get(ctx, NHAL_FEATURE_FS_ASYNC_READ, 2u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_FS_ASYNC_READ_H */
