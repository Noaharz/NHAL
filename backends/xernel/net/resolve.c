/*
 * net.resolve – Xernel. Xernel hat noch keinen DNS-Client: aufgelöst werden
 * nur numerische IPv4-Adressen und "localhost" (127.0.0.1). Andere Namen
 * liefern NHAL_ERR_UNAVAILABLE, IPv6 NHAL_ERR_UNSUPPORTED.
 */
#include "nhal/features/net/resolve.h"
#include "nhal/nhal_backend.h"

#include <arpa/inet.h>
#include <string.h>

static nhal_status x_resolve(const char* host, uint16_t port, uint32_t family, nhal_net_address* out, uint32_t cap,
                             uint32_t* count) {
    if (count) *count = 0;
    if (!host || !host[0] || !count || (cap && !out))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "host, out oder count fehlt");
    if (family != 0 && family != NHAL_NET_IPV4 && family != NHAL_NET_IPV6)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "family: 0, NHAL_NET_IPV4 oder NHAL_NET_IPV6");
    if (family == NHAL_NET_IPV6 || strchr(host, ':')) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    nhal_net_address a;
    memset(&a, 0, sizeof a);
    a.family = NHAL_NET_IPV4;
    a.port = port;
    if (!strcmp(host, "localhost")) {
        a.bytes[0] = 127;
        a.bytes[3] = 1;
    } else if (inet_pton(AF_INET, host, a.bytes) != 1) {
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Xernel hat noch keinen Namensdienst (DNS)");
    }
    if (cap) {
        out[0] = a;
        *count = 1;
    }
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_net_resolve_v1 table = { sizeof(nhal_net_resolve_v1), x_resolve };

const nhal_feature_impl nhal_impl_net_resolve = { 1u, feature_init, feature_shutdown, &table };
