/*
 * net.tls: Fehlerwege ohne Server; mit tools/wss_echo.py zusätzlich
 * fremdes Zertifikat (abgelehnt), falscher Rechnername (abgelehnt),
 * IP-Adresse mit server_name, Echo von 200 000 Bytes und das Ende der
 * Verbindung.
 */
#include "nhal/features/net/tls.h"
#include "check.h"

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
    } else {
        printf("tls_test: Server-Teil übersprungen (ohne tools/wss_echo.py)\n");
    }
    nhal_shutdown(ctx);
    return check_report("tls_test");
}
