/*
 * net.tls, Version 1: TLS-Client über TCP für beliebige Protokolle.
 *
 * Semantik (gleich auf allen Plattformen, wie net.socket_tcp):
 *   - Alles ist nicht blockierend – bis auf die Namensauflösung in connect()
 *     (getaddrinfo; für Spiele lieber net.resolve vorher und die Adresse als
 *     Text übergeben).
 *   - connect() kehrt sofort zurück; TCP-Aufbau und Handshake laufen in den
 *     folgenden Aufrufen von state(), send(), recv() und wait() weiter.
 *     state(): NHAL_OK = bereit, NHAL_ERR_BUSY = noch im Aufbau,
 *     NHAL_ERR_UNAVAILABLE = nicht erreichbar oder Verbindung weg,
 *     NHAL_ERR_IO = Handshake gescheitert (Zertifikat oder Rechnername
 *     passen nicht, kein gemeinsames Protokoll).
 *   - Geprüft werden immer Kette und Rechnername; einen Schalter zum
 *     Abschalten gibt es nicht. ca_file (PEM) fügt eigene Wurzeln hinzu,
 *     etwa für selbst signierte Testserver.
 *   - server_name ersetzt den Namen für SNI und Prüfung – nötig, wenn host
 *     eine IP-Adresse ist, das Zertifikat aber auf einen Namen lautet.
 *   - send() schreibt so viel, wie gerade passt (*sent, 0 = später); recv()
 *     liest, was entschlüsselt vorliegt (*received). Vor dem Ende des
 *     Handshakes liefern beide NHAL_ERR_BUSY. Hat die Gegenstelle beendet
 *     und ist nichts mehr da, liefert recv() NHAL_ERR_UNAVAILABLE.
 *   - wait() treibt den Handshake weiter und meldet NHAL_TLS_READABLE auch
 *     dann, wenn die TLS-Bibliothek schon Klartext gepuffert hat, der Socket
 *     selbst aber nichts mehr meldet.
 *   - version() sagt nach dem Handshake 12 (TLS 1.2) oder 13 (TLS 1.3).
 *     Mindestens TLS 1.2; Windows spricht TLS 1.3 ab Windows 11 bzw.
 *     Server 2022, sonst 1.2.
 *   - Eine Verbindung darf nicht gleichzeitig aus mehreren Threads benutzt
 *     werden. Kein SIGPIPE.
 *
 * Plattformabhängig:
 *   - macOS: SecureTransport (TLS 1.2), Linux: OpenSSL 3, zur Laufzeit
 *     geladen (fehlt es, liefert connect() NHAL_ERR_UNAVAILABLE), Windows:
 *     SChannel.
 *   - Web: abgelehnt (keine rohen Sockets; net.websocket nimmt wss://).
 */
#ifndef NHAL_FEATURES_NET_TLS_H
#define NHAL_FEATURES_NET_TLS_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_tls_stream nhal_tls_stream;

enum { NHAL_TLS_READABLE = 1u << 0, NHAL_TLS_WRITABLE = 1u << 1 };

typedef struct nhal_tls_options {
    uint32_t struct_size;
    const char* ca_file;     /* NULL = nur die Wurzeln des Systems */
    const char* server_name; /* NULL = host */
} nhal_tls_options;

typedef struct nhal_net_tls_v1 {
    uint32_t struct_size;
    /* host: Name, IPv4 oder IPv6 (ohne Klammern). options darf NULL sein. */
    nhal_status (*connect)(const char* host, uint16_t port, const nhal_tls_options* options, nhal_tls_stream** out);
    nhal_status (*state)(nhal_tls_stream* s);
    nhal_status (*send)(nhal_tls_stream* s, const void* data, size_t size, size_t* sent);
    nhal_status (*recv)(nhal_tls_stream* s, void* buffer, size_t capacity, size_t* received);
    /* NHAL_OK = bereit (*ready sagt was) oder Zustand geändert; NHAL_ERR_BUSY = Zeit um. */
    nhal_status (*wait)(nhal_tls_stream* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready);
    uint32_t (*version)(nhal_tls_stream* s);
    void (*close)(nhal_tls_stream* s);
} nhal_net_tls_v1;

static inline const nhal_net_tls_v1* nhal_get_net_tls_v1(const nhal_context* ctx) {
    return (const nhal_net_tls_v1*)nhal_get(ctx, NHAL_FEATURE_NET_TLS, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_TLS_H */
