/*
 * net.websocket, Version 1: WebSocket-Client (RFC 6455), nicht blockierend.
 *
 * Ablauf:
 *   connect("ws://host:port/pfad", &ws)   // kehrt sofort zurück: CONNECTING
 *   state() == OPEN                        // nach dem Handshake
 *   send(ws, data, size, text)             // ganze Nachricht, Text als UTF-8
 *   recv(ws, buf, cap, &msg)               // ganze Nachricht oder BUSY
 *   close(ws, 1000, "tschüss")             // CLOSING, dann CLOSED
 *   destroy(ws)
 * wait() wartet bis zu timeout_ms, dass sich etwas tut (Nachricht da,
 * Zustand geändert).
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Nachrichten kommen ganz; Fragmente setzt NHAL zusammen. Passt eine
 *     Nachricht nicht in den Puffer, bekommt recv den Anfang, truncated =
 *     true und size = volle Größe; der Rest ist verloren.
 *   - Ping/Pong beantwortet NHAL selbst.
 *   - Endet die Verbindung ohne Close-Nachricht, ist close_code() 1006.
 *   - send in CONNECTING liefert NHAL_ERR_BUSY, nach dem Schließen
 *     NHAL_ERR_UNAVAILABLE.
 *
 * Plattformabhängig:
 *   - macOS, Linux, Windows: eigener Client über TCP; der Rechnername wird in
 *     connect() aufgelöst (das kann bei langsamem DNS kurz blockieren).
 *     wss:// über die TLS-Bibliothek des Systems: SecureTransport (macOS),
 *     OpenSSL 3 zur Laufzeit geladen (Linux; fehlt sie, UNAVAILABLE),
 *     SChannel (Windows). Geprüft werden Zertifikatskette und Rechnername.
 *   - Web: WebSocket des Browsers (ws:// und wss://); wait() blockiert nicht.
 */
#ifndef NHAL_FEATURES_NET_WEBSOCKET_H
#define NHAL_FEATURES_NET_WEBSOCKET_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_ws nhal_ws;

typedef enum nhal_ws_state {
    NHAL_WS_CONNECTING = 0,
    NHAL_WS_OPEN,
    NHAL_WS_CLOSING,
    NHAL_WS_CLOSED
} nhal_ws_state;

typedef struct nhal_ws_message {
    size_t size;    /* volle Größe der Nachricht */
    bool text;      /* Text (UTF-8) oder binär */
    bool truncated; /* nur der Anfang passte in den Puffer */
} nhal_ws_message;

#define NHAL_WS_MAX_MESSAGE (16u << 20) /* größere Nachrichten beenden die Verbindung (1009) */

typedef struct nhal_ws_options {
    /* PEM-Datei mit zusätzlich vertrauenswürdigen Zertifikaten (z. B. eigener
     * Testserver); NULL = nur die des Systems. Im Web nicht möglich. */
    const char* ca_file;
} nhal_ws_options;

typedef struct nhal_net_websocket_v1 {
    uint32_t struct_size;
    nhal_status (*connect)(const char* url, nhal_ws** out);
    nhal_ws_state (*state)(nhal_ws* ws);
    nhal_status (*send)(nhal_ws* ws, const void* data, size_t size, bool text);
    /* NHAL_ERR_BUSY = gerade keine Nachricht; NHAL_ERR_UNAVAILABLE = geschlossen und leer. */
    nhal_status (*recv)(nhal_ws* ws, void* buffer, size_t capacity, nhal_ws_message* out);
    /* NHAL_OK = etwas ist passiert, NHAL_ERR_BUSY = Zeit um. */
    nhal_status (*wait)(nhal_ws* ws, uint32_t timeout_ms);
    /* code 1000 = normal; reason höchstens 123 Bytes. */
    nhal_status (*close)(nhal_ws* ws, uint16_t code, const char* reason);
    /* Code aus der Close-Nachricht der Gegenstelle, 1006 ohne, 0 solange offen. */
    uint16_t (*close_code)(nhal_ws* ws);
    void (*destroy)(nhal_ws* ws);
    /* Wie connect, mit Optionen (options darf NULL sein). */
    nhal_status (*connect_ex)(const char* url, const nhal_ws_options* options, nhal_ws** out);
} nhal_net_websocket_v1;

static inline const nhal_net_websocket_v1* nhal_get_net_websocket_v1(const nhal_context* ctx) {
    return (const nhal_net_websocket_v1*)nhal_get(ctx, NHAL_FEATURE_NET_WEBSOCKET, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_WEBSOCKET_H */
