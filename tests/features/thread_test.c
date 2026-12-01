/*
 * thread.basic: vier Threads zählen unter einem Mutex, Ergebnis über join,
 * try_lock gegen einen fremden Halter, Erzeuger/Verbraucher mit Bedingung,
 * Zeitlimit, Namen und IDs, detach.
 */
#include "nhal/features/thread/basic.h"
#include "check.h"

#include <string.h>
#include <time.h>

static const nhal_thread_basic_v1* T;
static nhal_os_mutex* g_m;
static nhal_os_cond* g_c;
static long g_count;
static int g_queue, g_done;
static uint64_t g_ids[4];

static uint64_t now_ns(void) {
    struct timespec ts;
#if defined(NHAL_PLATFORM_XERNEL)
    clock_gettime(CLOCK_MONOTONIC, &ts); /* xlibc hat keine Wanduhr */
#else
    timespec_get(&ts, TIME_UTC);
#endif
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int counter(void* user) {
    const int idx = (int)(intptr_t)user;
    g_ids[idx] = T->current_id();
    for (int i = 0; i < 10000; ++i) {
        T->mutex_lock(g_m);
        ++g_count;
        T->mutex_unlock(g_m);
    }
    return 100 + idx;
}

static volatile int g_held, g_release; /* nur als Signal; gelesen mit Pausen */

static int holder(void* user) {
    (void)user;
    T->mutex_lock(g_m);
    g_held = 1;
    while (!g_release) T->sleep_ns(1000000ull); /* halten, bis der Test fertig geprüft hat */
    T->mutex_unlock(g_m);
    return 0;
}

static int consumer(void* user) {
    (void)user;
    int got = 0;
    T->mutex_lock(g_m);
    while (got < 50) {
        while (g_queue == 0) T->cond_wait(g_c, g_m);
        got += g_queue;
        g_queue = 0;
        T->cond_broadcast(g_c);
    }
    g_done = 1;
    T->mutex_unlock(g_m);
    return got;
}

static int quick(void* user) {
    (void)user;
    return 0;
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_THREAD_BASIC, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    T = nhal_get_thread_basic_v1(ctx);
    if (!T) return check_report("thread_test");
    CHECK_OK(T->mutex_create(&g_m));
    CHECK_OK(T->cond_create(&g_c));
    CHECK(T->hardware_threads() >= 1);
    T->set_name("nhal-test-hauptthread"); /* wird auf 15 Bytes gekürzt */

    nhal_os_thread* th[4] = { NULL };
    const nhal_thread_desc d = { "nhal-zaehler", 256 * 1024 };
    for (int i = 0; i < 4; ++i) CHECK_OK(T->create(counter, (void*)(intptr_t)i, &d, &th[i]));
    for (int i = 0; i < 4; ++i) {
        int rc = -1;
        CHECK_OK(T->join(th[i], &rc));
        CHECK(rc == 100 + i);
    }
    CHECK(g_count == 40000);
    for (int i = 0; i < 4; ++i) {
        CHECK(g_ids[i] != 0 && g_ids[i] != T->current_id());
        for (int k = 0; k < i; ++k) CHECK(g_ids[i] != g_ids[k]);
    }

    /* try_lock gegen einen anderen Halter */
    nhal_os_thread* h = NULL;
    CHECK_OK(T->create(holder, NULL, NULL, &h));
    for (int i = 0; i < 5000 && !g_held; ++i) T->sleep_ns(1000000ull);
    CHECK(g_held);
    CHECK(!T->mutex_try_lock(g_m));
    g_release = 1;
    CHECK_OK(T->join(h, NULL));
    CHECK(T->mutex_try_lock(g_m));
    T->mutex_unlock(g_m);

    /* Erzeuger/Verbraucher */
    nhal_os_thread* c = NULL;
    CHECK_OK(T->create(consumer, NULL, NULL, &c));
    for (int i = 0; i < 50; ++i) {
        T->mutex_lock(g_m);
        while (g_queue != 0) T->cond_wait(g_c, g_m);
        g_queue = 1;
        T->cond_broadcast(g_c);
        T->mutex_unlock(g_m);
    }
    int got = 0;
    CHECK_OK(T->join(c, &got));
    CHECK(got == 50 && g_done == 1);

    /* Zeitlimit */
    T->mutex_lock(g_m);
    const uint64_t t0 = now_ns();
    const nhal_status w = T->cond_wait_ns(g_c, g_m, 20000000ull);
    const uint64_t spent = now_ns() - t0;
    T->mutex_unlock(g_m);
    CHECK(w.code == NHAL_ERR_BUSY && spent >= 15000000ull);

    /* Fehler und detach */
    nhal_os_thread* bad = NULL;
    const nhal_thread_desc tiny = { NULL, 1024 };
    CHECK(T->create(quick, NULL, &tiny, &bad).code == NHAL_ERR_INVALID_ARGUMENT && !bad);
    CHECK(T->create(NULL, NULL, NULL, &bad).code == NHAL_ERR_INVALID_ARGUMENT);
    nhal_os_thread* det = NULL;
    CHECK_OK(T->create(quick, NULL, NULL, &det));
    T->detach(det);
    T->sleep_ns(20000000ull); /* Wächter räumt auf, bevor shutdown kommt */
    printf("thread_test: Zählen (40000), try_lock, Bedingung, Zeitlimit (%.1f ms), detach geprüft\n",
           (double)spent / 1e6);

    T->cond_destroy(g_c);
    T->mutex_destroy(g_m);
    nhal_shutdown(ctx);
    return check_report("thread_test");
}
