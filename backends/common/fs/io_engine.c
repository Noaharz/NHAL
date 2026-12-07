/*
 * Gemeinsame I/O-Maschine für fs.async_read und fs.async_write.
 * Beschreibung in io_engine.h.
 */
#if (defined(__linux__) || defined(__EMSCRIPTEN__)) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "common/fs/io_engine.h"

#include <string.h>

#if !defined(NHAL_THREADS_INLINE) && !defined(_WIN32)
#include <time.h>
#endif

#if !defined(NHAL_THREADS_INLINE)
static uint64_t now_ns(void) {
#if defined(_WIN32)
    return (uint64_t)GetTickCount64() * 1000000ull;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}
#endif

static void release(nhal_io_engine* e, nhal_io_job* j) {
    e->alloc->free(e->alloc->user, j->path, j->path_bytes);
    e->alloc->free(e->alloc->user, j, sizeof *j);
}

static void unlink_job(nhal_io_engine* e, nhal_io_job* j) {
    nhal_io_job** link = &e->head;
    nhal_io_job* prev = NULL;
    while (*link && *link != j) {
        prev = *link;
        link = &(*link)->next;
    }
    if (!*link) return;
    *link = j->next;
    if (e->tail == j) e->tail = prev;
    --e->count;
}

static nhal_io_job* find(nhal_io_engine* e, uint64_t id) {
    for (nhal_io_job* j = e->head; j; j = j->next) {
        if (j->id == id) return j;
    }
    return NULL;
}

/* Unter der Sperre aufgerufen; gibt sie für die Arbeit selbst frei. */
static void run(nhal_io_engine* e, nhal_io_job* j) {
    if (e->remote_start && e->remote_start(e, j)) return; /* state = REMOTE */
    j->state = NHAL_IO_RUNNING;
    nhal_mutex_unlock(&e->lock);
    const nhal_status s = e->perform(e->alloc, j);
    nhal_mutex_lock(&e->lock);
    j->status = s;
    j->state = NHAL_IO_FINISHED;
#if !defined(NHAL_THREADS_INLINE)
    nhal_cond_broadcast(&e->ready);
#endif
}

#if defined(NHAL_THREADS_INLINE)
/* Ohne Threads: wartende Aufträge der Reihe nach bis einschließlich `until` ausführen (NULL = alle). */
static void run_queued(nhal_io_engine* e, const nhal_io_job* until) {
    for (nhal_io_job* j = e->head; j; j = j->next) {
        if (j->state == NHAL_IO_QUEUED) run(e, j);
        if (j == until) break;
    }
}
#else
NHAL_THREAD_FN(io_main, arg) {
    nhal_io_engine* e = (nhal_io_engine*)arg;
    nhal_mutex_lock(&e->lock);
    for (;;) {
        nhal_io_job* j = e->head;
        while (j && j->state != NHAL_IO_QUEUED) j = j->next;
        if (j) {
            run(e, j);
            continue;
        }
        if (e->stop) break;
        nhal_cond_wait(&e->work, &e->lock);
    }
    nhal_mutex_unlock(&e->lock);
    NHAL_THREAD_RETURN;
}
#endif

static void collect(nhal_io_engine* e) {
    if (e->remote_collect) e->remote_collect(e);
}

void nhal_io_remote_finish(nhal_io_engine* e, uint64_t id, nhal_status status, size_t bytes) {
    nhal_io_job* j = find(e, id);
    if (!j || j->state != NHAL_IO_REMOTE) return;
    j->status = status;
    j->bytes = bytes;
    j->state = NHAL_IO_FINISHED;
}

nhal_status nhal_io_init(nhal_io_engine* e, const nhal_allocator* alloc, nhal_io_perform_fn perform, unsigned threads) {
    nhal_io_remote_start_fn rs = e->remote_start;
    nhal_io_remote_collect_fn rc = e->remote_collect;
    nhal_io_remote_cancel_fn rx = e->remote_cancel;
    memset(e, 0, sizeof *e);
    e->remote_start = rs;
    e->remote_collect = rc;
    e->remote_cancel = rx;
    e->alloc = alloc;
    e->perform = perform;
    e->next_id = 1;
    nhal_mutex_init(&e->lock);
#if defined(NHAL_THREADS_INLINE)
    (void)threads;
#else
    nhal_cond_init(&e->work);
    nhal_cond_init(&e->ready);
    if (threads > NHAL_IO_MAX_THREADS) threads = NHAL_IO_MAX_THREADS;
    for (unsigned i = 0; i < threads; ++i) {
        if (nhal_thread_start(&e->threads[i], io_main, e) != 0) {
            nhal_io_shutdown(e);
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "I/O-Thread konnte nicht starten");
        }
        e->thread_count = i + 1;
    }
#endif
    return nhal_status_ok();
}

void nhal_io_shutdown(nhal_io_engine* e) {
#if !defined(NHAL_THREADS_INLINE)
    nhal_mutex_lock(&e->lock);
    e->stop = true;
    nhal_cond_broadcast(&e->work);
    nhal_mutex_unlock(&e->lock);
    for (unsigned i = 0; i < e->thread_count; ++i) nhal_thread_join(e->threads[i]);
    e->thread_count = 0;
#else
    nhal_mutex_lock(&e->lock);
    run_queued(e, NULL); /* wie die Threads: Wartendes noch ausführen */
    nhal_mutex_unlock(&e->lock);
#endif
    while (e->head) {
        nhal_io_job* j = e->head;
        e->head = j->next;
        release(e, j);
    }
    e->tail = NULL;
    e->count = 0;
#if !defined(NHAL_THREADS_INLINE)
    nhal_cond_destroy(&e->ready);
    nhal_cond_destroy(&e->work);
#endif
    nhal_mutex_destroy(&e->lock);
}

nhal_status nhal_io_submit(nhal_io_engine* e, const char* path, uint64_t offset, size_t size, void* buf,
                           uint32_t flags, nhal_io_done_fn done, void* user, uint64_t* id) {
    if (id) *id = 0;
    if (!path || !*path) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist leer");
    if (!done && !id) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Weder done noch Handle – Ergebnis ginge verloren");
    if (size > 0 && !buf) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer ist NULL");
#if !defined(__EMSCRIPTEN__)
    if (nhal_io_is_url(path)) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "URLs (http://, https://, url:) nur im Web");
#endif
    size_t len = 0;
    while (path[len]) ++len;
    nhal_io_job* j = (nhal_io_job*)e->alloc->alloc(e->alloc->user, sizeof *j, _Alignof(nhal_io_job));
    char* copy = (char*)e->alloc->alloc(e->alloc->user, len + 1, 1);
    if (!j || !copy) {
        if (j) e->alloc->free(e->alloc->user, j, sizeof *j);
        if (copy) e->alloc->free(e->alloc->user, copy, len + 1);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den I/O-Auftrag");
    }
    memcpy(copy, path, len + 1);
    memset(j, 0, sizeof *j);
    j->path = copy;
    j->path_bytes = len + 1;
    j->offset = offset;
    j->size = size;
    j->buf = buf;
    j->flags = flags;
    j->done = done;
    j->user = user;
    j->status = nhal_status_ok();
    j->state = NHAL_IO_QUEUED;
    nhal_mutex_lock(&e->lock);
    j->id = e->next_id++;
    if (e->tail) {
        e->tail->next = j;
    } else {
        e->head = j;
    }
    e->tail = j;
    ++e->count;
    if (id) *id = j->id;
#if !defined(NHAL_THREADS_INLINE)
    nhal_cond_signal(&e->work);
#endif
    nhal_mutex_unlock(&e->lock);
    return nhal_status_ok();
}

size_t nhal_io_poll(nhal_io_engine* e, size_t max) {
    size_t delivered = 0;
    nhal_mutex_lock(&e->lock);
#if defined(NHAL_THREADS_INLINE)
    run_queued(e, NULL);
#endif
    collect(e);
    while (delivered < max) {
        nhal_io_job* j = e->head;
        while (j && !(j->state == NHAL_IO_FINISHED && j->done)) j = j->next;
        if (!j) break;
        unlink_job(e, j);
        nhal_mutex_unlock(&e->lock);
        j->done(j->user, j->status, j->bytes);
        release(e, j);
        ++delivered;
        nhal_mutex_lock(&e->lock);
    }
    nhal_mutex_unlock(&e->lock);
    return delivered;
}

/* Noch etwas offen, auf das drain() warten muss? `deliverable`: fertig, aber poll() hat es noch nicht
 * ausgeliefert – dann nicht warten, sonst ginge das Signal verloren, das vor dem Sperren kam. */
static bool busy(const nhal_io_engine* e, bool* remote_only, bool* deliverable) {
    bool any = false, local = false;
    *deliverable = false;
    for (const nhal_io_job* j = e->head; j; j = j->next) {
        if (j->state == NHAL_IO_FINISHED) {
            if (j->done) *deliverable = true;
            continue; /* ohne done(): wartet auf result() */
        }
        any = true;
        if (j->state != NHAL_IO_REMOTE) local = true;
    }
    *remote_only = any && !local;
    return any;
}

void nhal_io_drain(nhal_io_engine* e) {
    for (;;) {
        nhal_io_poll(e, (size_t)-1);
        nhal_mutex_lock(&e->lock);
        bool remote_only = false, deliverable = false;
        const bool open = busy(e, &remote_only, &deliverable);
        if (deliverable) { /* zwischen poll() und Sperre fertig geworden */
            nhal_mutex_unlock(&e->lock);
            continue;
        }
        if (!open || remote_only) { /* fetch im Browser lässt sich nicht abwarten */
            nhal_mutex_unlock(&e->lock);
            return;
        }
#if !defined(NHAL_THREADS_INLINE)
        nhal_cond_wait(&e->ready, &e->lock);
#endif
        nhal_mutex_unlock(&e->lock);
    }
}

size_t nhal_io_pending(nhal_io_engine* e) {
    nhal_mutex_lock(&e->lock);
    const size_t n = e->count;
    nhal_mutex_unlock(&e->lock);
    return n;
}

nhal_status nhal_io_wait(nhal_io_engine* e, uint64_t id, uint64_t timeout_ns) {
    nhal_mutex_lock(&e->lock);
    nhal_io_job* j = find(e, id);
    if (!j) {
        nhal_mutex_unlock(&e->lock);
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "Auftrag unbekannt oder schon abgeholt");
    }
#if defined(NHAL_THREADS_INLINE)
    (void)timeout_ns;
    run_queued(e, j); /* ohne Threads: jetzt ausführen, Reihenfolge bleibt */
    collect(e);
#else
    const uint64_t start = now_ns();
    while (j->state != NHAL_IO_FINISHED) {
        if (timeout_ns == 0) break;
        if (timeout_ns == UINT64_MAX) {
            nhal_cond_wait(&e->ready, &e->lock);
        } else {
            const uint64_t spent = now_ns() - start;
            if (spent >= timeout_ns) break;
            nhal_cond_wait_ns(&e->ready, &e->lock, timeout_ns - spent);
        }
    }
#endif
    const nhal_io_state st = j->state;
    nhal_mutex_unlock(&e->lock);
    if (st == NHAL_IO_FINISHED) return nhal_status_ok();
    if (st == NHAL_IO_REMOTE) return nhal_status_error(NHAL_ERR_BUSY, "fetch läuft noch – im Browser blockiert wait() nicht");
    return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen, Auftrag läuft noch");
}

nhal_status nhal_io_result(nhal_io_engine* e, uint64_t id, size_t* bytes) {
    if (bytes) *bytes = 0;
    nhal_mutex_lock(&e->lock);
    nhal_io_job* j = find(e, id);
#if defined(NHAL_THREADS_INLINE)
    if (j) run_queued(e, j); /* ohne Threads: wie wait(), aber ohne Warten auf fetch */
#endif
    collect(e);
    nhal_status s;
    if (!j) {
        s = nhal_status_error(NHAL_ERR_NOT_FOUND, "Auftrag unbekannt oder schon abgeholt");
    } else if (j->done) {
        s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Auftrag hat done() – das Ergebnis kommt über poll()");
    } else if (j->state != NHAL_IO_FINISHED) {
        s = nhal_status_error(NHAL_ERR_BUSY, "Auftrag läuft noch");
    } else {
        s = j->status;
        if (bytes) *bytes = j->bytes;
        unlink_job(e, j);
        release(e, j);
    }
    nhal_mutex_unlock(&e->lock);
    return s;
}

nhal_status nhal_io_cancel(nhal_io_engine* e, uint64_t id) {
    nhal_mutex_lock(&e->lock);
    collect(e);
    nhal_io_job* j = find(e, id);
    nhal_status s = nhal_status_ok();
    if (!j) {
        s = nhal_status_error(NHAL_ERR_NOT_FOUND, "Auftrag unbekannt oder schon abgeholt");
    } else if (j->state == NHAL_IO_RUNNING) {
        s = nhal_status_error(NHAL_ERR_BUSY, "Auftrag läuft gerade – Ergebnis wie sonst abholen");
    } else if (j->state == NHAL_IO_FINISHED) {
        s = nhal_status_error(NHAL_ERR_BUSY, "Auftrag ist schon fertig – Ergebnis wie sonst abholen");
    } else {
        if (j->state == NHAL_IO_REMOTE && e->remote_cancel) e->remote_cancel(e, j);
        unlink_job(e, j);
        release(e, j);
#if !defined(NHAL_THREADS_INLINE)
        nhal_cond_broadcast(&e->ready); /* drain() rechnet neu */
#endif
    }
    nhal_mutex_unlock(&e->lock);
    return s;
}

unsigned nhal_io_threads(const nhal_io_engine* e) {
#if defined(NHAL_THREADS_INLINE)
    (void)e;
    return 0;
#else
    return e->thread_count;
#endif
}
