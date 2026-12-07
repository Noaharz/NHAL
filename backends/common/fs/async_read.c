/*
 * fs.async_read – gemeinsamer Teil auf der I/O-Maschine (io_engine.c).
 *
 * Das eigentliche Lesen eines Bereichs liefert die Plattform über
 * nhal_platform_read_range() (backends/<plattform>/fs/read_range.c).
 * Im Web gehen URLs (http://, https://, url:) über fetch mit HTTP-Range.
 */
#include "common/fs/io_engine.h"
#include "common/fs/read_range.h"
#include "nhal/features/fs/async_read.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#define READ_THREADS 2u

static nhal_io_engine E;

static nhal_status perform(const nhal_allocator* alloc, nhal_io_job* j) {
    return nhal_platform_read_range(alloc, j->path, j->offset, j->buf, j->size, &j->bytes);
}

#ifdef __EMSCRIPTEN__
/* clang-format off */
EM_JS(void, nhal_js_fetch_start, (double id, const char* path, double offset, double size, void* dst), {
    const t = (globalThis.nhalFetch = globalThis.nhalFetch || { done: [], live: new Map() });
    const live = () => globalThis.nhalFetch === t && t.live.has(id); /* nicht abgebrochen */
    const finish = (code, bytes) => { if (live()) { t.live.delete(id); t.done.push([id, code, bytes]); } };
    const ctl = typeof AbortController === "undefined" ? null : new AbortController();
    t.live.set(id, ctl);
    let url = UTF8ToString(path);
    try {
        if (url.startsWith("url:")) {
            if (typeof location === "undefined") { finish(3, 0); return; }
            url = new URL(url.slice(4), location.href).href;
        }
    } catch (e) { finish(2, 0); return; }
    if (typeof fetch === "undefined") { finish(3, 0); return; }
    const last = offset + size - 1;
    fetch(url, { headers: { Range: "bytes=" + offset + "-" + last }, signal: ctl ? ctl.signal : undefined }).then((r) => {
        if (r.status === 416) { finish(0, 0); return; }               /* Offset hinter dem Ende */
        if (r.status === 404 || r.status === 410) { finish(1, 0); return; }
        if (r.status !== 206 && r.status !== 200) { finish(2, 0); return; }
        return r.arrayBuffer().then((buf) => {
            if (!live()) return;
            let bytes = new Uint8Array(buf);
            if (r.status === 200) bytes = bytes.subarray(Math.min(offset, bytes.length)); /* Server ohne Range */
            const n = Math.min(bytes.length, size);
            HEAPU8.set(bytes.subarray(0, n), dst);
            finish(0, n);
        });
    }).catch(() => finish(2, 0));
})

/* Nächste fertige Anfrage: Code (0 gut, 1 nicht gefunden, 2 Fehler, 3 keine Umgebung) oder −1. */
EM_JS(int, nhal_js_fetch_take, (double* id, int* bytes), {
    const t = globalThis.nhalFetch;
    if (!t || !t.done.length) return -1;
    const d = t.done.shift();
    HEAPF64[id >> 3] = d[0];
    HEAP32[bytes >> 2] = d[2];
    return d[1];
})

EM_JS(void, nhal_js_fetch_reset, (void), { globalThis.nhalFetch = null; })

/* Abbrechen: schreibt danach nicht mehr in den Speicher und meldet nichts. */
EM_JS(void, nhal_js_fetch_cancel, (double id), {
    const t = globalThis.nhalFetch;
    if (!t) return;
    const ctl = t.live.get(id);
    t.live.delete(id);
    if (ctl) ctl.abort();
})
/* clang-format on */

static bool remote_start(nhal_io_engine* e, nhal_io_job* j) {
    (void)e;
    if (!nhal_io_is_url(j->path)) return false;
    j->state = NHAL_IO_REMOTE;
    if (j->size == 0) {
        j->state = NHAL_IO_FINISHED;
        j->bytes = 0;
        return true;
    }
    nhal_js_fetch_start((double)j->id, j->path, (double)j->offset, (double)j->size, j->buf);
    return true;
}

static void remote_cancel(nhal_io_engine* e, nhal_io_job* j) {
    (void)e;
    nhal_js_fetch_cancel((double)j->id);
}

static void remote_collect(nhal_io_engine* e) {
    double id = 0;
    int bytes = 0, code;
    while ((code = nhal_js_fetch_take(&id, &bytes)) >= 0) {
        nhal_status s = nhal_status_ok();
        if (code == 1) s = nhal_status_error(NHAL_ERR_NOT_FOUND, "Server meldet 404 für die URL");
        if (code == 2) s = nhal_status_error(NHAL_ERR_IO, "fetch fehlgeschlagen (Netz, CORS oder Serverfehler)");
        if (code == 3) s = nhal_status_error(NHAL_ERR_UNAVAILABLE, "Keine Seite bzw. kein fetch (z. B. node mit url:)");
        nhal_io_remote_finish(e, (uint64_t)id, s, (size_t)bytes);
    }
}
#endif

static nhal_status ar_submit(const char* path, uint64_t offset, size_t size, void* dst, nhal_read_done_fn done,
                             void* user, nhal_fs_request* out) {
    return nhal_io_submit(&E, path, offset, size, dst, 0, done, user, out);
}

static size_t ar_poll(size_t max) { return nhal_io_poll(&E, max); }
static void ar_drain(void) { nhal_io_drain(&E); }
static size_t ar_pending(void) { return nhal_io_pending(&E); }
static nhal_status ar_wait(nhal_fs_request r, uint64_t timeout_ns) { return nhal_io_wait(&E, r, timeout_ns); }
static nhal_status ar_result(nhal_fs_request r, size_t* bytes) { return nhal_io_result(&E, r, bytes); }
static uint32_t ar_threads(void) { return nhal_io_threads(&E); }
static nhal_status ar_cancel(nhal_fs_request r) { return nhal_io_cancel(&E, r); }

static nhal_status init(const nhal_allocator* allocator) {
#ifdef __EMSCRIPTEN__
    E.remote_start = remote_start;
    E.remote_collect = remote_collect;
    E.remote_cancel = remote_cancel;
#endif
    return nhal_io_init(&E, allocator, perform, READ_THREADS);
}

static void shutdown(void) {
#ifdef __EMSCRIPTEN__
    nhal_js_fetch_reset(); /* späte Antworten schreiben nicht mehr in den Speicher */
#endif
    nhal_io_shutdown(&E);
}

static const nhal_fs_async_read_v2 table = {
    sizeof(nhal_fs_async_read_v2), ar_submit, ar_poll, ar_drain, ar_pending, ar_wait, ar_result, ar_threads, ar_cancel,
};

const nhal_feature_impl nhal_impl_fs_async_read = { 2u, init, shutdown, &table };
