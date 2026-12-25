/*
 * sys.stop_request – macOS, Linux: sigaction für SIGTERM, SIGINT, SIGHUP.
 * Der Handler setzt nur ein Bit und schreibt ein Byte in eine Selbst-Pipe;
 * wait() schläft mit poll() auf dieser Pipe.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "nhal/features/sys/stop_request.h"
#include "nhal/nhal_backend.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SUPPORTED (NHAL_STOP_TERMINATE | NHAL_STOP_INTERRUPT | NHAL_STOP_HANGUP)

static const struct {
    uint32_t reason;
    int sig;
} k_map[] = {
    { NHAL_STOP_TERMINATE, SIGTERM },
    { NHAL_STOP_INTERRUPT, SIGINT },
    { NHAL_STOP_HANGUP, SIGHUP },
};
#define MAP_COUNT (sizeof k_map / sizeof k_map[0])

static atomic_uint g_pending;
static int g_pipe[2] = { -1, -1 };
static uint32_t g_enabled;
static struct sigaction g_old[MAP_COUNT];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void on_signal(int sig) {
    const int saved = errno;
    for (size_t i = 0; i < MAP_COUNT; ++i) {
        if (k_map[i].sig == sig) atomic_fetch_or(&g_pending, k_map[i].reason);
    }
    const char b = 1;
    ssize_t rc = write(g_pipe[1], &b, 1); /* voll: es wartet ohnehin schon ein Byte */
    (void)rc;
    errno = saved;
}

static uint32_t sr_supported(void) { return SUPPORTED; }

static nhal_status sr_enable(uint32_t reasons) {
    if (!reasons) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reasons ist leer");
    if (reasons & ~(uint32_t)SUPPORTED)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "macOS/Linux melden nur TERMINATE, INTERRUPT und HANGUP");
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < MAP_COUNT; ++i) {
        if (!(reasons & k_map[i].reason) || (g_enabled & k_map[i].reason)) continue;
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        if (sigaction(k_map[i].sig, &sa, &g_old[i]) != 0) {
            pthread_mutex_unlock(&g_lock);
            return nhal_status_error(NHAL_ERR_IO, "sigaction schlug fehl");
        }
        g_enabled |= k_map[i].reason;
    }
    pthread_mutex_unlock(&g_lock);
    return nhal_status_ok();
}

static nhal_status sr_disable(uint32_t reasons) {
    if (reasons & ~(uint32_t)SUPPORTED)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "macOS/Linux melden nur TERMINATE, INTERRUPT und HANGUP");
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < MAP_COUNT; ++i) {
        if (!(reasons & k_map[i].reason) || !(g_enabled & k_map[i].reason)) continue;
        sigaction(k_map[i].sig, &g_old[i], NULL);
        g_enabled &= ~k_map[i].reason;
    }
    pthread_mutex_unlock(&g_lock);
    return nhal_status_ok();
}

static void drain(void) {
    char buf[64];
    while (read(g_pipe[0], buf, sizeof buf) > 0) {
    }
}

static nhal_status sr_take(uint32_t* reasons) {
    if (!reasons) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reasons fehlt");
    drain();
    *reasons = atomic_exchange(&g_pending, 0u);
    return nhal_status_ok();
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static nhal_status sr_wait(uint64_t timeout_ns, uint32_t* reasons) {
    if (!reasons) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reasons fehlt");
    *reasons = 0;
    const uint64_t start = now_ns();
    for (;;) {
        drain();
        const uint32_t got = atomic_exchange(&g_pending, 0u);
        if (got) {
            *reasons = got;
            return nhal_status_ok();
        }
        int ms = -1;
        if (timeout_ns != UINT64_MAX) {
            const uint64_t spent = now_ns() - start;
            if (spent >= timeout_ns) return nhal_status_error(NHAL_ERR_BUSY, "Zeit um");
            const uint64_t left = (timeout_ns - spent + 999999u) / 1000000u;
            ms = left > 0x7FFFFFFF ? 0x7FFFFFFF : (int)left;
        }
        struct pollfd p = { g_pipe[0], POLLIN, 0 };
        const int rc = poll(&p, 1, ms);
        if (rc < 0 && errno != EINTR) return nhal_status_error(NHAL_ERR_IO, "poll schlug fehl");
    }
}

static nhal_status sr_init(const nhal_allocator* allocator) {
    (void)allocator;
    if (pipe(g_pipe) != 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Keine Pipe für Signale");
    for (int i = 0; i < 2; ++i) {
        fcntl(g_pipe[i], F_SETFL, fcntl(g_pipe[i], F_GETFL, 0) | O_NONBLOCK);
        fcntl(g_pipe[i], F_SETFD, FD_CLOEXEC);
    }
    atomic_store(&g_pending, 0u);
    g_enabled = 0;
    return nhal_status_ok();
}

static void sr_shutdown(void) {
    sr_disable(SUPPORTED);
    close(g_pipe[0]);
    close(g_pipe[1]);
    g_pipe[0] = g_pipe[1] = -1;
}

static const nhal_sys_stop_request_v1 table = {
    sizeof(nhal_sys_stop_request_v1), sr_supported, sr_enable, sr_disable, sr_take, sr_wait,
};

const nhal_feature_impl nhal_impl_sys_stop_request = { 1u, sr_init, sr_shutdown, &table };
