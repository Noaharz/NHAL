/*
 * fs.file, Version 1: Dateien und Ordner, synchron.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Pfade sind UTF-8. "/" ist überall als Trenner erlaubt.
 *   - read() liest, bis `size` Bytes da sind oder das Dateiende erreicht ist;
 *     *done < size heißt Dateiende, kein Fehler. write() schreibt alles oder
 *     meldet einen Fehler.
 *   - Positionen und Größen sind 64 Bit.
 *   - sync() wartet, bis die Daten auf dem Speichermedium sind (teuer).
 *   - Ein nhal_file darf nicht gleichzeitig aus mehreren Threads benutzt werden;
 *     verschiedene Dateien schon.
 *   - list_dir() liefert "." und ".." nicht; die Reihenfolge ist unbestimmt.
 *   - remove() löscht Dateien und leere Ordner.
 *   - rename() benennt um oder verschiebt auf demselben Datenträger. Eine
 *     vorhandene Zieldatei wird ersetzt, und zwar atomar: Wer gleichzeitig
 *     liest, sieht die alte oder die neue Datei, nie eine halbe. Sicher
 *     speichern heißt damit: in eine Zwischendatei schreiben, sync(), rename().
 *     Neu am Ende der Tabelle: nur vorhanden, wenn struct_size es abdeckt
 *     (nhal_fs_file_has_rename).
 *   - sync_dir() schreibt einen Ordner selbst fest (welche Namen er enthält).
 *     Nach rename() oder dem Anlegen einer Datei überlebt die Änderung einen
 *     Stromausfall erst damit: write, sync(), rename(), sync_dir(Ordner).
 *   - get_mode()/set_mode(): Zugriffsrechte als Unix-Bits (0777: Besitzer,
 *     Gruppe, andere je rwx), ohne Dateityp. Folgt symbolischen Links.
 *   - make_link() legt einen symbolischen Link an, der auf target zeigt;
 *     target wird gespeichert, wie es ist (relativ = vom Ordner des Links
 *     aus), und muss nicht existieren. read_link() liefert dieses Ziel,
 *     is_link() sagt, ob ein Pfad selbst ein Link ist. stat(), open() und
 *     list_dir() folgen Links; remove() und rename() betreffen den Link.
 *   - lock()/unlock() sperren eine geöffnete Datei als Ganzes zwischen
 *     Prozessen: exclusive = nur einer, sonst geteilt (viele Leser). wait =
 *     false liefert NHAL_ERR_BUSY, wenn ein anderer sperrt; wait = true wartet
 *     darauf. Die Sperre endet mit unlock() oder close() und hängt am
 *     nhal_file: Zwei Öffnungen derselben Datei sperren sich gegenseitig,
 *     auch im selben Prozess. Vor einem zweiten lock() auf demselben
 *     nhal_file erst unlock(); unlock() ohne Sperre ist kein Fehler.
 *     Diese Funktionen sind neu am Ende der Tabelle
 *     (nhal_fs_file_has_ext).
 *
 * Plattformabhängig (in der Plattform-Matrix beschrieben):
 *   - Xernel: rename(), get_mode()/set_mode(), Links und Sperren melden
 *     NHAL_ERR_UNSUPPORTED (xlibc kann es nicht). sync_dir() ist sofort
 *     fertig: Der Dateiserver schreibt jede Änderung unter /data auf die
 *     Platte, bevor er antwortet; alles andere liegt ohnehin im Speicher.
 *   - Web: Dateien liegen im virtuellen Dateisystem von Emscripten im
 *     Speicher, nicht auf der Platte des Rechners. sync_dir() ist darum
 *     sofort fertig; Sperren melden NHAL_ERR_UNSUPPORTED (ein einziger
 *     Prozess, Emscripten hat keine echten Sperren).
 *   - macOS/Linux: Sperren sind beratend (flock): Sie halten nur Programme
 *     auf, die selbst sperren.
 *   - Windows: Sperren sind verbindlich (LockFileEx): Solange jemand
 *     exklusiv sperrt, scheitert auch Lesen und Schreiben anderer Öffnungen.
 *     get_mode() kennt nur den Schreibschutz (0444 bzw. 0666, Ordner 0777
 *     bzw. 0555); set_mode() setzt oder löscht ihn nach dem Bit 0200, die
 *     übrigen Bits haben keine Wirkung. make_link() braucht den
 *     Entwicklermodus oder Administratorrechte, sonst NHAL_ERR_UNAVAILABLE.
 */
#ifndef NHAL_FEATURES_FS_FILE_H
#define NHAL_FEATURES_FS_FILE_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_file nhal_file;

enum {
    NHAL_FILE_READ = 1u << 0,
    NHAL_FILE_WRITE = 1u << 1,
    NHAL_FILE_CREATE = 1u << 2,   /* anlegen, falls nicht vorhanden */
    NHAL_FILE_TRUNCATE = 1u << 3, /* auf 0 Bytes kürzen */
    NHAL_FILE_APPEND = 1u << 4,   /* jedes write() ans Ende */
    NHAL_FILE_EXCLUSIVE = 1u << 5 /* mit CREATE: Fehler, wenn es die Datei schon gibt */
};

typedef enum nhal_seek_origin {
    NHAL_SEEK_SET = 0,
    NHAL_SEEK_CUR = 1,
    NHAL_SEEK_END = 2
} nhal_seek_origin;

typedef struct nhal_file_stat {
    bool exists;
    bool is_dir;
    uint64_t size; /* Bytes, 0 bei Ordnern */
} nhal_file_stat;

typedef struct nhal_dir_entry {
    const char* name; /* nur der Name, gilt nur während des Rückrufs */
    bool is_dir;
    uint64_t size;
} nhal_dir_entry;

/* Rückgabe false bricht list_dir ab (Ergebnis trotzdem NHAL_OK). */
typedef bool (*nhal_dir_fn)(void* user, const nhal_dir_entry* entry);

typedef struct nhal_fs_file_v1 {
    uint32_t struct_size;
    nhal_status (*open)(const char* path, uint32_t flags, nhal_file** out);
    void (*close)(nhal_file* file);
    nhal_status (*read)(nhal_file* file, void* dst, size_t size, size_t* done);
    nhal_status (*write)(nhal_file* file, const void* src, size_t size);
    nhal_status (*seek)(nhal_file* file, int64_t offset, nhal_seek_origin origin, uint64_t* position);
    nhal_status (*size)(nhal_file* file, uint64_t* size);
    nhal_status (*sync)(nhal_file* file);
    /* Gibt es den Pfad nicht, ist das kein Fehler: exists = false. */
    nhal_status (*stat)(const char* path, nhal_file_stat* out);
    nhal_status (*list_dir)(const char* path, nhal_dir_fn fn, void* user);
    nhal_status (*make_dir)(const char* path);
    nhal_status (*remove)(const char* path);
    nhal_status (*rename)(const char* from, const char* to);
    /* ── ab hier: nhal_fs_file_has_ext ── */
    nhal_status (*sync_dir)(const char* path);
    nhal_status (*get_mode)(const char* path, uint32_t* mode);
    nhal_status (*set_mode)(const char* path, uint32_t mode);
    nhal_status (*make_link)(const char* target, const char* link_path);
    /* *length = Länge des Ziels ohne Nullbyte; passt es nicht (mit Nullbyte)
     * in capacity: NHAL_ERR_INVALID_ARGUMENT, *length nennt die nötige Länge.
     * Kein Link: NHAL_ERR_INVALID_ARGUMENT. */
    nhal_status (*read_link)(const char* link_path, char* buf, size_t capacity, size_t* length);
    /* Gibt es den Pfad nicht: NHAL_ERR_NOT_FOUND. */
    nhal_status (*is_link)(const char* path, bool* out);
    nhal_status (*lock)(nhal_file* file, bool exclusive, bool wait);
    nhal_status (*unlock)(nhal_file* file);
} nhal_fs_file_v1;

static inline bool nhal_fs_file_has_rename(const nhal_fs_file_v1* fs) {
    return fs && fs->struct_size >= offsetof(nhal_fs_file_v1, rename) + sizeof fs->rename && fs->rename;
}

/* sync_dir, get_mode/set_mode, make_link/read_link/is_link, lock/unlock. */
static inline bool nhal_fs_file_has_ext(const nhal_fs_file_v1* fs) {
    return fs && fs->struct_size >= offsetof(nhal_fs_file_v1, unlock) + sizeof fs->unlock && fs->unlock;
}

static inline const nhal_fs_file_v1* nhal_get_fs_file_v1(const nhal_context* ctx) {
    return (const nhal_fs_file_v1*)nhal_get(ctx, NHAL_FEATURE_FS_FILE, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_FS_FILE_H */
