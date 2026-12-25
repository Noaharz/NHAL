/*
 * proc.spawn, Version 1: andere Programme starten und beaufsichtigen.
 *
 * Ablauf: spawn() startet ein Programm mit Argumenten, Arbeitsordner und
 * Umgebung. Danach liest die App seine Ausgabe (read), schreibt in seine
 * Eingabe (write), wartet (wait), fragt das Ende ab (status) und beendet es
 * bei Bedarf (terminate). close() gibt den Griff frei.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Argumente gehen einzeln an das Programm, ohne Shell: Leerzeichen,
 *     Anführungszeichen, $ oder ; haben keine Sonderbedeutung. Alle Texte
 *     sind UTF-8.
 *   - program ist ein Pfad. Mit NHAL_PROC_SEARCH_PATH darf es auch ein
 *     bloßer Name sein, den NHAL im PATH sucht. Gibt es das Programm nicht:
 *     NHAL_ERR_NOT_FOUND aus spawn().
 *   - Ein- und Ausgabe: Ohne Flag erbt das Kind stdout und stderr der App,
 *     stdin ist leer (wie /dev/null). NHAL_PROC_PIPE_* legt eine Leitung an,
 *     die die App mit read()/write() bedient; stdout_file/stderr_file hängen
 *     die Ausgabe an eine Datei an (für Programme im Hintergrund).
 *     NHAL_PROC_MERGE_STDERR schickt stderr dorthin, wohin stdout geht.
 *   - Alles ist nicht blockierend: read()/write() liefern NHAL_ERR_BUSY,
 *     wenn gerade nichts geht. read() liefert NHAL_ERR_UNAVAILABLE, wenn die
 *     Leitung zu ist und nichts mehr darin steht. wait() wartet mit
 *     Zeitlimit auf Ausgabe und/oder das Ende.
 *   - Aufsicht: Das Kind läuft mit allen seinen eigenen Kindern in einer
 *     Gruppe. terminate() trifft die ganze Gruppe: erst höflich (force =
 *     false), dann hart (force = true).
 *     close() eines noch laufenden Programms beendet die Gruppe hart, ebenso
 *     nhal_shutdown() alle noch offenen – außer mit NHAL_PROC_KEEP_RUNNING:
 *     Dann läuft das Programm nach close() bzw. dem Ende der App weiter.
 *   - Ende: status() liefert NHAL_ERR_BUSY, solange es läuft; danach
 *     exit_code bzw. das Signal, an dem es starb.
 *   - Umgebung: env NULL = die der App. Sonst eine mit NULL beendete Liste:
 *     "NAME=WERT" setzt oder ersetzt, "NAME" (ohne '=') entfernt; alles
 *     Übrige erbt das Kind.
 *   - Pseudo-Terminal (NHAL_PROC_PTY, neu am Ende): Das Programm läuft in
 *     einem Terminal, das die App bedient – für Shells, Editoren und alles,
 *     was nur mit einem Terminal richtig arbeitet (Farben, Zeileneditor,
 *     Passwortabfragen). write() tippt, read(NHAL_PROC_STDOUT) liest, was
 *     das Terminal anzeigt (stdout und stderr gemischt, mit
 *     Steuersequenzen). Größe in Zeichen über pty_cols/pty_rows im desc
 *     (0 = 80 × 24) und resize(). Nicht zusammen mit PIPE_*, MERGE_STDERR
 *     oder Dateien; read(NHAL_PROC_STDERR) und close_stdin() sind dann
 *     NHAL_ERR_INVALID_ARGUMENT (Dateiende tippt man: Strg+D bzw. unter
 *     Windows Strg+Z und Enter). Die Zeilenenden der Ausgabe sind "\r\n".
 *     Neu sind dabei pty_cols/pty_rows am Ende von nhal_proc_desc (ältere
 *     Aufrufer mit kleinerem struct_size bleiben gültig) und resize() am
 *     Ende der Tabelle (nhal_proc_has_pty).
 *
 * Plattformabhängig:
 *   - macOS/Linux: posix_spawn, eigene Prozessgruppe; terminate() schickt
 *     SIGTERM bzw. SIGKILL an die Gruppe. Stürzt die App ab, laufen die
 *     Kinder weiter (nur ein geordnetes Ende räumt sie ab).
 *   - Windows: CreateProcessW in einem Job-Objekt; ohne KEEP_RUNNING beendet
 *     Windows die Gruppe auch, wenn die App abstürzt. Höflich heißt hier:
 *     WM_CLOSE an die Fenster des Programms; ein Programm ohne Fenster
 *     liefert dafür NHAL_ERR_UNSUPPORTED und lässt sich nur hart beenden.
 *     Konsolenprogramme öffnen kein eigenes Konsolenfenster. program braucht
 *     die Endung (.exe); mit SEARCH_PATH darf sie fehlen.
 *   - Web: abgelehnt, ein Browser startet keine Programme.
 *   - PTY: macOS/Linux mit posix_openpt (eigene Sitzung, das Terminal ist
 *     das steuernde); Windows mit ConPTY (ab Windows 10 1809, sonst
 *     NHAL_ERR_UNSUPPORTED), dort entfernt ConPTY Leerzeilen und schickt
 *     eigene Steuersequenzen. Xernel: NHAL_ERR_UNSUPPORTED.
 */
#ifndef NHAL_FEATURES_PROC_SPAWN_H
#define NHAL_FEATURES_PROC_SPAWN_H

#include "nhal/nhal_core.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_proc nhal_proc;

enum {
    NHAL_PROC_PIPE_STDIN = 1u << 0,   /* write(), close_stdin() */
    NHAL_PROC_PIPE_STDOUT = 1u << 1,  /* read(NHAL_PROC_STDOUT) */
    NHAL_PROC_PIPE_STDERR = 1u << 2,  /* read(NHAL_PROC_STDERR) */
    NHAL_PROC_MERGE_STDERR = 1u << 3, /* stderr wohin stdout geht */
    NHAL_PROC_SEARCH_PATH = 1u << 4,  /* program im PATH suchen */
    NHAL_PROC_KEEP_RUNNING = 1u << 5, /* überlebt close() und das Ende der App */
    NHAL_PROC_PTY = 1u << 6           /* in einem Pseudo-Terminal (nhal_proc_has_pty) */
};

/* Welche Leitung read() und wait() meinen. */
typedef enum nhal_proc_stream {
    NHAL_PROC_STDOUT = 0,
    NHAL_PROC_STDERR = 1
} nhal_proc_stream;

/* wait(): worauf gewartet wird bzw. was bereit ist. */
enum {
    NHAL_PROC_READABLE_STDOUT = 1u << 0,
    NHAL_PROC_READABLE_STDERR = 1u << 1,
    NHAL_PROC_EXITED = 1u << 2
};

typedef struct nhal_proc_desc {
    uint32_t struct_size;        /* sizeof(nhal_proc_desc) */
    const char* program;         /* Pfad, mit SEARCH_PATH auch Name */
    const char* const* args;     /* Argumente ohne den Programmnamen, mit NULL beendet; NULL = keine */
    const char* cwd;             /* Arbeitsordner; NULL = der der App */
    const char* const* env;      /* Änderungen der Umgebung (siehe oben); NULL = erben */
    uint32_t flags;              /* NHAL_PROC_* */
    const char* stdout_file;     /* anhängen statt erben; nicht mit PIPE_STDOUT */
    const char* stderr_file;     /* anhängen statt erben; nicht mit PIPE_STDERR oder MERGE */
    /* ── neu, gilt nur, wenn struct_size sie abdeckt ── */
    uint16_t pty_cols;           /* mit NHAL_PROC_PTY: Breite in Zeichen, 0 = 80 */
    uint16_t pty_rows;           /* mit NHAL_PROC_PTY: Höhe in Zeilen, 0 = 24 */
} nhal_proc_desc;

/* Kleinstes gültiges struct_size (desc ohne die PTY-Felder). */
#define NHAL_PROC_DESC_MIN_SIZE (offsetof(nhal_proc_desc, stderr_file) + sizeof(const char*))

typedef struct nhal_proc_exit {
    int32_t exit_code; /* Rückgabewert von main/exit; gilt, wenn signal 0 ist */
    int32_t signal;    /* macOS/Linux: Signal, an dem es starb; sonst 0 */
} nhal_proc_exit;

typedef struct nhal_proc_spawn_v1 {
    uint32_t struct_size;
    nhal_status (*spawn)(const nhal_proc_desc* desc, nhal_proc** out);
    /* Prozess-ID des Systems (für Logs und Werkzeuge). */
    uint64_t (*pid)(const nhal_proc* p);
    /* Nicht blockierend; NHAL_ERR_BUSY = Leitung gerade voll. Ist das Programm
     * zu Ende oder die Leitung zu: NHAL_ERR_UNAVAILABLE (nie SIGPIPE). */
    nhal_status (*write)(nhal_proc* p, const void* data, size_t size, size_t* written);
    /* Eingabe schließen: Das Programm liest danach Dateiende. */
    nhal_status (*close_stdin)(nhal_proc* p);
    /* Nicht blockierend; NHAL_ERR_BUSY = gerade nichts da,
     * NHAL_ERR_UNAVAILABLE = Leitung zu und leer. */
    nhal_status (*read)(nhal_proc* p, nhal_proc_stream stream, void* buffer, size_t capacity, size_t* received);
    /* events: NHAL_PROC_READABLE_* und/oder NHAL_PROC_EXITED. NHAL_OK = etwas
     * ist bereit (*ready sagt was); NHAL_ERR_BUSY = Zeit um. */
    nhal_status (*wait)(nhal_proc* p, uint32_t events, uint64_t timeout_ns, uint32_t* ready);
    /* NHAL_OK = beendet (*out gefüllt); NHAL_ERR_BUSY = läuft noch. */
    nhal_status (*status)(nhal_proc* p, nhal_proc_exit* out);
    /* Ganze Gruppe beenden; force = hart. Schon beendet: NHAL_OK. */
    nhal_status (*terminate)(nhal_proc* p, bool force);
    /* Griff freigeben; ein laufendes Programm ohne KEEP_RUNNING endet hart. */
    void (*close)(nhal_proc* p);
    /* ── ab hier: nhal_proc_has_pty ── */
    /* Größe des Pseudo-Terminals ändern (das Programm bekommt SIGWINCH bzw.
     * ein Fenster-Ereignis). Ohne NHAL_PROC_PTY: NHAL_ERR_INVALID_ARGUMENT. */
    nhal_status (*resize)(nhal_proc* p, uint16_t cols, uint16_t rows);
} nhal_proc_spawn_v1;

static inline bool nhal_proc_has_pty(const nhal_proc_spawn_v1* sp) {
    return sp && sp->struct_size >= offsetof(nhal_proc_spawn_v1, resize) + sizeof sp->resize && sp->resize;
}

static inline const nhal_proc_spawn_v1* nhal_get_proc_spawn_v1(const nhal_context* ctx) {
    return (const nhal_proc_spawn_v1*)nhal_get(ctx, NHAL_FEATURE_PROC_SPAWN, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_PROC_SPAWN_H */
