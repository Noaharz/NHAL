/* sys.random: Bytes kommen vollständig, unterscheiden sich, below() bleibt im Bereich und trifft alle Werte. */
#include "nhal/features/sys/random.h"
#include "check.h"

#include <string.h>

int main(void) {
    const nhal_request req[] = { { NHAL_FEATURE_SYS_RANDOM, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_sys_random_v1* r = nhal_get_sys_random_v1(ctx);
    CHECK(r != NULL);
    if (r) {
        unsigned char a[64], b[64];
        memset(a, 0, sizeof a);
        memset(b, 0, sizeof b);
        CHECK_OK(r->fill(a, sizeof a));
        CHECK_OK(r->fill(b, sizeof b));
        CHECK(memcmp(a, b, sizeof a) != 0);
        /* Grobe Prüfung: in 64 KiB kommt jeder Bytewert vor, keiner übermäßig oft. */
        static unsigned char big[65536];
        CHECK_OK(r->fill(big, sizeof big));
        unsigned counts[256] = { 0 };
        for (size_t i = 0; i < sizeof big; ++i) ++counts[big[i]];
        unsigned lo = 0xFFFFFFFFu, hi = 0;
        for (int i = 0; i < 256; ++i) {
            if (counts[i] < lo) lo = counts[i];
            if (counts[i] > hi) hi = counts[i];
        }
        CHECK(lo > 128 && hi < 400); /* Erwartung 256 je Wert */
        CHECK_OK(r->fill(NULL, 0));
        CHECK(r->fill(NULL, 4).code == NHAL_ERR_INVALID_ARGUMENT);

        bool seen[6] = { false };
        for (int i = 0; i < 600; ++i) {
            uint64_t v = 99;
            CHECK_OK(r->below(6, &v));
            CHECK(v < 6);
            if (v < 6) seen[v] = true;
        }
        for (int i = 0; i < 6; ++i) CHECK(seen[i]);
        uint64_t v = 7;
        CHECK_OK(r->below(1, &v));
        CHECK(v == 0);
        CHECK_OK(r->below(UINT64_MAX, &v));
        CHECK(r->below(0, &v).code == NHAL_ERR_INVALID_ARGUMENT);
        printf("random_test: fill und below (Verteilung grob geprüft)\n");
    }
    nhal_shutdown(ctx);
    return check_report("random_test");
}
