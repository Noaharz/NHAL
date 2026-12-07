/*
 * Gemeinsame I/O-Maschine für fs.async_read und fs.async_write (intern).
 *
 * Jedes Feature besitzt eine eigene Instanz mit fester Zahl an I/O-Threads.
 * Alle Aufträge stehen in einer Liste in Einreichungsreihenfolge; Threads
 * nehmen jeweils den ältesten wartenden. Mit genau einem Thread laufen die
 * Aufträge also streng nacheinander (fs.async_write).
 *
 * Auslieferung: Aufträge mit done() liefert poll() im Thread des Aufrufers;
 * Aufträge ohne done() holt result() über ihren Handle ab.
 *
 * Ohne Threads (Web ohne pthreads) wird in poll()/wait()/drain() gearbeitet.
 * Ein optionaler "remote"-Weg erlaubt Aufträge, die asynchron außerhalb von C
 * fertig werden (Web: fetch mit HTTP-Range).
 */
#ifndef NHAL_COMMON_FS_IO_ENGINE_H
#define NHAL_COMMON_FS_IO_ENGINE_H

#include "common/threads.h"
#include "nhal/nhal_backend.h"

#define NHAL_IO_MAX_THREADS 4u

typedef void (*nhal_io_done_fn)(void* user, nhal_status status, size_t bytes);

typedef enum nhal_io_state { NHAL_IO_QUEUED = 0, NHAL_IO_RUNNING, NHAL_IO_REMOTE, NHAL_IO_FINISHED } nhal_io_state;

typedef struct nhal_io_job {
    struct nhal_io_job* next;
    uint64_t id;
    char* path;
    size_t path_bytes;
    uint64_t offset;
    size_t size;
    void* buf;
    uint32_t flags;
    nhal_io_done_fn done;
    void* user;
    nhal_status status;
    size_t bytes;
    nhal_io_state state;
} nhal_io_job;

typedef struct nhal_io_engine nhal_io_engine;

/* Führt einen Auftrag synchron aus (I/O-Thread bzw. im Aufrufer); setzt bytes. */
typedef nhal_status (*nhal_io_perform_fn)(const nhal_allocator* alloc, nhal_io_job* job);
/* Optional: true = Auftrag läuft jetzt asynchron außerhalb (state = REMOTE). */
typedef bool (*nhal_io_remote_start_fn)(nhal_io_engine* e, nhal_io_job* job);
/* Optional: fertige REMOTE-Aufträge über nhal_io_remote_finish melden. */
typedef void (*nhal_io_remote_collect_fn)(nhal_io_engine* e);
/* Optional: REMOTE-Auftrag abbrechen; danach darf außerhalb nichts mehr in job->buf schreiben. */
typedef void (*nhal_io_remote_cancel_fn)(nhal_io_engine* e, nhal_io_job* job);

struct nhal_io_engine {
    const nhal_allocator* alloc;
    nhal_io_perform_fn perform;
    nhal_io_remote_start_fn remote_start;
    nhal_io_remote_collect_fn remote_collect;
    nhal_io_remote_cancel_fn remote_cancel;
    nhal_mutex lock;
    nhal_io_job* head;
    nhal_io_job* tail;
    size_t count;
    uint64_t next_id;
#if !defined(NHAL_THREADS_INLINE)
    nhal_cond work, ready;
    bool stop;
    nhal_thread threads[NHAL_IO_MAX_THREADS];
    unsigned thread_count;
#endif
};

nhal_status nhal_io_init(nhal_io_engine* e, const nhal_allocator* alloc, nhal_io_perform_fn perform, unsigned threads);
/* Führt noch wartende Aufträge aus, meldet aber nichts mehr. */
void nhal_io_shutdown(nhal_io_engine* e);

nhal_status nhal_io_submit(nhal_io_engine* e, const char* path, uint64_t offset, size_t size, void* buf,
                           uint32_t flags, nhal_io_done_fn done, void* user, uint64_t* id);
size_t nhal_io_poll(nhal_io_engine* e, size_t max);
void nhal_io_drain(nhal_io_engine* e);
size_t nhal_io_pending(nhal_io_engine* e);
nhal_status nhal_io_wait(nhal_io_engine* e, uint64_t id, uint64_t timeout_ns);
/* Noch nicht ausgeführt (wartend, im Web auch fetch unterwegs): entfernen, ohne zu melden.
 * Läuft gerade oder schon fertig: NHAL_ERR_BUSY, das Ergebnis kommt wie sonst. */
nhal_status nhal_io_cancel(nhal_io_engine* e, uint64_t id);
nhal_status nhal_io_result(nhal_io_engine* e, uint64_t id, size_t* bytes);
unsigned nhal_io_threads(const nhal_io_engine* e);

/* Für remote_collect: Auftrag mit dieser Nummer ist fertig (unter der Sperre der Engine aufrufen). */
void nhal_io_remote_finish(nhal_io_engine* e, uint64_t id, nhal_status status, size_t bytes);

/* URL-Pfade: http://, https:// oder url: (relativ zur Seite). Nur im Web lesbar. */
static inline bool nhal_io_is_url(const char* p) {
    const char* prefixes[3] = { "http://", "https://", "url:" };
    for (int i = 0; i < 3; ++i) {
        const char* a = p;
        const char* b = prefixes[i];
        while (*b && *a == *b) ++a, ++b;
        if (!*b) return true;
    }
    return false;
}

#endif /* NHAL_COMMON_FS_IO_ENGINE_H */
