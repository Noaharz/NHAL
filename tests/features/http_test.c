/*
 * net.http: Der Test spielt selbst den Server (net.socket_tcp, mit
 * tools/wss_echo.py zusätzlich net.tls) und prüft Kopfzeilen, Inhalt mit
 * Content-Length, chunked (3 MiB, mit Gegendruck), bis zum Ende der
 * Verbindung, POST, HEAD, 404, Weiterleitungen mit und ohne Folgen, Frist
 * und Fehlerwege. Server und Client laufen abwechselnd im selben Thread.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep */
#endif

#include "nhal/features/net/http.h"
#include "nhal/features/net/socket_tcp.h"
#include "nhal/features/net/tls.h"
#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <unistd.h>
#endif

static const nhal_net_http_v1* H;
static const nhal_net_socket_tcp_v1* T;
static const nhal_net_tls_v1* S; /* optional */
static const uint64_t MS = 1000000ull;

enum { BIG = 3 * 1024 * 1024 };

/* ── Mini-Server ──────────────────────────────────────────────────────── */

typedef struct server {
    nhal_tcp_socket* listener;
    nhal_tls_listener* tls_listener[2];
    nhal_tcp_socket* tcp;
    nhal_tls_stream* ts;
    char req[16384];
    size_t req_len;
    bool responded;
    unsigned char* out;
    size_t out_len, out_off, out_cap;
    bool close_after;
    bool hold; /* nie antworten (für die Frist) */
    int served;
} server;

static void out_add(server* s, const void* p, size_t n) {
    if (s->out_len + n > s->out_cap) {
        size_t cap = s->out_cap ? s->out_cap : 65536;
        while (cap < s->out_len + n) cap *= 2;
        s->out = (unsigned char*)realloc(s->out, cap);
        s->out_cap = cap;
    }
    memcpy(s->out + s->out_len, p, n);
    s->out_len += n;
}

static void out_str(server* s, const char* t) { out_add(s, t, strlen(t)); }

static void conn_close(server* s) {
    if (s->tcp) T->close(s->tcp);
    if (s->ts) S->close(s->ts);
    s->tcp = NULL;
    s->ts = NULL;
    s->req_len = 0;
    s->responded = false;
    s->out_len = s->out_off = 0;
    s->hold = false;
}

static void respond(server* s) {
    char method[16] = { 0 }, path[256] = { 0 };
    sscanf(s->req, "%15s %255s", method, path);
    const bool head = !strcmp(method, "HEAD");
    s->close_after = true;
    ++s->served;
    if (!strcmp(path, "/hallo")) {
        out_str(s, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Test: a\r\nx-test: b\r\nContent-Length: 10\r\n\r\n");
        if (!head) out_str(s, "Hallo Welt");
    } else if (!strcmp(path, "/gross")) {
        out_str(s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
        static unsigned char chunk[65536];
        for (size_t off = 0; off < BIG; off += sizeof chunk) {
            for (size_t i = 0; i < sizeof chunk; ++i) chunk[i] = (unsigned char)((off + i) * 7u);
            char line[32];
            snprintf(line, sizeof line, "%zX;ext=1\r\n", sizeof chunk);
            out_str(s, line);
            out_add(s, chunk, sizeof chunk);
            out_str(s, "\r\n");
        }
        out_str(s, "0\r\nX-Ende: ja\r\n\r\n");
    } else if (!strcmp(path, "/ende")) {
        out_str(s, "HTTP/1.0 200 OK\r\n\r\nbis zum Ende");
    } else if (!strcmp(path, "/echo")) {
        const char* body = strstr(s->req, "\r\n\r\n");
        const char* cl = strstr(s->req, "Content-Length: ");
        char text[512];
        const int n = snprintf(text, sizeof text, "%s %s|%s", method, cl ? "mit Länge" : "ohne Länge", body ? body + 4 : "");
        char headb[128];
        snprintf(headb, sizeof headb, "HTTP/1.1 201 Created\r\nContent-Length: %d\r\n\r\n", n);
        out_str(s, headb);
        out_str(s, text);
    } else if (!strcmp(path, "/weiter")) {
        out_str(s, "HTTP/1.1 302 Found\r\nLocation: /hallo\r\nContent-Length: 0\r\n\r\n");
    } else if (!strcmp(path, "/a/weiter-rel")) {
        out_str(s, "HTTP/1.1 303 See Other\r\nLocation: ../echo\r\nContent-Length: 0\r\n\r\n");
    } else if (!strcmp(path, "/kreis")) {
        out_str(s, "HTTP/1.1 307 Temporary Redirect\r\nLocation: /kreis\r\nContent-Length: 0\r\n\r\n");
    } else if (!strcmp(path, "/still")) {
        s->hold = true;
    } else if (!strcmp(path, "/kaputt")) {
        out_str(s, "SMTP ready\r\n\r\n");
    } else {
        out_str(s, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
    }
}

static bool request_complete(server* s) {
    s->req[s->req_len] = '\0';
    const char* end = strstr(s->req, "\r\n\r\n");
    if (!end) return false;
    const char* cl = strstr(s->req, "Content-Length: ");
    size_t want = 0;
    if (cl && cl < end) want = (size_t)strtoul(cl + 16, NULL, 10);
    return s->req_len >= (size_t)(end + 4 - s->req) + want;
}

static void server_step(server* s) {
    if (!s->tcp && !s->ts) {
        if (s->listener) T->accept(s->listener, &s->tcp, NULL);
        for (int i = 0; i < 2 && !s->tcp && !s->ts; ++i) {
            if (s->tls_listener[i]) S->accept(s->tls_listener[i], &s->ts, NULL);
        }
        if (!s->tcp && !s->ts) return;
    }
    if (!s->responded) {
        size_t got = 0;
        const size_t room = sizeof s->req - 1 - s->req_len;
        const nhal_status st = s->tcp ? T->recv(s->tcp, s->req + s->req_len, room, &got) : S->recv(s->ts, s->req + s->req_len, room, &got);
        if (st.code == NHAL_OK) s->req_len += got;
        else if (st.code != NHAL_ERR_BUSY) {
            conn_close(s);
            return;
        }
        if (request_complete(s)) {
            respond(s);
            s->responded = true;
        }
    }
    if (s->hold) return;
    while (s->responded && s->out_off < s->out_len) {
        size_t sent = 0;
        const size_t n = s->out_len - s->out_off > 65536 ? 65536 : s->out_len - s->out_off;
        const nhal_status st = s->tcp ? T->send(s->tcp, s->out + s->out_off, n, &sent) : S->send(s->ts, s->out + s->out_off, n, &sent);
        if (st.code != NHAL_OK || sent == 0) break;
        s->out_off += sent;
    }
    if (s->responded && s->out_off == s->out_len && s->close_after) {
        if (s->tcp) T->shutdown_send(s->tcp);
        conn_close(s);
    }
}

/* ── Client ───────────────────────────────────────────────────────────── */

typedef struct result {
    nhal_status status; /* Fehler der Anfrage oder OK */
    uint32_t code;
    unsigned char* body;
    size_t size;
    char x_test[64];
    char location[128];
} result;

static result fetch(server* s, const char* method, const char* url, uint32_t flags, const char* body, uint64_t timeout_ns,
                    const char* ca) {
    result r;
    memset(&r, 0, sizeof r);
    r.body = (unsigned char*)malloc(BIG + 1024);
    const char* headers[] = { "X-Client: nhal-test", NULL };
    const nhal_http_desc d = { sizeof d, method, url, headers, body, body ? strlen(body) : 0, flags, ca, timeout_ns };
    nhal_http_request* q = NULL;
    r.status = H->start(&d, &q);
    if (!q) return r;
    for (int i = 0; i < 200000; ++i) {
        server_step(s);
        size_t got = 0;
        nhal_status st = H->read(q, r.body + r.size, (BIG + 1024) - r.size, &got);
        if (st.code == NHAL_OK && got) {
            r.size += got;
            continue;
        }
        if (st.code == NHAL_OK) { /* Ende des Inhalts */
            r.status = H->status(q, &r.code);
            break;
        }
        if (st.code == NHAL_ERR_BUSY) {
            uint32_t ready = 0;
            H->wait(q, NHAL_HTTP_BODY, 1 * MS, &ready);
            continue;
        }
        r.status = st;
        break;
    }
    if (nhal_ok(r.status)) {
        size_t len = 0;
        H->header(q, "x-TEST", r.x_test, sizeof r.x_test, &len);
        H->header(q, "location", r.location, sizeof r.location, &len);
    }
    H->close(q);
    if (s->hold) conn_close(s);
    return r;
}

static bool on_header(void* user, const char* name, const char* value) {
    (void)value;
    int* n = (int*)user;
    if (!strcmp(name, "x-test")) ++*n;
    return true;
}

static void plain(server* s, const char* base, const char* ca) {
    char url[256];
    snprintf(url, sizeof url, "%s/hallo", base);
    result r = fetch(s, NULL, url, 0, NULL, 0, ca);
    CHECK_OK(r.status);
    CHECK(r.code == 200 && r.size == 10 && memcmp(r.body, "Hallo Welt", 10) == 0);
    CHECK(strcmp(r.x_test, "a, b") == 0);
    free(r.body);

    snprintf(url, sizeof url, "%s/gross", base);
    r = fetch(s, "GET", url, 0, NULL, 0, ca);
    CHECK_OK(r.status);
    bool same = r.size == BIG;
    for (size_t i = 0; same && i < BIG; ++i) same = r.body[i] == (unsigned char)(i * 7u);
    CHECK(r.code == 200 && same);
    free(r.body);
}

static void scenarios(server* s, const char* base) {
    char url[256];
    snprintf(url, sizeof url, "%s/ende", base);
    result r = fetch(s, NULL, url, 0, NULL, 0, NULL);
    CHECK_OK(r.status);
    CHECK(r.code == 200 && r.size == 12 && memcmp(r.body, "bis zum Ende", 12) == 0);
    free(r.body);

    snprintf(url, sizeof url, "%s/echo", base);
    r = fetch(s, "POST", url, 0, "grüße", 0, NULL);
    CHECK_OK(r.status);
    r.body[r.size] = 0;
    CHECK(r.code == 201 && strcmp((char*)r.body, "POST mit Länge|grüße") == 0);
    free(r.body);

    snprintf(url, sizeof url, "%s/hallo", base);
    r = fetch(s, "HEAD", url, 0, NULL, 0, NULL);
    CHECK_OK(r.status);
    CHECK(r.code == 200 && r.size == 0);
    free(r.body);

    snprintf(url, sizeof url, "%s/gibt-es-nicht", base);
    r = fetch(s, NULL, url, 0, NULL, 0, NULL);
    CHECK_OK(r.status);
    CHECK(r.code == 404 && r.size == 0);
    free(r.body);

    /* Weiterleitungen: ohne Folgen eine Antwort, mit Folgen das Ziel */
    snprintf(url, sizeof url, "%s/weiter", base);
    r = fetch(s, NULL, url, 0, NULL, 0, NULL);
    CHECK_OK(r.status);
    CHECK(r.code == 302 && strcmp(r.location, "/hallo") == 0);
    free(r.body);
    r = fetch(s, NULL, url, NHAL_HTTP_FOLLOW_REDIRECTS, NULL, 0, NULL);
    CHECK_OK(r.status);
    CHECK(r.code == 200 && r.size == 10);
    free(r.body);
    snprintf(url, sizeof url, "%s/a/weiter-rel", base); /* 303 nach POST: als GET ohne Inhalt, relativ */
    r = fetch(s, "POST", url, NHAL_HTTP_FOLLOW_REDIRECTS, "weg", 0, NULL);
    CHECK_OK(r.status);
    r.body[r.size] = 0;
    CHECK(r.code == 201 && strcmp((char*)r.body, "GET ohne Länge|") == 0);
    if (r.code != 201) fprintf(stderr, "303: %u %s\n", r.code, (char*)r.body);
    free(r.body);
    snprintf(url, sizeof url, "%s/kreis", base);
    r = fetch(s, NULL, url, NHAL_HTTP_FOLLOW_REDIRECTS, NULL, 0, NULL);
    CHECK(r.status.code == NHAL_ERR_IO);
    free(r.body);

    /* Kaputte Antwort, Frist */
    snprintf(url, sizeof url, "%s/kaputt", base);
    r = fetch(s, NULL, url, 0, NULL, 0, NULL);
    CHECK(r.status.code == NHAL_ERR_IO);
    free(r.body);
    snprintf(url, sizeof url, "%s/still", base);
    r = fetch(s, NULL, url, 0, NULL, 200 * MS, NULL);
    CHECK(r.status.code == NHAL_ERR_UNAVAILABLE);
    free(r.body);

    /* headers() und wait() auf den Kopf */
    snprintf(url, sizeof url, "%s/hallo", base);
    const nhal_http_desc d = { sizeof d, NULL, url, NULL, NULL, 0, 0, NULL, 0 };
    nhal_http_request* q = NULL;
    CHECK_OK(H->start(&d, &q));
    uint32_t code = 0, ready = 0;
    for (int i = 0; i < 2000 && H->status(q, &code).code == NHAL_ERR_BUSY; ++i) {
        server_step(s);
        H->wait(q, NHAL_HTTP_HEADERS, 1 * MS, &ready);
    }
    CHECK(code == 200);
    CHECK_OK(H->wait(q, NHAL_HTTP_HEADERS, 0, &ready));
    CHECK(ready & NHAL_HTTP_HEADERS);
    int count = 0;
    CHECK_OK(H->headers(q, on_header, &count));
    CHECK(count == 2);
    char small[2];
    size_t len = 0;
    CHECK(H->header(q, "content-type", small, sizeof small, &len).code == NHAL_ERR_INVALID_ARGUMENT && len == 10);
    CHECK(H->header(q, "x-fehlt", small, sizeof small, &len).code == NHAL_ERR_NOT_FOUND);
    H->close(q); /* mitten im Inhalt schließen */
    for (int i = 0; i < 100; ++i) server_step(s);
    conn_close(s);
    printf("http_test: bis zum Ende, POST, HEAD, 404, Weiterleitungen, kaputte Antwort, Frist, Kopfzeilen\n");
}

static void errors(void) {
    nhal_http_request* q = NULL;
    const nhal_http_desc bad_url = { sizeof bad_url, NULL, "ftp://x/", NULL, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&bad_url, &q).code == NHAL_ERR_INVALID_ARGUMENT && !q);
    const nhal_http_desc space = { sizeof space, NULL, "http://a b/", NULL, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&space, &q).code == NHAL_ERR_INVALID_ARGUMENT && !q);
    const char* evil[] = { "X-A: 1\r\nX-B: 2", NULL };
    const nhal_http_desc inject = { sizeof inject, NULL, "http://127.0.0.1:1/", evil, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&inject, &q).code == NHAL_ERR_INVALID_ARGUMENT && !q);
    const char* host[] = { "Host: x", NULL };
    const nhal_http_desc own_host = { sizeof own_host, NULL, "http://127.0.0.1:1/", host, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&own_host, &q).code == NHAL_ERR_INVALID_ARGUMENT && !q);
    const nhal_http_desc lower_method = { sizeof lower_method, "get", "http://127.0.0.1:1/", NULL, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&lower_method, &q).code == NHAL_ERR_INVALID_ARGUMENT && !q);
    CHECK(H->start(NULL, &q).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_http_desc unknown = { sizeof unknown, NULL, "http://nhal-gibt-es-nicht.invalid/", NULL, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&unknown, &q).code == NHAL_ERR_NOT_FOUND && !q);
    /* Port 1: abgelehnt, sofort oder beim Aufbau */
    const nhal_http_desc refused = { sizeof refused, NULL, "http://127.0.0.1:1/", NULL, NULL, 0, 0, NULL, 2000 * MS };
    const nhal_status st = H->start(&refused, &q);
    if (q) {
        uint32_t ready = 0;
        CHECK(H->wait(q, NHAL_HTTP_HEADERS, 5000 * MS, &ready).code == NHAL_ERR_UNAVAILABLE);
        uint32_t code = 0;
        CHECK(H->status(q, &code).code == NHAL_ERR_UNAVAILABLE);
        H->close(q);
    } else {
        CHECK(st.code == NHAL_ERR_UNAVAILABLE);
    }
    printf("http_test: Fehlerwege (URL, Kopfzeilen, Methode, unbekannter Name, abgelehnt)\n");
}

static const char* in_dir(int slot, const char* dir, const char* name) {
    static char paths[2][1024];
    snprintf(paths[slot], sizeof paths[slot], "%s/%s", dir, name);
    return paths[slot];
}

int main(void) {
    const nhal_request req[] = {
        { NHAL_FEATURE_NET_HTTP, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_NET_SOCKET_TCP, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_NET_TLS, 1u, NHAL_OPTIONAL },
    };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    H = nhal_get_net_http_v1(ctx);
    T = nhal_get_net_socket_tcp_v1(ctx);
    S = nhal_get_net_tls_v1(ctx);
    CHECK(H && T);
    if (H && T) {
        errors();
        static server s;
        nhal_net_address bind, at;
        CHECK_OK(T->parse_address("127.0.0.1:0", &bind));
        CHECK_OK(T->listen(&bind, 0, &s.listener));
        CHECK_OK(T->local_address(s.listener, &at));
        char base[64], addr[48];
        T->format_address(&at, addr, sizeof addr);
        snprintf(base, sizeof base, "http://%s", addr);
        plain(&s, base, NULL);
        scenarios(&s, base);
        printf("http_test: http:// mit Content-Length, chunked 3 MiB, mehrfache Kopfzeile\n");
        T->close(s.listener);
        s.listener = NULL;

        const char* dir = getenv("NHAL_TLS_DIR");
        const char* ca = getenv("NHAL_TLS_CA");
        if (S && nhal_net_tls_has_server(S) && dir && ca) {
            /* Zertifikat gilt für "localhost": auf IPv4 und IPv6 mit demselben Port lauschen. */
            const nhal_tls_server_options so = { sizeof so, in_dir(0, dir, "cert.pem"), in_dir(1, dir, "key.pem") };
            CHECK_OK(T->parse_address("127.0.0.1:0", &bind));
            CHECK_OK(S->listen(&bind, 0, &so, &s.tls_listener[0]));
            if (s.tls_listener[0]) {
                CHECK_OK(S->listener_address(s.tls_listener[0], &at));
                char six[32];
                snprintf(six, sizeof six, "[::1]:%u", (unsigned)at.port);
                if (T->parse_address(six, &bind).code == NHAL_OK) S->listen(&bind, 0, &so, &s.tls_listener[1]);
                snprintf(base, sizeof base, "https://localhost:%u", (unsigned)at.port);
                plain(&s, base, ca);
                /* Ohne die eigene Wurzel: Zertifikat wird abgelehnt */
                char url[96];
                snprintf(url, sizeof url, "%s/hallo", base);
                result r = fetch(&s, NULL, url, 0, NULL, 5000 * MS, NULL);
                CHECK(r.status.code == NHAL_ERR_UNAVAILABLE);
                free(r.body);
                conn_close(&s);
                for (int i = 0; i < 2; ++i) {
                    if (s.tls_listener[i]) S->listener_close(s.tls_listener[i]);
                }
                printf("http_test: https:// gegen den eigenen TLS-Server, fremdes Zertifikat abgelehnt\n");
            }
        } else {
            printf("http_test: https:// übersprungen (ohne tools/wss_echo.py oder net.tls)\n");
        }
        free(s.out);
    }
    nhal_shutdown(ctx);
    return check_report("http_test");
}
