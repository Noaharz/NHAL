/*
 * fs.async_write – gemeinsamer Teil auf der I/O-Maschine (io_engine.c), mit
 * genau einem Schreib-Thread: Aufträge laufen in der Reihenfolge von submit().
 * Das Schreiben selbst liefert nhal_platform_write_range() der Plattform.
 */
#include "common/fs/io_engine.h"
#include "common/fs/write_range.h"
#include "nhal/features/fs/async_write.h"

static nhal_io_engine E;

static nhal_status perform(const nhal_allocator* alloc, nhal_io_job* j) {
    return nhal_platform_write_range(alloc, j->path, j->offset, j->buf, j->size, j->flags, &j->bytes);
}

static nhal_status aw_submit(const char* path, uint64_t offset, const void* src, size_t size, uint32_t flags,
                             nhal_write_done_fn done, void* user, nhal_fs_request* out) {
    if (flags & ~(uint32_t)(NHAL_WRITE_CREATE | NHAL_WRITE_TRUNCATE | NHAL_WRITE_APPEND | NHAL_WRITE_SYNC)) {
        if (out) *out = 0;
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannte Schreib-Flags");
    }
    if (path && nhal_io_is_url(path)) {
        if (out) *out = 0;
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "In URLs lässt sich nicht schreiben");
    }
    return nhal_io_submit(&E, path, offset, size, (void*)(uintptr_t)src, flags, done, user, out);
}

static size_t aw_poll(size_t max) { return nhal_io_poll(&E, max); }
static void aw_drain(void) { nhal_io_drain(&E); }
static size_t aw_pending(void) { return nhal_io_pending(&E); }
static nhal_status aw_wait(nhal_fs_request r, uint64_t timeout_ns) { return nhal_io_wait(&E, r, timeout_ns); }
static nhal_status aw_result(nhal_fs_request r, size_t* bytes) { return nhal_io_result(&E, r, bytes); }
static uint32_t aw_threads(void) { return nhal_io_threads(&E); }
static nhal_status aw_cancel(nhal_fs_request r) { return nhal_io_cancel(&E, r); }

static nhal_status init(const nhal_allocator* allocator) { return nhal_io_init(&E, allocator, perform, 1u); }
static void shutdown(void) { nhal_io_shutdown(&E); }

static const nhal_fs_async_write_v1 table = {
    sizeof(nhal_fs_async_write_v1), aw_submit, aw_poll, aw_drain, aw_pending, aw_wait, aw_result, aw_threads, aw_cancel,
};

const nhal_feature_impl nhal_impl_fs_async_write = { 1u, init, shutdown, &table };
