/*
 * net.resolve, Version 1: Rechnernamen in Adressen auflösen (DNS, hosts-Datei)
 * für net.socket_udp und net.socket_tcp.
 *
 * resolve() blockiert, bis das System antwortet; bei langsamem oder fehlendem
 * Netz kann das Sekunden dauern. Spiele rufen es deshalb aus einem eigenen
 * Thread (thread.basic) oder beim Laden.
 *
 * Reihenfolge der Adressen: wie das System sie empfiehlt (RFC 6724). Jede
 * Adresse kommt einmal vor und trägt den übergebenen Port. Numerische Namen
 * ("192.0.2.1", "::1") gehen ohne Netz.
 *
 * Plattformabhängig:
 *   - macOS, Linux: getaddrinfo; Windows: getaddrinfo aus Winsock.
 *   - Web: abgelehnt – ein Browser löst Namen nur beim Verbinden selbst auf.
 */
#ifndef NHAL_FEATURES_NET_RESOLVE_H
#define NHAL_FEATURES_NET_RESOLVE_H

#include "nhal/features/net/address.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_net_resolve_v1 {
    uint32_t struct_size;
    /* family: 0 = IPv4 und IPv6, sonst NHAL_NET_IPV4 bzw. NHAL_NET_IPV6.
     * Schreibt höchstens capacity Adressen nach out; *count = Anzahl.
     * NHAL_ERR_NOT_FOUND = Name unbekannt; NHAL_ERR_UNAVAILABLE = kein Netz
     * bzw. Namensdienst gerade nicht erreichbar. */
    nhal_status (*resolve)(const char* host, uint16_t port, uint32_t family, nhal_net_address* out, uint32_t capacity,
                           uint32_t* count);
} nhal_net_resolve_v1;

static inline const nhal_net_resolve_v1* nhal_get_net_resolve_v1(const nhal_context* ctx) {
    return (const nhal_net_resolve_v1*)nhal_get(ctx, NHAL_FEATURE_NET_RESOLVE, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_RESOLVE_H */
