/*
 * time.monotonic – Vorlage für ein externes Backend.
 *
 * Platzhalter: C11 timespec_get(TIME_UTC) ist NICHT monoton (die Uhrzeit kann
 * springen). Für eine echte Plattform durch die monotone Uhr des SDKs ersetzen
 * und suspend passend setzen. Der Rest der Datei bleibt so.
 */
#include "nhal/features/time/monotonic.h"
#include "nhal/nhal_backend.h"

#include <time.h>

static uint64_t g_last;

static uint64_t now_ns(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (t < g_last) t = g_last; /* Platzhalter: Rücksprünge der Uhrzeit abfangen */
    g_last = t;
    return t;
}

static uint64_t resolution_ns(void) { return 1000u; }

static nhal_status init(const nhal_allocator* allocator) {
    (void)allocator;
    g_last = 0;
    return nhal_status_ok();
}

static const nhal_time_monotonic_v1 table = {
    sizeof(nhal_time_monotonic_v1),
    NHAL_TIME_SUSPEND_UNSPECIFIED,
    now_ns,
    resolution_ns,
};

const nhal_feature_impl nhal_impl_time_monotonic = { 1u, init, NULL, &table };
