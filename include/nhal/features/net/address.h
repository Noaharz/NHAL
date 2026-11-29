/*
 * Gemeinsame Adresstypen für net.socket_udp und net.socket_tcp.
 * Adressen sind numerisch (IPv4 "1.2.3.4:5", IPv6 "[::1]:5"); Namen auflösen
 * gehört nicht zu diesen Features.
 */
#ifndef NHAL_FEATURES_NET_ADDRESS_H
#define NHAL_FEATURES_NET_ADDRESS_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nhal_net_family {
    NHAL_NET_IPV4 = 4,
    NHAL_NET_IPV6 = 6
} nhal_net_family;

typedef struct nhal_net_address {
    nhal_net_family family;
    uint8_t bytes[16]; /* IPv4: die ersten 4 Bytes, Netzwerk-Reihenfolge */
    uint16_t port;     /* Host-Reihenfolge */
} nhal_net_address;

/* Längster Text von format_address inklusive Nullbyte. */
#define NHAL_NET_ADDRESS_TEXT_MAX 48u

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_ADDRESS_H */
