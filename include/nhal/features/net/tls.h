/*
 * net.tls, Version 1: TLS über TCP für beliebige Protokolle – als Client und
 * (neu, hinten angehängt) als Server.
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
 * Server (listen, accept, listener_wait, listener_address, listener_close):
 *   - listen() öffnet einen TCP-Port wie net.socket_tcp (Port 0 = vom System
 *     gewählt, listener_address() verrät ihn; belegter Port = NHAL_ERR_BUSY)
 *     und lädt Zertifikat und Schlüssel aus PEM-Dateien:
 *       cert_file: eigenes Zertifikat, danach optional Zwischenzertifikate.
 *       key_file:  privater Schlüssel, unverschlüsselt – „PRIVATE KEY“
 *                  (PKCS#8), „RSA PRIVATE KEY“ oder „EC PRIVATE KEY“
 *                  (P-256, P-384).
 *     Passen Schlüssel und Zertifikat nicht zusammen, liefert listen()
 *     NHAL_ERR_INVALID_ARGUMENT; fehlt eine Datei, NHAL_ERR_NOT_FOUND.
 *   - accept() liefert eine wartende Verbindung oder NHAL_ERR_BUSY. Der
 *     Handshake läuft danach nicht blockierend wie beim Client in state(),
 *     send(), recv() und wait(); dieselben Rückgaben (NHAL_ERR_IO = Handshake
 *     gescheitert). Client-Zertifikate werden nicht verlangt.
 *   - listener_wait() wartet mit Zeitlimit, bis eine Verbindung wartet
 *     (NHAL_OK) oder die Zeit um ist (NHAL_ERR_BUSY).
 *   - Verbindungen dürfen den Listener überleben.
 *   - nhal_net_tls_has_server() sagt, ob die Tabelle den Server-Teil hat.
 *
 * Plattformabhängig:
 *   - Server: macOS mit SecureTransport (TLS 1.2), Linux mit OpenSSL 3
 *     (TLS 1.2/1.3), Windows mit SChannel (TLS 1.3 wie beim Client). Unter
 *     Windows legt listen() den Schlüssel für die Dauer des Listeners unter
 *     einem eigenen Namen im Schlüsselspeicher des Nutzers ab (SChannel
 *     verlangt das) und löscht ihn in listener_close() wieder.
 *   - macOS: SecureTransport (TLS 1.2), Linux: OpenSSL 3, zur Laufzeit
 *     geladen (fehlt es, liefert connect() NHAL_ERR_UNAVAILABLE), Windows:
 *     SChannel.
 *   - Web: abgelehnt (keine rohen Sockets; net.websocket nimmt wss://).
 */
#ifndef NHAL_FEATURES_NET_TLS_H
#define NHAL_FEATURES_NET_TLS_H

#include "nhal/features/net/address.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_tls_stream nhal_tls_stream;
typedef struct nhal_tls_listener nhal_tls_listener;

enum { NHAL_TLS_READABLE = 1u << 0, NHAL_TLS_WRITABLE = 1u << 1 };

typedef struct nhal_tls_options {
    uint32_t struct_size;
    const char* ca_file;     /* NULL = nur die Wurzeln des Systems */
    const char* server_name; /* NULL = host */
} nhal_tls_options;

typedef struct nhal_tls_server_options {
    uint32_t struct_size;
    const char* cert_file; /* PEM: Zertifikat, danach optional Zwischenzertifikate */
    const char* key_file;  /* PEM: privater Schlüssel, unverschlüsselt */
} nhal_tls_server_options;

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
    /* ── Server (neu, hinten angehängt; siehe nhal_net_tls_has_server) ── */
    /* backlog 0 = Systemstandard. */
    nhal_status (*listen)(const nhal_net_address* bind, uint32_t backlog, const nhal_tls_server_options* options,
                          nhal_tls_listener** out);
    /* NHAL_ERR_BUSY = gerade niemand wartet. peer darf NULL sein. */
    nhal_status (*accept)(nhal_tls_listener* l, nhal_tls_stream** connection, nhal_net_address* peer);
    nhal_status (*listener_wait)(nhal_tls_listener* l, uint64_t timeout_ns);
    nhal_status (*listener_address)(nhal_tls_listener* l, nhal_net_address* out);
    void (*listener_close)(nhal_tls_listener* l);
} nhal_net_tls_v1;

static inline bool nhal_net_tls_has_server(const nhal_net_tls_v1* t) {
    return t && t->struct_size >= offsetof(nhal_net_tls_v1, listener_close) + sizeof t->listener_close && t->listener_close;
}

static inline const nhal_net_tls_v1* nhal_get_net_tls_v1(const nhal_context* ctx) {
    return (const nhal_net_tls_v1*)nhal_get(ctx, NHAL_FEATURE_NET_TLS, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_TLS_H */
