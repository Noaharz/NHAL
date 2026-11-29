/*
 * net.socket_tcp, Version 1: TCP-Verbindungen.
 *
 * Semantik (gleich auf allen Plattformen, wie ipc.local_socket):
 *   - Alles ist nicht blockierend. accept/send/recv liefern NHAL_ERR_BUSY,
 *     wenn gerade nichts geht; wait() wartet mit Zeitlimit darauf.
 *   - connect() kehrt sofort zurück; der Aufbau läuft im Hintergrund.
 *     connected() sagt, wie weit er ist: NHAL_OK = verbunden, NHAL_ERR_BUSY =
 *     noch im Aufbau, NHAL_ERR_UNAVAILABLE = abgelehnt oder nicht erreichbar.
 *     wait(…, NHAL_TCP_WRITABLE, …) meldet sich, sobald der Aufbau fertig ist
 *     (erfolgreich oder nicht).
 *   - send() schreibt so viel, wie gerade passt (*sent); recv() liest, was da
 *     ist (*received). Hat die Gegenstelle geschlossen und ist nichts mehr da,
 *     liefert recv() NHAL_ERR_UNAVAILABLE. Schreiben auf eine geschlossene
 *     Verbindung beendet den Prozess nie (kein SIGPIPE).
 *   - shutdown_send() schließt nur die Senderichtung (die Gegenstelle liest
 *     dann das Ende); empfangen geht weiter.
 *   - listen() auf einem belegten Port liefert NHAL_ERR_BUSY. Ein Port, auf
 *     dem gerade erst ein Server lief (TIME_WAIT), lässt sich sofort wieder
 *     nutzen.
 *   - IPv6-Sockets sind reine IPv6-Sockets (kein Dual-Stack), überall gleich.
 *   - Neue Verbindungen haben Nagle eingeschaltet (Systemstandard);
 *     set_nodelay() schaltet es ab – sinnvoll für kleine Spielnachrichten.
 *   - Ein Socket darf nicht gleichzeitig aus mehreren Threads benutzt werden.
 *
 * Plattformabhängig:
 *   - Web: abgelehnt, Browser erlauben keine rohen TCP-Verbindungen.
 */
#ifndef NHAL_FEATURES_NET_SOCKET_TCP_H
#define NHAL_FEATURES_NET_SOCKET_TCP_H

#include "nhal/features/net/address.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_tcp_socket nhal_tcp_socket;

enum { NHAL_TCP_READABLE = 1u << 0, NHAL_TCP_WRITABLE = 1u << 1 };

typedef struct nhal_net_socket_tcp_v1 {
    uint32_t struct_size;
    nhal_status (*parse_address)(const char* text, nhal_net_address* out);
    size_t (*format_address)(const nhal_net_address* address, char* buf, size_t capacity);
    /* Port 0 = vom System gewählt (local_address() verrät ihn). backlog 0 = Systemstandard. */
    nhal_status (*listen)(const nhal_net_address* bind, uint32_t backlog, nhal_tcp_socket** server);
    /* NHAL_ERR_BUSY = gerade niemand wartet. peer (darf NULL sein) bekommt die Adresse der Gegenstelle. */
    nhal_status (*accept)(nhal_tcp_socket* server, nhal_tcp_socket** connection, nhal_net_address* peer);
    nhal_status (*connect)(const nhal_net_address* to, nhal_tcp_socket** connection);
    nhal_status (*connected)(nhal_tcp_socket* s);
    nhal_status (*send)(nhal_tcp_socket* s, const void* data, size_t size, size_t* sent);
    nhal_status (*recv)(nhal_tcp_socket* s, void* buffer, size_t capacity, size_t* received);
    nhal_status (*shutdown_send)(nhal_tcp_socket* s);
    /* events: NHAL_TCP_READABLE (beim Server: Verbindung wartet) und/oder
     * NHAL_TCP_WRITABLE. NHAL_OK = bereit, *ready sagt was; NHAL_ERR_BUSY = Zeit um. */
    nhal_status (*wait)(nhal_tcp_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready);
    nhal_status (*local_address)(nhal_tcp_socket* s, nhal_net_address* out);
    nhal_status (*peer_address)(nhal_tcp_socket* s, nhal_net_address* out);
    nhal_status (*set_nodelay)(nhal_tcp_socket* s, bool on);
    void (*close)(nhal_tcp_socket* s);
} nhal_net_socket_tcp_v1;

static inline const nhal_net_socket_tcp_v1* nhal_get_net_socket_tcp_v1(const nhal_context* ctx) {
    return (const nhal_net_socket_tcp_v1*)nhal_get(ctx, NHAL_FEATURE_NET_SOCKET_TCP, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_SOCKET_TCP_H */
