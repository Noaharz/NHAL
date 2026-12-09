/*
 * net.socket_tcp über Loopback (IPv4 und IPv6): Aufbau ohne Blockieren,
 * Daten in beide Richtungen, größere Mengen in Teilen, halbes Schließen,
 * abgelehnte Verbindung und belegter Port.
 */
#include "nhal/features/net/socket_tcp.h"
#include "check.h"

#include <string.h>

static const nhal_net_socket_tcp_v1* T;

#define SECOND 2000000000ull

/* Liest genau n Bytes (mit wait), false bei Fehler oder Ende. */
static bool read_exact_within(nhal_tcp_socket* s, uint8_t* buf, size_t n, uint64_t limit_ns) {
    size_t have = 0;
    while (have < n) {
        size_t got = 0;
        const nhal_status st = T->recv(s, buf + have, n - have, &got);
        if (st.code == NHAL_ERR_BUSY) {
            uint32_t ready = 0;
            if (T->wait(s, NHAL_TCP_READABLE, limit_ns, &ready).code) return false;
            continue;
        }
        if (st.code) return false;
        have += got;
    }
    return true;
}

static bool read_exact(nhal_tcp_socket* s, uint8_t* buf, size_t n) { return read_exact_within(s, buf, n, SECOND); }

static bool write_all(nhal_tcp_socket* s, const uint8_t* data, size_t n, nhal_tcp_socket* drain, uint8_t* sink,
                      size_t* drained) {
    size_t done = 0;
    while (done < n) {
        size_t sent = 0;
        const nhal_status st = T->send(s, data + done, n - done, &sent);
        if (st.code == NHAL_ERR_BUSY) {
            /* Gegenstelle leert ihren Puffer, sonst stünden beide. */
            size_t got = 0;
            if (T->recv(drain, sink + *drained, 65536, &got).code == NHAL_OK) *drained += got;
            continue;
        }
        if (st.code) return false;
        done += sent;
    }
    return true;
}

static void roundtrip(const char* bind_text) {
    nhal_net_address bind;
    CHECK_OK(T->parse_address(bind_text, &bind));
    nhal_tcp_socket* srv = NULL;
    nhal_status s = T->listen(&bind, 0, &srv);
    if (bind.family == NHAL_NET_IPV6 && !nhal_ok(s)) {
        printf("tcp_test: %s übersprungen (%s)\n", bind_text, s.reason);
        return;
    }
    CHECK_OK(s);
    if (!srv) return;
    nhal_net_address at;
    CHECK_OK(T->local_address(srv, &at));
    CHECK(at.port != 0);

    nhal_tcp_socket* busy = NULL;
    CHECK(T->listen(&at, 0, &busy).code == NHAL_ERR_BUSY && !busy); /* Port belegt */
    nhal_tcp_socket* none = NULL;
    CHECK(T->accept(srv, &none, NULL).code == NHAL_ERR_BUSY && !none);

    nhal_tcp_socket* cli = NULL;
    CHECK_OK(T->connect(&at, &cli));
    if (!cli) {
        T->close(srv);
        return;
    }
    uint32_t ready = 0;
    CHECK_OK(T->wait(srv, NHAL_TCP_READABLE, SECOND, &ready));
    nhal_tcp_socket* con = NULL;
    nhal_net_address peer;
    CHECK_OK(T->accept(srv, &con, &peer));
    CHECK_OK(T->wait(cli, NHAL_TCP_WRITABLE, SECOND, &ready));
    CHECK_OK(T->connected(cli));
    CHECK_OK(T->set_nodelay(cli, true));
    nhal_net_address cli_addr;
    CHECK_OK(T->local_address(cli, &cli_addr));
    CHECK(con && peer.port == cli_addr.port && peer.family == bind.family);
    nhal_net_address cli_peer;
    CHECK_OK(T->peer_address(cli, &cli_peer));
    CHECK(cli_peer.port == at.port);
    if (!con) {
        T->close(cli);
        T->close(srv);
        return;
    }

    /* Kleine Nachricht hin und zurück. */
    size_t sent = 0;
    CHECK_OK(T->send(cli, "hallo", 5, &sent));
    CHECK(sent == 5);
    uint8_t buf[16];
    CHECK(read_exact(con, buf, 5) && memcmp(buf, "hallo", 5) == 0);
    CHECK_OK(T->send(con, "zurück", 7, &sent));
    CHECK(read_exact(cli, buf, 7) && memcmp(buf, "zurück", 7) == 0);
    size_t got = 0;
    CHECK(T->recv(cli, buf, sizeof buf, &got).code == NHAL_ERR_BUSY && got == 0);

    /* 4 MiB in Teilen: send() schreibt nur, was passt. Xernel: 32 KiB, weil
     * Apps dort wenig Speicher bekommen und send() auf die Bestätigung wartet
     * (der Empfangspuffer des Netz-Servers fasst 64 KiB). */
#if defined(NHAL_PLATFORM_XERNEL)
    enum { BIG = 32u << 10 };
#else
    enum { BIG = 4u << 20 };
#endif
    static uint8_t big[BIG], back[BIG];
    for (size_t i = 0; i < BIG; ++i) big[i] = (uint8_t)(i * 31u + 7u);
    size_t drained = 0;
    CHECK(write_all(cli, big, BIG, con, back, &drained));
    CHECK(drained <= BIG && read_exact(con, back + drained, BIG - drained));
    CHECK(memcmp(big, back, BIG) == 0);

    /* Halbes Schließen: Server liest das Ende, kann aber noch antworten. */
    CHECK_OK(T->shutdown_send(cli));
    CHECK_OK(T->wait(con, NHAL_TCP_READABLE, SECOND, &ready));
    CHECK(T->recv(con, buf, sizeof buf, &got).code == NHAL_ERR_UNAVAILABLE);
    CHECK_OK(T->send(con, "ende", 4, &sent));
    CHECK(read_exact(cli, buf, 4) && memcmp(buf, "ende", 4) == 0);
    T->close(con);
    CHECK_OK(T->wait(cli, NHAL_TCP_READABLE, SECOND, &ready));
    CHECK(T->recv(cli, buf, sizeof buf, &got).code == NHAL_ERR_UNAVAILABLE);
    T->close(cli);
    T->close(srv);

    /* Niemand lauscht mehr: Aufbau scheitert (sofort oder später). */
    nhal_tcp_socket* refused = NULL;
    s = T->connect(&at, &refused);
    if (s.code == NHAL_OK) {
        /* Windows wiederholt den Aufbau auch über Loopback einige Male (rund 2 s). */
        for (int i = 0; i < 10 && T->connected(refused).code == NHAL_ERR_BUSY; ++i)
            T->wait(refused, NHAL_TCP_WRITABLE, SECOND, &ready);
        CHECK(T->connected(refused).code == NHAL_ERR_UNAVAILABLE);
        T->close(refused);
    } else {
        CHECK(s.code == NHAL_ERR_UNAVAILABLE);
    }

    /* Port ist sofort wieder nutzbar (TIME_WAIT). */
    nhal_tcp_socket* again = NULL;
    CHECK_OK(T->listen(&at, 0, &again));
    T->close(again);
    printf("tcp_test: %s geprüft\n", bind_text);
}

#if defined(NHAL_PLATFORM_XERNEL)
/* Xernel: QEMU stellt unter 10.0.2.100:9 einen Echo-Server bereit (über die Leitung). */
static void xernel_echo(void) {
    nhal_net_address echo;
    CHECK_OK(T->parse_address("10.0.2.100:9", &echo));
    char text[32];
    CHECK(T->format_address(&echo, text, sizeof text) > 0 && strcmp(text, "10.0.2.100:9") == 0);
    nhal_tcp_socket* c = NULL;
    const nhal_status s = T->connect(&echo, &c);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("tcp_test: kein Netz in dieser Umgebung – %s\n", s.reason);
        return;
    }
    CHECK_OK(s);
    if (!c) return;
    CHECK_OK(T->connected(c));
    uint8_t buf[64];
    size_t n = 0;
    CHECK(T->recv(c, buf, sizeof buf, &n).code == NHAL_ERR_BUSY && n == 0); /* noch nichts da */
    enum { BIG = 20000 };
    static uint8_t out[BIG], in[BIG];
    for (int i = 0; i < BIG; ++i) out[i] = (uint8_t)(i * 7 + 3);
    size_t sent = 0;
    CHECK_OK(T->send(c, out, BIG, &sent));
    CHECK(sent == BIG);
    /* Über die Leitung pausiert Xernel 0.50 teils mehrere Sekunden (Neuübertragung);
     * gemessen wird hier NHAL, nicht der Durchsatz von Xernel. */
    CHECK(read_exact_within(c, in, BIG, 30 * SECOND) && memcmp(in, out, BIG) == 0);
    nhal_net_address peer;
    CHECK_OK(T->peer_address(c, &peer));
    CHECK(peer.port == 9 && peer.bytes[3] == 100);
    T->close(c);
    printf("tcp_test: Echo über Xernels Netz-Server (20000 Bytes) geprüft\n");
}
#endif

int main(void) {
    const nhal_request req = { NHAL_FEATURE_NET_SOCKET_TCP, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    T = nhal_get_net_socket_tcp_v1(ctx);
    if (!T) return check_report("tcp_test");
    nhal_net_address a;
    CHECK(T->parse_address("1.2.3.4", &a).code == NHAL_ERR_INVALID_ARGUMENT);
    nhal_tcp_socket* bad = NULL;
    CHECK(T->connect(NULL, &bad).code == NHAL_ERR_INVALID_ARGUMENT && !bad);
#if defined(NHAL_PLATFORM_XERNEL)
    xernel_echo();
#endif
    roundtrip("127.0.0.1:0");
    roundtrip("[::1]:0");
    nhal_shutdown(ctx);
    return check_report("tcp_test");
}
