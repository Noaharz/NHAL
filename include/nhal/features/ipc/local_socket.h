/*
 * ipc.local_socket, Version 1: Verbindungen zwischen Prozessen auf demselben
 * Rechner (z. B. Spiel ↔ Editor, Launcher ↔ Spiel).
 *
 * Ein Server lauscht unter einem Namen; Clients verbinden sich mit diesem
 * Namen. Die Verbindung ist ein Bytestrom in beide Richtungen (keine
 * Nachrichtengrenzen – Längen o. ä. legt die App selbst fest).
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Namen: 1–64 Zeichen aus A–Z, a–z, 0–9, '.', '_', '-'. Sie gelten pro
 *     Nutzer; andere Nutzer sehen sie nicht.
 *   - Alles ist nicht blockierend: accept/send/recv liefern NHAL_ERR_BUSY,
 *     wenn gerade nichts geht. wait() wartet mit Zeitlimit darauf.
 *   - send() schreibt so viel, wie gerade passt (*sent); recv() liest, was da
 *     ist (*received). Hat die Gegenstelle geschlossen und ist nichts mehr da,
 *     liefert recv() NHAL_ERR_UNAVAILABLE. Schreiben auf eine geschlossene
 *     Verbindung beendet den Prozess nie (kein SIGPIPE), sondern liefert
 *     NHAL_ERR_UNAVAILABLE.
 *   - listen() mit einem Namen, unter dem schon ein Server lauscht, liefert
 *     NHAL_ERR_BUSY; ein verwaister Name (Prozess abgestürzt) wird übernommen.
 *
 * Plattformabhängig:
 *   - macOS/Linux: Unix-Domain-Socket in $TMPDIR (macOS) bzw.
 *     $XDG_RUNTIME_DIR (Linux), sonst /tmp; Rechte 0600. Daneben liegt eine
 *     Sperrdatei (<name>.sock.lock), die der Server hält, solange er lebt.
 *   - Web: abgelehnt, ein Browser kann keine lokalen Sockets öffnen.
 */
#ifndef NHAL_FEATURES_IPC_LOCAL_SOCKET_H
#define NHAL_FEATURES_IPC_LOCAL_SOCKET_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_ipc_socket nhal_ipc_socket;

enum { NHAL_IPC_READABLE = 1u << 0, NHAL_IPC_WRITABLE = 1u << 1 };

typedef struct nhal_ipc_local_socket_v1 {
    uint32_t struct_size;
    nhal_status (*listen)(const char* name, nhal_ipc_socket** server);
    /* NHAL_ERR_BUSY = gerade niemand wartet. */
    nhal_status (*accept)(nhal_ipc_socket* server, nhal_ipc_socket** connection);
    /* NHAL_ERR_NOT_FOUND = niemand lauscht unter dem Namen. */
    nhal_status (*connect)(const char* name, nhal_ipc_socket** connection);
    nhal_status (*send)(nhal_ipc_socket* s, const void* data, size_t size, size_t* sent);
    nhal_status (*recv)(nhal_ipc_socket* s, void* buffer, size_t capacity, size_t* received);
    /* events: NHAL_IPC_READABLE (beim Server: Verbindung wartet) und/oder
     * NHAL_IPC_WRITABLE. NHAL_OK = bereit, *ready sagt was; NHAL_ERR_BUSY = Zeit um. */
    nhal_status (*wait)(nhal_ipc_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready);
    void (*close)(nhal_ipc_socket* s); /* beim Server wird der Name frei */
} nhal_ipc_local_socket_v1;

static inline const nhal_ipc_local_socket_v1* nhal_get_ipc_local_socket_v1(const nhal_context* ctx) {
    return (const nhal_ipc_local_socket_v1*)nhal_get(ctx, NHAL_FEATURE_IPC_LOCAL_SOCKET, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_IPC_LOCAL_SOCKET_H */
