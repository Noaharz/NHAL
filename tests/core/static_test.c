/* Statische Bindung: NHAL_STATIC_* zeigt auf dieselbe Tabelle wie nhal_get(). */
#include "nhal/features/time/monotonic.h"
#include "nhal/nhal_static.h"
#include "check.h"

int main(void) {
    const nhal_request req = { NHAL_FEATURE_TIME_MONOTONIC, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_time_monotonic_v1* clock = NHAL_STATIC_TIME_MONOTONIC;
    CHECK(clock == nhal_get_time_monotonic_v1(ctx));
    CHECK(clock->struct_size == sizeof(nhal_time_monotonic_v1));
    const uint64_t a = clock->now_ns();
    CHECK(clock->now_ns() >= a);
    /* Die Uhr läuft auch: warten, bis sich der Wert ändert (ohne Sleep, das es nicht überall gibt). */
    uint64_t b = a;
    for (unsigned long i = 0; i < 400000000ul && b == a; ++i) b = clock->now_ns();
    CHECK(b > a);
    CHECK(clock->resolution_ns() >= 1 && clock->resolution_ns() < 100000000u);
    printf("static_test: Uhr läuft, Auflösung %llu ns\n", (unsigned long long)clock->resolution_ns());
    nhal_shutdown(ctx);
    return check_report("static_test");
}
