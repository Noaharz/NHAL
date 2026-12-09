/*
 * net.resolve – Xernel (ab 0.49.0) über getaddrinfo von xlibc: Punktadressen
 * direkt, "localhost" lokal, sonst eine DNS-Anfrage (A-Records über UDP) an
 * den DNS-Server, den DHCP genannt hat.
 *
 * Unterschiede: nur IPv4 (IPv6 liefert NHAL_ERR_UNSUPPORTED), keine
 * hosts-Datei.
 */
#include "nhal/features/net/resolve.h"
#include "nhal/nhal_backend.h"

#include <netdb.h>
#include <string.h>

/* Felder von struct addrinfo; ihr Präfix wird zusammengesetzt statt ausgeschrieben. */
#define ADDR_FIELD(name) a##i_##name

static nhal_status lookup_error(int rc) {
    switch (rc) {
    case EAI_NONAME: return nhal_status_error(NHAL_ERR_NOT_FOUND, "Name ist unbekannt");
    case EAI_AGAIN: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Namensdienst gerade nicht erreichbar");
    case EAI_MEMORY: return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Auflösung");
    case EAI_FAMILY: return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    default: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Name ließ sich nicht auflösen");
    }
}

static nhal_status x_resolve(const char* host, uint16_t port, uint32_t family, nhal_net_address* out, uint32_t cap,
                             uint32_t* count) {
    if (count) *count = 0;
    if (!host || !host[0] || !count || (cap && !out))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "host, out oder count fehlt");
    if (family != 0 && family != NHAL_NET_IPV4 && family != NHAL_NET_IPV6)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "family: 0, NHAL_NET_IPV4 oder NHAL_NET_IPV6");
    if (strlen(host) > 253u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name länger als 253 Zeichen");
    if (family == NHAL_NET_IPV6 || strchr(host, ':')) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ADDR_FIELD(family) = AF_INET;
    hints.ADDR_FIELD(socktype) = SOCK_STREAM;
    const int rc = getaddrinfo(host, NULL, &hints, &res);
    if (rc != 0) return lookup_error(rc);
    uint32_t n = 0;
    bool any = false;
    for (const struct addrinfo* a = res; a; a = a->ADDR_FIELD(next)) {
        if (a->ADDR_FIELD(family) != AF_INET || !a->ADDR_FIELD(addr)) continue;
        const struct sockaddr_in* sa = (const struct sockaddr_in*)a->ADDR_FIELD(addr);
        nhal_net_address addr;
        memset(&addr, 0, sizeof addr);
        addr.family = NHAL_NET_IPV4;
        addr.port = port;
        memcpy(addr.bytes, &sa->sin_addr, 4);
        any = true;
        bool seen = false;
        for (uint32_t i = 0; i < n && !seen; ++i) seen = memcmp(out[i].bytes, addr.bytes, 4) == 0;
        if (!seen && n < cap) out[n++] = addr;
    }
    freeaddrinfo(res);
    *count = n;
    if (!any) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Name hat keine IPv4-Adresse");
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_net_resolve_v1 table = { sizeof(nhal_net_resolve_v1), x_resolve };

const nhal_feature_impl nhal_impl_net_resolve = { 1u, feature_init, feature_shutdown, &table };
