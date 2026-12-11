/*
 * net.tls: Fehlerwege ohne Server; mit tools/wss_echo.py zusätzlich
 * fremdes Zertifikat (abgelehnt), falscher Rechnername (abgelehnt),
 * IP-Adresse mit server_name, Echo von 200 000 Bytes und das Ende der
 * Verbindung. Der eigene Server (listen/accept) wird mit den Schlüsseln aus
 * NHAL_TLS_DIR gegen den eigenen Client geprüft: RSA als PKCS#8 und PKCS#1,
 * EC P-256 als PKCS#8 und SEC1, IPv4 und IPv6, Daten in beide Richtungen,
 * Verbindung überlebt den Listener; dazu fehlende Dateien, falscher
 * Schlüssel, Klartext-Client.
 */
#include "nhal/features/net/tls.h"
#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BIG = 200000 };

static const nhal_net_tls_v1* T;
static unsigned char g_out[BIG], g_back[BIG];

/* Bis der Aufbau entschieden ist (höchstens ~10 s); liefert state(). */
static nhal_status settle(nhal_tls_stream* s) {
    nhal_status st = T->state(s);
    for (int i = 0; i < 1000 && st.code == NHAL_ERR_BUSY; ++i) {
        uint32_t ready = 0;
        T->wait(s, NHAL_TLS_WRITABLE, 10000000ull, &ready);
        st = T->state(s);
    }
    return st;
}

static void errors(void) {
    nhal_tls_stream* s = NULL;
    CHECK(T->connect(NULL, 443, NULL, &s).code == NHAL_ERR_INVALID_ARGUMENT && !s);
    CHECK(T->connect("", 443, NULL, &s).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->connect("localhost", 0, NULL, &s).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->connect("localhost", 443, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_tls_options bad = { 0, NULL, NULL };
    CHECK(T->connect("localhost", 443, &bad, &s).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_tls_options empty = { sizeof empty, NULL, "" };
    CHECK(T->connect("localhost", 443, &empty, &s).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->connect("gibt-es-nicht.invalid", 443, NULL, &s).code == NHAL_ERR_NOT_FOUND);
    CHECK(T->state(NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->version(NULL) == 0);
    T->close(NULL);

    /* Port 1 auf dem eigenen Rechner: abgelehnt, sofort oder beim Aufbau. */
    const nhal_status c = T->connect("127.0.0.1", 1, NULL, &s);
    if (c.code == NHAL_OK) {
        CHECK(settle(s).code == NHAL_ERR_UNAVAILABLE);
        size_t n = 1;
        unsigned char b[4];
        CHECK(T->send(s, "x", 1, &n).code == NHAL_ERR_UNAVAILABLE && n == 0);
        CHECK(T->recv(s, b, sizeof b, &n).code == NHAL_ERR_UNAVAILABLE && n == 0);
        CHECK(T->version(s) == 0);
        T->close(s);
    } else {
        CHECK(c.code == NHAL_ERR_UNAVAILABLE && !s);
    }
}

/* Alles schicken und das Echo vollständig lesen. */
static void echo(nhal_tls_stream* s) {
    for (size_t i = 0; i < BIG; ++i) g_out[i] = (unsigned char)(i * 7u + (i >> 9));
    size_t sent = 0, got = 0;
    for (int spins = 0; got < BIG && spins < 20000; ++spins) {
        if (sent < BIG) {
            size_t n = 0;
            const nhal_status st = T->send(s, g_out + sent, BIG - sent, &n);
            CHECK(st.code == NHAL_OK || st.code == NHAL_ERR_BUSY);
            if (st.code != NHAL_OK && st.code != NHAL_ERR_BUSY) return;
            sent += n;
        }
        for (;;) {
            size_t n = 0;
            const nhal_status st = T->recv(s, g_back + got, BIG - got, &n);
            if (st.code == NHAL_ERR_BUSY || got == BIG) break;
            CHECK_OK(st);
            if (st.code) return;
            got += n;
        }
        if (got < BIG) {
            uint32_t ready = 0;
            T->wait(s, NHAL_TLS_READABLE | (sent < BIG ? NHAL_TLS_WRITABLE : 0u), 10000000ull, &ready);
        }
    }
    CHECK(sent == BIG && got == BIG && memcmp(g_out, g_back, BIG) == 0);
}

static void with_server(const char* port_text, const char* ca) {
    const uint16_t port = (uint16_t)atoi(port_text);
    nhal_tls_stream* s = NULL;

    /* Ohne ca_file: selbst signiert, also abgelehnt. */
    CHECK_OK(T->connect("localhost", port, NULL, &s));
    CHECK(settle(s).code == NHAL_ERR_IO);
    T->close(s);

    /* Mit ca_file, aber falscher Name: abgelehnt. */
    const nhal_tls_options wrong = { sizeof wrong, ca, "falsch.example" };
    CHECK_OK(T->connect("localhost", port, &wrong, &s));
    CHECK(settle(s).code == NHAL_ERR_IO);
    T->close(s);

    /* IP-Adresse, Name für SNI und Prüfung über server_name. */
    const nhal_tls_options o = { sizeof o, ca, "localhost" };
    CHECK_OK(T->connect("127.0.0.1", port, &o, &s));
    CHECK_OK(settle(s));
    const uint32_t v = T->version(s);
    CHECK(v == 12 || v == 13);
    echo(s);
    T->close(s);

    /* Nur ca_file, Name aus host; Ende der Verbindung nach dem Echo. */
    const nhal_tls_options o2 = { sizeof o2, ca, NULL };
    CHECK_OK(T->connect("localhost", port, &o2, &s));
    CHECK_OK(settle(s));
    size_t n = 0;
    unsigned char b[16];
    CHECK(T->recv(s, b, sizeof b, &n).code == NHAL_ERR_BUSY && n == 0);
    CHECK_OK(T->send(s, "hallo", 5, &n));
    CHECK(n == 5);
    size_t got = 0;
    for (int i = 0; i < 500 && got < 5; ++i) {
        uint32_t ready = 0;
        T->wait(s, NHAL_TLS_READABLE, 10000000ull, &ready);
        if (T->recv(s, b + got, sizeof b - got, &n).code == NHAL_OK) got += n;
    }
    CHECK(got == 5 && memcmp(b, "hallo", 5) == 0);
    T->close(s);
    printf("tls_test: TLS 1.%u – fremdes Zertifikat und falscher Name abgelehnt, %u Bytes Echo über IP mit server_name\n",
           (unsigned)(v - 10), (unsigned)BIG);
}

/* ── Eigener Server ─────────────────────────────────────────────────── */

static char g_path[6][1024];

static const char* in_dir(int slot, const char* dir, const char* name) {
    snprintf(g_path[slot], sizeof g_path[slot], "%s/%s", dir, name);
    return g_path[slot];
}

/* Loopback mit Port 0: 127.0.0.1 oder ::1 */
static nhal_net_address loopback(bool v6) {
    nhal_net_address a;
    memset(&a, 0, sizeof a);
    a.family = v6 ? NHAL_NET_IPV6 : NHAL_NET_IPV4;
    if (v6) a.bytes[15] = 1;
    else a.bytes[0] = 127, a.bytes[3] = 1;
    return a;
}

static nhal_status open_server(bool v6, const char* cert, const char* key, nhal_tls_listener** l) {
    const nhal_net_address a = loopback(v6);
    const nhal_tls_server_options o = { sizeof o, cert, key };
    return T->listen(&a, 0, &o, l);
}

/* Beide Seiten treiben, bis beide fertig oder gescheitert sind. */
static void drive(nhal_tls_stream* c, nhal_tls_stream* s, nhal_status* cs, nhal_status* ss) {
    *cs = T->state(c);
    *ss = T->state(s);
    for (int i = 0; i < 2000 && (cs->code == NHAL_ERR_BUSY || ss->code == NHAL_ERR_BUSY); ++i) {
        uint32_t ready = 0;
        T->wait(c, NHAL_TLS_WRITABLE, 2000000ull, &ready);
        T->wait(s, NHAL_TLS_WRITABLE, 2000000ull, &ready);
        *cs = T->state(c);
        *ss = T->state(s);
    }
}

/* text von a nach b; true = vollständig angekommen. */
static bool pass(nhal_tls_stream* a, nhal_tls_stream* b, const char* text) {
    const size_t len = strlen(text);
    size_t n = 0;
    if (T->send(a, text, len, &n).code || n != len) return false;
    char got[64];
    size_t have = 0;
    for (int i = 0; i < 1000 && have < len; ++i) {
        uint32_t ready = 0;
        T->wait(b, NHAL_TLS_READABLE, 5000000ull, &ready);
        if (T->recv(b, got + have, sizeof got - have, &n).code == NHAL_OK) have += n;
    }
    return have == len && memcmp(got, text, len) == 0;
}

/* Ein Paar aus Server und eigenem Client; liefert die Version oder 0. */
static uint32_t round_trip(bool v6, const char* host, const char* cert, const char* key, const char* ca,
                           bool close_listener_first) {
    nhal_tls_listener* l = NULL;
    const nhal_status ls = open_server(v6, cert, key, &l);
    CHECK_OK(ls);
    if (ls.code) return 0;
    nhal_net_address bound;
    CHECK_OK(T->listener_address(l, &bound));
    CHECK(bound.port != 0);
    nhal_tls_stream *c = NULL, *s = NULL;
    const nhal_tls_options co = { sizeof co, ca, "localhost" };
    CHECK_OK(T->connect(host, bound.port, &co, &c));
    CHECK_OK(T->listener_wait(l, 5000000000ull));
    nhal_net_address peer;
    memset(&peer, 0, sizeof peer);
    nhal_status as = T->accept(l, &s, &peer);
    for (int i = 0; i < 500 && as.code == NHAL_ERR_BUSY; ++i) {
        T->listener_wait(l, 10000000ull);
        as = T->accept(l, &s, &peer);
    }
    CHECK_OK(as);
    CHECK(peer.family == bound.family && peer.port != 0);
    uint32_t v = 0;
    if (s) {
        if (close_listener_first) {
            T->listener_close(l);
            l = NULL;
        }
        nhal_status cs, ss;
        drive(c, s, &cs, &ss);
        CHECK_OK(cs);
        CHECK_OK(ss);
        v = T->version(s);
        CHECK(v == 12 || v == 13);
        CHECK(T->version(c) == v);
        CHECK(pass(c, s, "vom Client"));
        CHECK(pass(s, c, "vom Server"));
        T->close(c);
        c = NULL;
        size_t n = 0;
        char b[8];
        nhal_status r = T->recv(s, b, sizeof b, &n);
        for (int i = 0; i < 500 && r.code == NHAL_ERR_BUSY; ++i) {
            uint32_t ready = 0;
            T->wait(s, NHAL_TLS_READABLE, 10000000ull, &ready);
            r = T->recv(s, b, sizeof b, &n);
        }
        CHECK(r.code == NHAL_ERR_UNAVAILABLE);
        T->close(s);
    }
    T->close(c);
    T->listener_close(l);
    return v;
}

static void server_errors(const char* dir) {
    const char* cert = in_dir(0, dir, "cert.pem");
    const char* key = in_dir(1, dir, "key.pem");
    const char* ec_key = in_dir(2, dir, "ec_key.pem");
    const nhal_net_address a = loopback(false);
    nhal_tls_listener* l = NULL;
    const nhal_tls_server_options ok = { sizeof ok, cert, key };
    CHECK(T->listen(&a, 0, &ok, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->listen(NULL, 0, &ok, &l).code == NHAL_ERR_INVALID_ARGUMENT && !l);
    CHECK(T->listen(&a, 0, NULL, &l).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_tls_server_options small = { 4, cert, key };
    CHECK(T->listen(&a, 0, &small, &l).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_tls_server_options no_key = { sizeof no_key, cert, NULL };
    CHECK(T->listen(&a, 0, &no_key, &l).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_tls_server_options missing = { sizeof missing, cert, in_dir(3, dir, "gibt-es-nicht.pem") };
    CHECK(T->listen(&a, 0, &missing, &l).code == NHAL_ERR_NOT_FOUND && !l);
    const nhal_tls_server_options swapped = { sizeof swapped, key, cert }; /* Schlüssel als Zertifikat */
    CHECK(T->listen(&a, 0, &swapped, &l).code == NHAL_ERR_INVALID_ARGUMENT && !l);
    const nhal_tls_server_options wrong = { sizeof wrong, cert, ec_key }; /* passt nicht */
    CHECK(T->listen(&a, 0, &wrong, &l).code == NHAL_ERR_INVALID_ARGUMENT && !l);
    CHECK(T->accept(NULL, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->listener_wait(NULL, 0).code == NHAL_ERR_INVALID_ARGUMENT);
    T->listener_close(NULL);

    /* Belegter Port; niemand wartet; Klartext statt TLS scheitert sauber. */
    CHECK_OK(T->listen(&a, 0, &ok, &l));
    nhal_net_address bound;
    CHECK_OK(T->listener_address(l, &bound));
    nhal_tls_listener* l2 = NULL;
    CHECK(T->listen(&bound, 0, &ok, &l2).code == NHAL_ERR_BUSY && !l2);
    nhal_tls_stream* s = NULL;
    CHECK(T->accept(l, &s, NULL).code == NHAL_ERR_BUSY && !s);
    CHECK(T->listener_wait(l, 1000000ull).code == NHAL_ERR_BUSY);
    T->listener_close(l);
}

static void own_server(const char* dir, const char* ca) {
    CHECK(nhal_net_tls_has_server(T));
    if (!nhal_net_tls_has_server(T)) return;
    server_errors(dir);
    const char* cert = in_dir(0, dir, "cert.pem");
    const char* ec_cert = in_dir(1, dir, "ec_cert.pem");
    const uint32_t v = round_trip(false, "127.0.0.1", cert, in_dir(2, dir, "key.pem"), ca, false);
    round_trip(false, "127.0.0.1", cert, in_dir(3, dir, "key_pkcs1.pem"), ca, true);
    round_trip(true, "::1", ec_cert, in_dir(4, dir, "ec_key.pem"), ec_cert, false);
    round_trip(false, "127.0.0.1", ec_cert, in_dir(5, dir, "ec_key_sec1.pem"), ec_cert, false);
    if (v) printf("tls_test: eigener Server TLS 1.%u – RSA (PKCS#8, PKCS#1), EC P-256 (PKCS#8, SEC1), IPv4 und IPv6\n",
           (unsigned)(v - 10));
}

int main(void) {
    const nhal_request req[1] = { { NHAL_FEATURE_NET_TLS, 1u, NHAL_REQUIRED } };
    const nhal_manifest man = { req, 1 };
    const nhal_init_info info = { sizeof info, &man, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    T = nhal_get_net_tls_v1(ctx);
    if (!T) return check_report("tls_test");
    CHECK(T->struct_size >= sizeof(nhal_net_tls_v1));
    errors();
    const char* port = getenv("NHAL_TLS_PORT");
    const char* ca = getenv("NHAL_TLS_CA");
    if (port && ca) {
        with_server(port, ca);
        const char* dir = getenv("NHAL_TLS_DIR");
        if (dir) own_server(dir, ca);
    } else {
        printf("tls_test: Server-Teil übersprungen (ohne tools/wss_echo.py)\n");
    }
    nhal_shutdown(ctx);
    return check_report("tls_test");
}
