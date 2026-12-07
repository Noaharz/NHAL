/*
 * fs.nworld, Version 1: .nworld-Container – viele Teile (Chunks, z. B.
 * Kacheln einer Spielwelt, Meshes, Texturen) in einer Datei, mit Index und
 * Prüfsummen. Eine Schicht über fs.*: gelesen wird asynchron über
 * fs.async_read (damit im Web auch von URLs), geschrieben über fs.file. Die
 * App reicht die Tabellen dieser Features herein.
 *
 * Format (Little Endian, Version 1):
 *   Kopf, 40 Bytes:
 *     0  "NWLD"
 *     4  u16 Version (1)        6  u16 Kopfgröße (40)
 *     8  u32 Zahl der Teile    12  u32 CRC-32C des Index
 *    16  u64 Anfang des Index  24  u64 Größe des Index (Einträge + Namen)
 *    32  u32 CRC-32C der Bytes 0–31   36  u32 0
 *   Daten: die Teile hintereinander, jedes auf 16 Bytes ausgerichtet.
 *   Index (am Ende): je Teil 32 Bytes, aufsteigend nach Schlüssel –
 *     u64 Schlüssel, u64 Anfang, u64 Größe, u32 CRC-32C der Daten,
 *     u32 Name (Offset im Namensblock, 0xFFFFFFFF = ohne);
 *   danach der Namensblock: UTF-8-Namen, je mit 0 abgeschlossen.
 *   Schlüssel: key(name) = FNV-1a (64 Bit) über die Bytes des Namens, oder
 *   ein eigener Schlüssel der App. Doppelte Schlüssel sind ungültig.
 *
 * Lesen:
 *   open() kehrt sofort zurück und liest Kopf und Index im Hintergrund;
 *   status() treibt das voran: NHAL_ERR_BUSY, solange es lädt, NHAL_OK, wenn
 *   der Index geprüft ist, sonst der Fehler (kaputter Kopf oder Index:
 *   NHAL_ERR_IO bei falscher Prüfsumme, NHAL_ERR_INVALID_ARGUMENT bei
 *   unmöglichen Werten). count(), entry_at() und find() gehen ab NHAL_OK.
 *   read() stellt einen Teil in die Schlange von fs.async_read und liefert
 *   dessen Handle; warten geht mit wait() von fs.async_read, abholen mit
 *   result() hier: es prüft die Prüfsumme (NHAL_ERR_IO bei Abweichung –
 *   die Bytes stehen trotzdem in dst) und gibt den Handle frei.
 *
 * Schreiben: writer_create() legt die Datei an (vorhandene wird ersetzt),
 * writer_add() hängt Teile an, writer_finish() schreibt Index und Kopf.
 *
 * Threads: ein nhal_nworld bzw. Schreiber gehört einem Thread zur Zeit.
 * Daten gelten als nicht vertrauenswürdig: alle Werte werden geprüft.
 */
#ifndef NHAL_FEATURES_FS_NWORLD_H
#define NHAL_FEATURES_FS_NWORLD_H

#include "nhal/features/fs/async_read.h"
#include "nhal/features/fs/file.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_nworld nhal_nworld;
typedef struct nhal_nworld_writer nhal_nworld_writer;

typedef struct nhal_nworld_entry {
    uint64_t key;
    uint64_t offset; /* in der Datei */
    uint64_t size;
    uint32_t crc32c;
    const char* name; /* NULL = ohne Namen; gilt bis close() */
} nhal_nworld_entry;

typedef struct nhal_fs_nworld_v1 {
    uint32_t struct_size;
    /* FNV-1a, 64 Bit, über die Bytes des Namens. */
    uint64_t (*key)(const char* name);
    /* CRC-32C (Castagnoli); fortsetzbar: crc32c(crc32c(0, a), b) = crc32c(0, a + b). */
    uint32_t (*crc32c)(uint32_t crc, const void* data, size_t size);

    /* Lesen */
    nhal_status (*open)(const nhal_fs_async_read_v2* reader, const char* path, nhal_nworld** out);
    nhal_status (*status)(nhal_nworld* world);
    /* Wartet auf laufende Aufträge (auch nicht abgeholte) und gibt alles frei. */
    void (*close)(nhal_nworld* world);
    uint32_t (*count)(const nhal_nworld* world);
    nhal_status (*entry_at)(const nhal_nworld* world, uint32_t index, nhal_nworld_entry* out);
    /* NHAL_ERR_NOT_FOUND, wenn es den Schlüssel nicht gibt. */
    nhal_status (*find)(const nhal_nworld* world, uint64_t key, nhal_nworld_entry* out);
    /* dst braucht mindestens entry.size Bytes (capacity), sonst NHAL_ERR_INVALID_ARGUMENT. */
    nhal_status (*read)(nhal_nworld* world, uint64_t key, void* dst, size_t capacity, nhal_fs_request* out);
    /* NHAL_ERR_BUSY = läuft noch; sonst Ergebnis mit Prüfung, Handle frei. */
    nhal_status (*result)(nhal_nworld* world, nhal_fs_request request, size_t* bytes);

    /* Schreiben */
    nhal_status (*writer_create)(const nhal_fs_file_v1* files, const char* path, nhal_nworld_writer** out);
    /* key 0 und name gesetzt: key = key(name). name darf NULL sein (dann key ≠ 0). */
    nhal_status (*writer_add)(nhal_nworld_writer* writer, const char* name, uint64_t key, const void* data, size_t size);
    /* Index und Kopf schreiben, schließen, freigeben – auch bei einem Fehler
     * (z. B. doppelter Schlüssel: NHAL_ERR_INVALID_ARGUMENT, die Datei ist dann unbrauchbar). */
    nhal_status (*writer_finish)(nhal_nworld_writer* writer);
    void (*writer_abort)(nhal_nworld_writer* writer); /* schließen und freigeben, Datei bleibt halb */
} nhal_fs_nworld_v1;

static inline const nhal_fs_nworld_v1* nhal_get_fs_nworld_v1(const nhal_context* ctx) {
    return (const nhal_fs_nworld_v1*)nhal_get(ctx, NHAL_FEATURE_FS_NWORLD, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_FS_NWORLD_H */
