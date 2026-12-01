/*
 * thread.basic – POSIX (pthreads). macOS, Linux und Xernel (ab 0.36.0; dort
 * höchstens 16 Threads je Prozess, alle auf einer CPU, keine Thread-Namen).
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "nhal/features/thread/basic.h"
#include "nhal/nhal_backend.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

#ifndef EINTR
#define EINTR (-4) /* libc ohne Signale (Xernel): kommt nie vor */
#endif

static const nhal_allocator* g_alloc;

struct nhal_os_thread {
    pthread_t id;
    nhal_thread_fn fn;
    void* user;
    int result;
    char name[16];
};

struct nhal_os_mutex {
    pthread_mutex_t m;
};

struct nhal_os_cond {
    pthread_cond_t c;
};

static void* zalloc(size_t size) {
    void* p = g_alloc->alloc(g_alloc->user, size, 16);
    if (p) memset(p, 0, size);
    return p;
}

static void zfree(void* p, size_t size) {
    if (p) g_alloc->free(g_alloc->user, p, size);
}

static void name_self(const char* name) {
    if (!name || !name[0]) return;
    char n[16];
    size_t len = strlen(name);
    if (len > 15) len = 15;
    memcpy(n, name, len);
    n[len] = '\0';
#if defined(__APPLE__)
    pthread_setname_np(n);
#elif defined(__linux__)
    pthread_setname_np(pthread_self(), n);
#endif
}

static void* trampoline(void* arg) {
    nhal_os_thread* t = (nhal_os_thread*)arg;
    name_self(t->name);
    t->result = t->fn(t->user);
    return NULL;
}

static nhal_status th_create(nhal_thread_fn fn, void* user, const nhal_thread_desc* d, nhal_os_thread** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!fn) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "fn ist NULL");
    if (d && d->stack_size && d->stack_size < 65536u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "stack_size: 0 oder mindestens 64 KiB");
    nhal_os_thread* t = (nhal_os_thread*)zalloc(sizeof *t);
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Thread");
    t->fn = fn;
    t->user = user;
    if (d && d->name) {
        size_t len = strlen(d->name);
        if (len > 15) len = 15;
        memcpy(t->name, d->name, len);
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (d && d->stack_size) {
        const long page = sysconf(_SC_PAGESIZE);
        size_t size = d->stack_size;
        if (page > 0) size = (size + (size_t)page - 1u) / (size_t)page * (size_t)page;
        pthread_attr_setstacksize(&attr, size);
    }
    const int rc = pthread_create(&t->id, &attr, trampoline, t);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        zfree(t, sizeof *t);
        return nhal_status_error(rc == EAGAIN ? NHAL_ERR_UNAVAILABLE : NHAL_ERR_INVALID_ARGUMENT,
                                 "pthread_create fehlgeschlagen");
    }
    *out = t;
    return nhal_status_ok();
}

static nhal_status th_join(nhal_os_thread* t, int* result) {
    if (!t) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Thread ist NULL");
    if (pthread_equal(t->id, pthread_self())) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Thread wartet auf sich selbst");
    const int rc = pthread_join(t->id, NULL);
    if (rc != 0) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pthread_join fehlgeschlagen");
    if (result) *result = t->result;
    zfree(t, sizeof *t);
    return nhal_status_ok();
}

/* Freigabe beim Ende des Threads – über einen Wächter-Thread, damit detach() sofort zurückkehrt. */
static void* reaper(void* arg) {
    nhal_os_thread* t = (nhal_os_thread*)arg;
    pthread_join(t->id, NULL);
    zfree(t, sizeof *t);
    return NULL;
}

static void th_detach(nhal_os_thread* t) {
    if (!t) return;
    pthread_t r;
    if (pthread_create(&r, NULL, reaper, t) == 0) {
        pthread_detach(r);
    } else { /* kein Wächter möglich: Thread selbst lösen, Verwaltung bleibt liegen */
        pthread_detach(t->id);
    }
}

static uint64_t th_current_id(void) {
#if defined(__APPLE__)
    uint64_t id = 0;
    pthread_threadid_np(NULL, &id);
    return id;
#elif defined(__linux__)
    return (uint64_t)syscall(SYS_gettid);
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}

static void th_sleep_ns(uint64_t ns) {
    struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static void th_yield(void) { sched_yield(); }

static uint32_t th_hardware(void) {
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (uint32_t)n : 1u;
}

/* ── Mutex, Bedingung ──────────────────────────────────────────────────── */

static nhal_status mx_create(nhal_os_mutex** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = (nhal_os_mutex*)zalloc(sizeof **out);
    if (!*out) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Mutex");
    pthread_mutex_init(&(*out)->m, NULL);
    return nhal_status_ok();
}

static void mx_destroy(nhal_os_mutex* m) {
    if (!m) return;
    pthread_mutex_destroy(&m->m);
    zfree(m, sizeof *m);
}

static void mx_lock(nhal_os_mutex* m) { pthread_mutex_lock(&m->m); }
static bool mx_try_lock(nhal_os_mutex* m) { return pthread_mutex_trylock(&m->m) == 0; }
static void mx_unlock(nhal_os_mutex* m) { pthread_mutex_unlock(&m->m); }

static nhal_status cv_create(nhal_os_cond** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = (nhal_os_cond*)zalloc(sizeof **out);
    if (!*out) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Bedingung");
#if defined(__APPLE__) || defined(NHAL_PLATFORM_XERNEL)
    pthread_cond_init(&(*out)->c, NULL); /* Xernel: timedwait misst ohnehin auf CLOCK_MONOTONIC */
#else
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&(*out)->c, &a);
    pthread_condattr_destroy(&a);
#endif
    return nhal_status_ok();
}

static void cv_destroy(nhal_os_cond* c) {
    if (!c) return;
    pthread_cond_destroy(&c->c);
    zfree(c, sizeof *c);
}

static void cv_wait(nhal_os_cond* c, nhal_os_mutex* m) { pthread_cond_wait(&c->c, &m->m); }

static nhal_status cv_wait_ns(nhal_os_cond* c, nhal_os_mutex* m, uint64_t ns) {
    int rc;
#if defined(__APPLE__)
    const struct timespec rel = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    rc = pthread_cond_timedwait_relative_np(&c->c, &m->m, &rel); /* relativ, nicht von der Uhrzeit abhängig */
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t sum = (uint64_t)ts.tv_nsec + ns % 1000000000ull;
    ts.tv_sec += (time_t)(ns / 1000000000ull + sum / 1000000000ull);
    ts.tv_nsec = (long)(sum % 1000000000ull);
    rc = pthread_cond_timedwait(&c->c, &m->m, &ts);
#endif
    return rc == ETIMEDOUT ? nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen") : nhal_status_ok();
}

static void cv_signal(nhal_os_cond* c) { pthread_cond_signal(&c->c); }
static void cv_broadcast(nhal_os_cond* c) { pthread_cond_broadcast(&c->c); }

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_thread_basic_v1 table = {
    sizeof(nhal_thread_basic_v1),
    th_create, th_join, th_detach, th_current_id, name_self, th_sleep_ns, th_yield, th_hardware,
    mx_create, mx_destroy, mx_lock, mx_try_lock, mx_unlock,
    cv_create, cv_destroy, cv_wait, cv_wait_ns, cv_signal, cv_broadcast,
};

const nhal_feature_impl nhal_impl_thread_basic = { 1u, feature_init, feature_shutdown, &table };
