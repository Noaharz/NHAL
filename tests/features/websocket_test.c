/*
 * net.websocket: Handshake, Text und Binärdaten (auch über 64 KiB) hin und
 * zurück, abgeschnittene Nachricht, Schließen mit Code, Fehlerwege.
 *
 * Desktop: Der Test spielt selbst den Server (über net.socket_tcp) und
 * schickt zusätzlich ein Ping und eine Nachricht in zwei Fragmenten.
 * Web: Echo-Endpunkt /echo des Testläufers; ohne Browser (node) übersprungen.
 * Zustandsmaschine, weil im Browser alles in der Ereignisschleife kommt.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/net/websocket.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#include "nhal/features/net/socket_tcp.h"
#ifndef _WIN32
#include <unistd.h>
#else
#include <windows.h>
#define usleep(us) Sleep((DWORD)((us) / 1000u ? (us) / 1000u : 1u))
#endif
#endif

enum { BIG = 70000 };

static nhal_context* g_ctx;
static const nhal_net_websocket_v1* WS;
static nhal_ws* g_ws;
static int g_step, g_frames, g_rc;
static bool g_finished;
static unsigned char g_big[BIG], g_back[BIG + 16];
static bool g_got_fragment;

/* ── Server im Test (nur Desktop) ──────────────────────────────────────── */

#ifndef __EMSCRIPTEN__
static const nhal_net_socket_tcp_v1* T;
static nhal_tcp_socket *g_srv, *g_peer;
static unsigned char g_sin[BIG * 2 + 4096];
static size_t g_sin_len;
static bool g_upgraded, g_got_pong, g_server_closed;
static uint16_t g_server_saw_code;

static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void sha1(const unsigned char* data, size_t len, unsigned char out[20]) {
    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    const uint64_t bits = (uint64_t)len * 8u;
    const size_t total = ((len + 9u + 63u) / 64u) * 64u;
    for (size_t off = 0; off < total; off += 64) {
        unsigned char blk[64];
        for (size_t i = 0; i < 64; ++i) {
            const size_t k = off + i;
            blk[i] = k < len ? data[k] : k == len ? 0x80u : 0u;
        }
        if (off + 64 == total)
            for (int i = 0; i < 8; ++i) blk[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)blk[4 * i] << 24 | (uint32_t)blk[4 * i + 1] << 16 | (uint32_t)blk[4 * i + 2] << 8 | blk[4 * i + 3];
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j) out[4 * i + j] = (unsigned char)(h[i] >> (24 - 8 * j));
}

static void base64(const unsigned char* in, size_t n, char* out) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0u) | (i + 2 < n ? in[i + 2] : 0u);
        out[o++] = t[(v >> 18) & 63];
        out[o++] = t[(v >> 12) & 63];
        out[o++] = i + 1 < n ? t[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = '\0';
}

static void srv_send(const void* p, size_t n) {
    const unsigned char* d = (const unsigned char*)p;
    size_t done = 0;
    int spins = 0;
    while (done < n && spins++ < 100000) {
        size_t sent = 0;
        const nhal_status s = T->send(g_peer, d + done, n - done, &sent);
        if (s.code && s.code != NHAL_ERR_BUSY) return;
        done += sent;
        if (!sent) WS->state(g_ws); /* Client liest, sonst stünden beide */
    }
}

/* Server-Frame (unmaskiert). */
static void srv_frame(unsigned b0, const void* p, size_t n) {
    unsigned char h[10];
    size_t k = 0;
    h[k++] = (unsigned char)b0;
    if (n < 126) {
        h[k++] = (unsigned char)n;
    } else if (n <= 0xFFFFu) {
        h[k++] = 126;
        h[k++] = (unsigned char)(n >> 8);
        h[k++] = (unsigned char)n;
    } else {
        h[k++] = 127;
        for (int i = 7; i >= 0; --i) h[k++] = (unsigned char)((uint64_t)n >> (8 * i));
    }
    srv_send(h, k);
    if (n) srv_send(p, n);
}

static void serve(void) {
    if (!g_peer && g_srv) {
        if (T->accept(g_srv, &g_peer, NULL).code != NHAL_OK) return;
    }
    if (!g_peer || g_server_closed) return;
    size_t got = 0;
    while (T->recv(g_peer, g_sin + g_sin_len, sizeof g_sin - g_sin_len, &got).code == NHAL_OK && got) g_sin_len += got;
    if (!g_upgraded) {
        g_sin[g_sin_len < sizeof g_sin ? g_sin_len : sizeof g_sin - 1] = 0;
        char* end = strstr((char*)g_sin, "\r\n\r\n");
        if (!end) return;
        char* key = strstr((char*)g_sin, "Sec-WebSocket-Key: ");
        CHECK(key != NULL && strncmp((char*)g_sin, "GET /echo HTTP/1.1\r\n", 20) == 0);
        if (!key) return;
        key += 19;
        char cat[128];
        const size_t kl = strcspn(key, "\r");
        snprintf(cat, sizeof cat, "%.*s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", (int)kl, key);
        unsigned char dig[20];
        sha1((const unsigned char*)cat, strlen(cat), dig);
        char acc[32];
        base64(dig, 20, acc);
        char resp[256];
        snprintf(resp, sizeof resp,
                 "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "sec-websocket-accept: %s\r\n\r\n",
                 acc);
        srv_send(resp, strlen(resp));
        const size_t used = (size_t)(end + 4 - (char*)g_sin);
        memmove(g_sin, g_sin + used, g_sin_len - used);
        g_sin_len -= used;
        g_upgraded = true;
        srv_frame(0x89, "da?", 3);    /* Ping */
        srv_frame(0x01, "Frag", 4);   /* Text, erstes Fragment */
        srv_frame(0x80, "ment", 4);   /* Fortsetzung, letztes */
    }
    for (;;) { /* Client-Frames: maskiert */
        if (g_sin_len < 2) return;
        const unsigned op = g_sin[0] & 0x0Fu;
        CHECK(g_sin[1] & 0x80u);
        size_t hl = 2;
        uint64_t len = g_sin[1] & 0x7Fu;
        if (len == 126) {
            if (g_sin_len < 4) return;
            len = (uint64_t)g_sin[2] << 8 | g_sin[3];
            hl = 4;
        } else if (len == 127) {
            if (g_sin_len < 10) return;
            len = 0;
            for (int i = 0; i < 8; ++i) len = len << 8 | g_sin[2 + i];
            hl = 10;
        }
        if (g_sin_len < hl + 4 + len) return;
        unsigned char* mask = g_sin + hl;
        unsigned char* data = mask + 4;
        for (uint64_t i = 0; i < len; ++i) data[i] ^= mask[i & 3u];
        if (op == 1 || op == 2) srv_frame(0x80u | op, data, (size_t)len);
        if (op == 10) g_got_pong = len == 3 && !memcmp(data, "da?", 3);
        if (op == 8) {
            g_server_saw_code = len >= 2 ? (uint16_t)(data[0] << 8 | data[1]) : 0;
            srv_frame(0x88, data, len >= 2 ? 2u : 0u);
            g_server_closed = true;
        }
        const size_t used = hl + 4 + (size_t)len;
        memmove(g_sin, g_sin + used, g_sin_len - used);
        g_sin_len -= used;
        if (g_server_closed) return;
    }
}
#endif

/* ── Ablauf ────────────────────────────────────────────────────────────── */

static void finish(void) {
    if (WS) WS->destroy(g_ws);
#ifndef __EMSCRIPTEN__
    if (T) {
        T->close(g_peer);
        T->close(g_srv);
    }
#endif
    nhal_shutdown(g_ctx);
    g_rc = check_report("websocket_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

static bool too_long(const char* what) {
    if (++g_frames < 3000) return false;
    fprintf(stderr, "websocket_test: %s kam nicht\n", what);
    ++g_failures;
    finish();
    return true;
}

/* Wartet auf die nächste Nachricht; true = da (in g_back, *m). */
static bool next(nhal_ws_message* m, size_t cap) {
    const nhal_status s = WS->recv(g_ws, g_back, cap, m);
    if (s.code == NHAL_ERR_BUSY) return false;
    CHECK_OK(s);
    return true;
}

static void start(void) {
    nhal_ws* bad = NULL;
    CHECK(WS->connect("http://x/", &bad).code == NHAL_ERR_INVALID_ARGUMENT && !bad);
#ifndef __EMSCRIPTEN__
    CHECK(WS->connect("ftp://127.0.0.1/", &bad).code == NHAL_ERR_INVALID_ARGUMENT && !bad);
    nhal_net_address any;
    CHECK_OK(T->parse_address("127.0.0.1:0", &any));
    CHECK_OK(T->listen(&any, 0, &g_srv));
    nhal_net_address local;
    CHECK_OK(T->local_address(g_srv, &local));
    char url[64];
    snprintf(url, sizeof url, "ws://127.0.0.1:%u/echo", (unsigned)local.port);
#else
    char url[256];
    const int ok = EM_ASM_INT({
        if (typeof location === "undefined" || !location.host) return 0;
        stringToUTF8("ws://" + location.host + "/echo", $0, 256);
        return 1;
    }, url);
    if (!ok) {
        printf("websocket_test: ohne Browser übersprungen\n");
        finish();
        return;
    }
#endif
    CHECK_OK(WS->connect(url, &g_ws));
    if (!g_ws) {
        finish();
        return;
    }
    CHECK(WS->send(g_ws, "x", 1, true).code == NHAL_ERR_BUSY || WS->state(g_ws) == NHAL_WS_OPEN);
    for (int i = 0; i < BIG; ++i) g_big[i] = (unsigned char)(i * 13 + 5);
    g_step = 1;
}

static void frame(void) {
    if (g_finished) return;
#ifndef __EMSCRIPTEN__
    serve();
#endif
    nhal_ws_message m;
    switch (g_step) {
    case 0: start(); return;
    case 1: /* verbunden */
        if (WS->state(g_ws) == NHAL_WS_CLOSED) {
            fprintf(stderr, "websocket_test: Verbindung gescheitert (Code %u)\n", WS->close_code(g_ws));
            ++g_failures;
            finish();
            return;
        }
        if (WS->state(g_ws) != NHAL_WS_OPEN) {
            too_long("OPEN");
            return;
        }
        CHECK(WS->close_code(g_ws) == 0);
        CHECK_OK(WS->send(g_ws, "Hallo Welt", 10, true));
        g_step = 2;
        g_frames = 0;
        return;
    case 2: /* Text zurück (vorher ggf. die Fragmente des Servers) */
        if (!next(&m, sizeof g_back)) {
            too_long("Text-Echo");
            return;
        }
        if (m.text && m.size == 8 && !memcmp(g_back, "Fragment", 8)) {
            g_got_fragment = true;
            return;
        }
        CHECK(m.text && !m.truncated && m.size == 10 && !memcmp(g_back, "Hallo Welt", 10));
        CHECK_OK(WS->send(g_ws, g_big, BIG, false));
        g_step = 3;
        g_frames = 0;
        return;
    case 3: /* Binär über 64 KiB */
        if (!next(&m, sizeof g_back)) {
            too_long("Binär-Echo");
            return;
        }
        CHECK(!m.text && m.size == BIG && memcmp(g_back, g_big, BIG) == 0);
        CHECK_OK(WS->send(g_ws, g_big, 100, false));
        g_step = 4;
        g_frames = 0;
        return;
    case 4: /* abgeschnitten */
        if (!next(&m, 10)) {
            too_long("kurzes Echo");
            return;
        }
        CHECK(m.truncated && m.size == 100 && memcmp(g_back, g_big, 10) == 0);
        CHECK_OK(WS->close(g_ws, 1000, "tschüss"));
        CHECK(WS->send(g_ws, "x", 1, true).code == NHAL_ERR_UNAVAILABLE);
        g_step = 5;
        g_frames = 0;
        return;
    case 5: /* geschlossen */
        if (WS->state(g_ws) != NHAL_WS_CLOSED) {
            too_long("CLOSED");
            return;
        }
        CHECK(WS->close_code(g_ws) == 1000);
        CHECK(WS->recv(g_ws, g_back, sizeof g_back, &m).code == NHAL_ERR_UNAVAILABLE);
#ifndef __EMSCRIPTEN__
        CHECK(g_got_fragment && g_got_pong && g_server_saw_code == 1000);
        printf("websocket_test: Handshake, Ping/Pong, Fragmente, Text, 70000 Bytes binär, Abschneiden, Close 1000 geprüft\n");
        if (getenv("NHAL_WSS_URL") && getenv("NHAL_WSS_CA")) {
            WS->destroy(g_ws);
            g_ws = NULL;
            /* ohne eigene Wurzel muss der selbst signierte Server scheitern */
            CHECK_OK(WS->connect(getenv("NHAL_WSS_URL"), &g_ws));
            g_step = 6;
            g_frames = 0;
            return;
        }
        printf("websocket_test: wss:// übersprungen (ohne tools/wss_echo.py)\n");
#else
        printf("websocket_test: Text, 70000 Bytes binär, Abschneiden, Close 1000 im Browser geprüft\n");
#endif
        finish();
        return;
#ifndef __EMSCRIPTEN__
    case 6: /* Zertifikat ohne eigene Wurzel abgelehnt */
        if (!g_ws || WS->state(g_ws) != NHAL_WS_CLOSED) {
            if (g_ws) CHECK(WS->state(g_ws) != NHAL_WS_OPEN);
            too_long("Ablehnung ohne ca_file");
            return;
        }
        CHECK(WS->close_code(g_ws) == 1015);
        WS->destroy(g_ws);
        g_ws = NULL;
        {
            const nhal_ws_options o = { getenv("NHAL_WSS_CA") };
            CHECK_OK(WS->connect_ex(getenv("NHAL_WSS_URL"), &o, &g_ws));
        }
        g_step = 7;
        g_frames = 0;
        return;
    case 7: /* über TLS offen */
        if (!g_ws || WS->state(g_ws) == NHAL_WS_CLOSED) {
            fprintf(stderr, "websocket_test: wss:// gescheitert (Code %u)\n", g_ws ? WS->close_code(g_ws) : 0);
            ++g_failures;
            finish();
            return;
        }
        if (WS->state(g_ws) != NHAL_WS_OPEN) {
            too_long("wss OPEN");
            return;
        }
        CHECK_OK(WS->send(g_ws, g_big, BIG, false));
        g_step = 8;
        g_frames = 0;
        return;
    case 8:
        if (!next(&m, sizeof g_back)) {
            too_long("wss-Echo");
            return;
        }
        CHECK(!m.text && m.size == BIG && memcmp(g_back, g_big, BIG) == 0);
        CHECK_OK(WS->close(g_ws, 1000, NULL));
        g_step = 9;
        g_frames = 0;
        return;
    case 9:
        if (WS->state(g_ws) != NHAL_WS_CLOSED) {
            too_long("wss CLOSED");
            return;
        }
        CHECK(WS->close_code(g_ws) == 1000);
        printf("websocket_test: wss:// – fremdes Zertifikat abgelehnt (1015), mit ca_file 70000 Bytes Echo, Close 1000\n");
        finish();
        return;
#endif
    }
}

int main(void) {
#ifdef __EMSCRIPTEN__
    const nhal_request req[1] = { { NHAL_FEATURE_NET_WEBSOCKET, 1u, NHAL_REQUIRED } };
    const nhal_manifest man = { req, 1 };
#else
    const nhal_request req[2] = { { NHAL_FEATURE_NET_WEBSOCKET, 1u, NHAL_REQUIRED },
                                  { NHAL_FEATURE_NET_SOCKET_TCP, 1u, NHAL_REQUIRED } };
    const nhal_manifest man = { req, 2 };
#endif
    const nhal_init_info info = { sizeof info, &man, NULL };
    CHECK_OK(nhal_init(&info, &g_ctx));
    WS = nhal_get_net_websocket_v1(g_ctx);
#ifndef __EMSCRIPTEN__
    T = nhal_get_net_socket_tcp_v1(g_ctx);
    if (!T) return check_report("websocket_test");
#endif
    if (!WS) return check_report("websocket_test");
    frame();
#ifdef __EMSCRIPTEN__
    if (!g_finished) emscripten_set_main_loop(frame, 0, false);
#else
    while (!g_finished) {
        frame();
        if (g_ws && !g_finished) WS->wait(g_ws, 1);
        else usleep(1000);
    }
#endif
    return g_rc;
}
