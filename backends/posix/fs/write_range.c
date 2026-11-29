/*
 * fs.async_write – Schreiben, POSIX (open + pwrite bzw. write bei APPEND, fsync).
 */
#if (defined(__linux__) || defined(__EMSCRIPTEN__)) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#define _FILE_OFFSET_BITS 64

#include "common/fs/write_range.h"
#include "posix/fs/errors.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

nhal_status nhal_platform_write_range(const nhal_allocator* alloc, const char* path, uint64_t offset,
                                      const void* src, size_t size, uint32_t flags, size_t* bytes) {
    (void)alloc;
    *bytes = 0;
    int oflags = O_WRONLY;
    if (flags & NHAL_WRITE_CREATE) oflags |= O_CREAT;
    if (flags & NHAL_WRITE_TRUNCATE) oflags |= O_TRUNC;
    if (flags & NHAL_WRITE_APPEND) oflags |= O_APPEND;
#ifdef O_CLOEXEC
    oflags |= O_CLOEXEC;
#endif
    int fd;
    do {
        fd = open(path, oflags, 0644);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return nhal_posix_error(errno);
    size_t total = 0;
    nhal_status status = nhal_status_ok();
    while (total < size) {
        const unsigned char* p = (const unsigned char*)src + total;
        const ssize_t n = (flags & NHAL_WRITE_APPEND) ? write(fd, p, size - total)
                                                      : pwrite(fd, p, size - total, (off_t)(offset + total));
        if (n < 0) {
            if (errno == EINTR) continue;
            status = nhal_posix_error(errno);
            break;
        }
        total += (size_t)n;
    }
    if (status.code == NHAL_OK && (flags & NHAL_WRITE_SYNC) && fsync(fd) != 0) status = nhal_posix_error(errno);
    if (close(fd) != 0 && status.code == NHAL_OK) status = nhal_posix_error(errno);
    *bytes = total;
    return status;
}
