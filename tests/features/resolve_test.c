/*
 * net.resolve: localhost (ohne Netz), numerische Namen, Filter nach Familie,
 * Port, Kapazität, Fehler. Ein unbekannter Name muss NOT_FOUND oder – ohne
 * erreichbaren Namensdienst – UNAVAILABLE melden.
 */
#include "nhal/features/net/resolve.h"
#include "check.h"

#include <string.h>

static bool is_loopback(const nhal_net_address* a) {
    static const uint8_t v6[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
    return (a->family == NHAL_NET_IPV4 && a->bytes[0] == 127) ||
           (a->family == NHAL_NET_IPV6 && memcmp(a->bytes, v6, 16) == 0);
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_NET_RESOLVE, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_net_resolve_v1* R = nhal_get_net_resolve_v1(ctx);
    if (!R) return check_report("resolve_test");

    nhal_net_address a[8];
    uint32_t n = 0;
    CHECK_OK(R->resolve("localhost", 8080, 0, a, 8, &n));
    CHECK(n >= 1);
    for (uint32_t i = 0; i < n; ++i) CHECK(is_loopback(&a[i]) && a[i].port == 8080);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t k = 0; k < i; ++k) CHECK(memcmp(&a[i], &a[k], sizeof a[i]) != 0); /* keine Doppelten */

    CHECK_OK(R->resolve("localhost", 1, NHAL_NET_IPV4, a, 8, &n));
    CHECK(n >= 1 && a[0].family == NHAL_NET_IPV4 && a[0].bytes[0] == 127);

    CHECK_OK(R->resolve("192.0.2.7", 53, 0, a, 8, &n));
    CHECK(n == 1 && a[0].family == NHAL_NET_IPV4 && a[0].bytes[0] == 192 && a[0].bytes[3] == 7 && a[0].port == 53);
#if defined(NHAL_PLATFORM_XERNEL)
    CHECK(R->resolve("2001:db8::5", 0, 0, a, 8, &n).code == NHAL_ERR_UNSUPPORTED); /* Xernel: nur IPv4 */
#else
    CHECK_OK(R->resolve("2001:db8::5", 0, 0, a, 8, &n));
    CHECK(n == 1 && a[0].family == NHAL_NET_IPV6 && a[0].bytes[0] == 0x20 && a[0].bytes[15] == 5);
#endif

    /* Kapazität 1: höchstens eine Adresse */
    CHECK_OK(R->resolve("localhost", 0, 0, a, 1, &n));
    CHECK(n == 1);

    const nhal_status unknown = R->resolve("nhal-gibt-es-nicht.invalid", 0, 0, a, 8, &n);
    CHECK((unknown.code == NHAL_ERR_NOT_FOUND || unknown.code == NHAL_ERR_UNAVAILABLE) && n == 0);
    CHECK(R->resolve(NULL, 0, 0, a, 8, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(R->resolve("localhost", 0, 5, a, 8, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(R->resolve("localhost", 0, 0, NULL, 8, &n).code == NHAL_ERR_INVALID_ARGUMENT);
#if defined(NHAL_PLATFORM_XERNEL)
    /* Echter DNS: QEMU leitet Anfragen an 10.0.2.3 an den Namensdienst des Rechners weiter.
     * Ohne Netz draußen darf das scheitern, aber nur mit UNAVAILABLE oder NOT_FOUND. */
    const nhal_status dns = R->resolve("example.com", 80, NHAL_NET_IPV4, a, 8, &n);
    if (nhal_ok(dns)) {
        CHECK(n >= 1 && a[0].family == NHAL_NET_IPV4 && a[0].port == 80 && a[0].bytes[0] != 127);
        printf("resolve_test: DNS über Xernel – example.com hat %u Adresse(n)\n", (unsigned)n);
    } else {
        CHECK(dns.code == NHAL_ERR_UNAVAILABLE || dns.code == NHAL_ERR_NOT_FOUND);
        printf("resolve_test: DNS nicht erreichbar in dieser Umgebung – %s\n", dns.reason);
    }
#endif
    printf("resolve_test: localhost, numerisch, Familie, Kapazität, unbekannt (%s) geprüft\n",
           unknown.code == NHAL_ERR_NOT_FOUND ? "NOT_FOUND" : "UNAVAILABLE");
    nhal_shutdown(ctx);
    return check_report("resolve_test");
}
