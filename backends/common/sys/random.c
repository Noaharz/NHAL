/*
 * sys.random – macOS (arc4random_buf), Linux (getrandom, sonst /dev/urandom),
 * Windows (BCryptGenRandom), Web (getentropy → crypto.getRandomValues).
 */
#if (defined(__linux__) || defined(__EMSCRIPTEN__)) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* getrandom bzw. getentropy unter -std=c11 */
#endif

#include "nhal/features/sys/random.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h> /* arc4random_buf */
#elif defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>
#elif defined(__EMSCRIPTEN__)
#include <sys/random.h> /* getentropy */
#include <unistd.h>
#endif

static nhal_status rnd_fill(void* buffer, size_t size) {
    if (!buffer && size) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer fehlt");
    unsigned char* p = (unsigned char*)buffer;
#if defined(_WIN32)
    while (size) {
        const ULONG n = size > 0x40000000u ? 0x40000000u : (ULONG)size;
        if (BCryptGenRandom(NULL, p, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
            return nhal_status_error(NHAL_ERR_IO, "BCryptGenRandom schlug fehl");
        p += n;
        size -= n;
    }
#elif defined(__APPLE__)
    arc4random_buf(p, size);
#elif defined(__linux__)
    while (size) {
        const ssize_t n = getrandom(p, size, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != ENOSYS) return nhal_status_error(NHAL_ERR_IO, "getrandom schlug fehl");
            /* Kernel vor 3.17: /dev/urandom */
            int fd;
            do {
                fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
            } while (fd < 0 && errno == EINTR);
            if (fd < 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Weder getrandom noch /dev/urandom verfügbar");
            while (size) {
                const ssize_t r = read(fd, p, size);
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) {
                    close(fd);
                    return nhal_status_error(NHAL_ERR_IO, "/dev/urandom ließ sich nicht lesen");
                }
                p += r;
                size -= (size_t)r;
            }
            close(fd);
            return nhal_status_ok();
        }
        p += n;
        size -= (size_t)n;
    }
#elif defined(__EMSCRIPTEN__)
    while (size) {
        const size_t n = size > 256 ? 256 : size; /* getentropy nimmt höchstens 256 Bytes */
        if (getentropy(p, n) != 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "crypto.getRandomValues fehlt");
        p += n;
        size -= n;
    }
#else
#error "sys.random: keine Zufallsquelle für diese Plattform"
#endif
    return nhal_status_ok();
}

static nhal_status rnd_below(uint64_t bound, uint64_t* out) {
    if (out) *out = 0;
    if (!out || bound == 0) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "bound muss größer als 0 sein, out ist nötig");
    /* Verwerfen statt Modulo: Werte ab dem größten Vielfachen von bound fallen weg. */
    const uint64_t limit = UINT64_MAX - (UINT64_MAX % bound + 1u) % bound;
    for (;;) {
        uint64_t v;
        const nhal_status s = rnd_fill(&v, sizeof v);
        if (!nhal_ok(s)) return s;
        if (v <= limit) {
            *out = v % bound;
            return nhal_status_ok();
        }
    }
}

static nhal_status rnd_init(const nhal_allocator* allocator) {
    (void)allocator;
    unsigned char probe[16]; /* Quelle beim Start einmal prüfen */
    return rnd_fill(probe, sizeof probe);
}

static const nhal_sys_random_v1 table = { sizeof(nhal_sys_random_v1), rnd_fill, rnd_below };

const nhal_feature_impl nhal_impl_sys_random = { 1u, rnd_init, NULL, &table };
