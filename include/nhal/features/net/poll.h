/*
 * net.poll, Version 1: auf viele Sockets gleichzeitig warten.
 *
 * Statt jeden Socket einzeln mit seinem wait() abzufragen, kommen TCP- und
 * UDP-Sockets in eine Wartemenge (Poller). wait() schläft, bis einer davon
 * bereit ist, die Zeit um ist oder ein anderer Thread wake() ruft.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Sockets kommen aus net.socket_tcp und net.socket_udp desselben
 *     Kontexts; beide Features müssen aktiv sein, um Sockets hinzuzufügen.
 *     Ein Socket darf höchstens einmal in einem Poller stehen. Vor close()
 *     des Sockets remove() rufen.
 *   - events: NHAL_POLL_READABLE (Daten da, Verbindung wartet beim Server,
 *     Gegenstelle hat geschlossen) und/oder NHAL_POLL_WRITABLE (senden geht,
 *     Verbindungsaufbau fertig). Ergebnisse können zusätzlich
 *     NHAL_POLL_ERROR tragen (Fehler am Socket), auch wenn es nicht
 *     verlangt war.
 *   - Pegelgesteuert: Ein Socket bleibt bereit, bis die App liest bzw.
 *     schreibt; wait() meldet ihn dann wieder.
 *   - wait() füllt höchstens capacity Einträge; sind mehr bereit, kommen die
 *     übrigen beim nächsten Aufruf zuerst dran. NHAL_OK mit *count > 0 =
 *     bereit; NHAL_OK mit *count == 0 = durch wake() geweckt; NHAL_ERR_BUSY =
 *     Zeit um. timeout_ns 0 fragt nur ab, UINT64_MAX wartet ohne Frist.
 *   - wake() ist aus jedem Thread erlaubt und weckt ein laufendes oder das
 *     nächste wait(). Alles andere (add, modify, remove, wait) gehört zu
 *     einem Thread zur Zeit.
 *   - Der Aufwand von wait() wächst mit der Zahl der Sockets (poll); bis
 *     einige Tausend ist das unkritisch.
 *
 * Plattformabhängig:
 *   - macOS/Linux: poll() mit einer Pipe zum Wecken.
 *   - Windows: WSAPoll mit einem UDP-Socket auf 127.0.0.1 zum Wecken. Vor
 *     Windows 10 2004 meldet WSAPoll einen gescheiterten Verbindungsaufbau
 *     nicht; dann hilft net.socket_tcp connected() mit Frist.
 *   - Xernel: geplant (siehe Plattform-Matrix). Web: abgelehnt, dort gibt es
 *     weder TCP- noch UDP-Sockets.
 */
#ifndef NHAL_FEATURES_NET_POLL_H
#define NHAL_FEATURES_NET_POLL_H

#include "nhal/features/net/socket_tcp.h"
#include "nhal/features/net/socket_udp.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_net_poller nhal_net_poller;

enum {
    NHAL_POLL_READABLE = 1u << 0,
    NHAL_POLL_WRITABLE = 1u << 1,
    NHAL_POLL_ERROR = 1u << 2 /* nur in Ergebnissen */
};

typedef struct nhal_net_poll_event {
    void* user;      /* wie bei add_* angegeben */
    uint32_t events; /* NHAL_POLL_* */
} nhal_net_poll_event;

typedef struct nhal_net_poll_v1 {
    uint32_t struct_size;
    nhal_status (*create)(nhal_net_poller** out);
    void (*destroy)(nhal_net_poller* poller);
    nhal_status (*add_tcp)(nhal_net_poller* poller, nhal_tcp_socket* socket, uint32_t events, void* user);
    nhal_status (*add_udp)(nhal_net_poller* poller, nhal_udp_socket* socket, uint32_t events, void* user);
    /* socket: der bei add_* übergebene Zeiger. Unbekannt: NHAL_ERR_NOT_FOUND. */
    nhal_status (*modify)(nhal_net_poller* poller, const void* socket, uint32_t events, void* user);
    nhal_status (*remove)(nhal_net_poller* poller, const void* socket);
    nhal_status (*wait)(nhal_net_poller* poller, nhal_net_poll_event* events, size_t capacity, uint64_t timeout_ns,
                        size_t* count);
    nhal_status (*wake)(nhal_net_poller* poller);
} nhal_net_poll_v1;

static inline const nhal_net_poll_v1* nhal_get_net_poll_v1(const nhal_context* ctx) {
    return (const nhal_net_poll_v1*)nhal_get(ctx, NHAL_FEATURE_NET_POLL, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_POLL_H */
