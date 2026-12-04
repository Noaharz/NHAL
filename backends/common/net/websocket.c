/*
 * net.websocket – eigener Client (RFC 6455) über TCP; macOS, Linux, Windows.
 *
 * Alles läuft nicht blockierend in pump(): Verbindung fertigstellen,
 * Handshake schicken und prüfen (Sec-WebSocket-Accept mit SHA-1), Frames
 * lesen, Fragmente zusammensetzen, Ping/Close beantworten, Ausgehendes
 * schreiben. Jeder Aufruf der Tabelle pumpt einmal.
 * wss:// über die TLS-Bibliothek des Systems (common/net/tls.h).
 * Ohne Erweiterungen (permessage-deflate).
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#if defined(_WIN32)
#include "windows/net/address.h"
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define sock_close closesocket
#define sock_err() WSAGetLastError()
#define WOULD_BLOCK(e) ((e) == WSAEWOULDBLOCK)
#define IN_PROGRESS(e) ((e) == WSAEWOULDBLOCK || (e) == WSAEINPROGRESS)
#define poll_fd WSAPOLLFD
#define do_poll(p, n, ms) WSAPoll((p), (n), (ms))
#define SEND_FLAGS 0
#define IO_LEN(n) ((int)(n))
#else
#include "posix/net/address.h"
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <unistd.h>
typedef int sock_t;
#define IO_LEN(n) ((size_t)(n))
#define BAD_SOCK (-1)
#define sock_close close
#define sock_err() errno
#define WOULD_BLOCK(e) ((e) == EAGAIN || (e) == EWOULDBLOCK)
#define IN_PROGRESS(e) ((e) == EINPROGRESS)
#define poll_fd struct pollfd
#define do_poll(p, n, ms) poll((p), (n), (ms))
#if defined(MSG_NOSIGNAL)
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif
#endif

#include "nhal/features/net/websocket.h"

#include <stdint.h>
#include <string.h>
#include <time.h>

/* Felder von struct addrinfo; ihr Präfix wird zusammengesetzt statt ausgeschrieben. */
#define ADDR_FIELD(name) a##i_##name

static const nhal_allocator* g_alloc;
#if defined(_WIN32)
static bool g_wsa;
#endif

#include "common/net/tls.h"

/* ── SHA-1 und Base64 (nur für den Handshake) ──────────────────────────── */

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

/* ── Puffer, Nachrichten ───────────────────────────────────────────────── */

typedef struct buf {
    unsigned char* d;
    size_t len, cap;
} buf;

static bool buf_add(buf* b, const void* p, size_t n) {
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096u;
        while (cap < b->len + n) cap *= 2u;
        unsigned char* d = (unsigned char*)g_alloc->alloc(g_alloc->user, cap, 16);
        if (!d) return false;
        if (b->len) memcpy(d, b->d, b->len);
        if (b->d) g_alloc->free(g_alloc->user, b->d, b->cap);
        b->d = d;
        b->cap = cap;
    }
    if (n) memcpy(b->d + b->len, p, n);
    b->len += n;
    return true;
}

static void buf_eat(buf* b, size_t n) {
    memmove(b->d, b->d + n, b->len - n);
    b->len -= n;
}

static void buf_free(buf* b) {
    if (b->d) g_alloc->free(g_alloc->user, b->d, b->cap);
    memset(b, 0, sizeof *b);
}

typedef struct msg {
    struct msg* next;
    size_t size;
    bool text;
    unsigned char* data;
} msg;

struct nhal_ws {
    sock_t fd;
    nhal_tls* tls;
    bool use_tls, tls_ready;
    char host[256];
    char ca_file[1024];
    nhal_ws_state state;
    bool tcp_connecting, close_sent;
    uint16_t code;
    char request[1600];
    char accept[32];
    buf out, in, frag;
    bool in_frag, frag_text;
    msg *head, *tail;
    uint32_t rng;
};

static uint32_t next_rand(nhal_ws* ws) {
    uint32_t x = ws->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    ws->rng = x ? x : 0x9E3779B9u;
    return ws->rng;
}

static void drop_socket(nhal_ws* ws, uint16_t code) {
    if (ws->tls) tls_free(ws->tls);
    ws->tls = NULL;
    if (ws->fd != BAD_SOCK) sock_close(ws->fd);
    ws->fd = BAD_SOCK;
    if (!ws->code) ws->code = code;
    ws->state = NHAL_WS_CLOSED;
}

/* Frame anhängen (vom Client immer maskiert). */
static bool add_frame(nhal_ws* ws, unsigned op, const void* payload, size_t n) {
    unsigned char h[14];
    size_t k = 0;
    h[k++] = (unsigned char)(0x80u | op);
    if (n < 126) {
        h[k++] = (unsigned char)(0x80u | n);
    } else if (n <= 0xFFFFu) {
        h[k++] = 0x80u | 126u;
        h[k++] = (unsigned char)(n >> 8);
        h[k++] = (unsigned char)n;
    } else {
        h[k++] = 0x80u | 127u;
        for (int i = 7; i >= 0; --i) h[k++] = (unsigned char)((uint64_t)n >> (8 * i));
    }
    const uint32_t m = next_rand(ws);
    const unsigned char mask[4] = { (unsigned char)(m >> 24), (unsigned char)(m >> 16), (unsigned char)(m >> 8), (unsigned char)m };
    memcpy(h + k, mask, 4);
    k += 4;
    const size_t start = ws->out.len;
    if (!buf_add(&ws->out, h, k) || !buf_add(&ws->out, payload, n)) return false;
    unsigned char* p = ws->out.d + start + k;
    for (size_t i = 0; i < n; ++i) p[i] ^= mask[i & 3u];
    return true;
}

static void send_close(nhal_ws* ws, uint16_t code, const char* reason) {
    if (ws->close_sent) return;
    unsigned char p[125];
    size_t n = 0;
    if (code) {
        p[n++] = (unsigned char)(code >> 8);
        p[n++] = (unsigned char)code;
        const size_t r = reason ? strlen(reason) : 0;
        const size_t take = r < 123 ? r : 123;
        if (take) memcpy(p + n, reason, take);
        n += take;
    }
    add_frame(ws, 8u, p, n);
    ws->close_sent = true;
}

/* Senden/Empfangen über TCP oder TLS: >0 Bytes, 0 = würde blockieren, -1 = Ende/Fehler. */
static long io_send(nhal_ws* ws, const void* p, size_t n) {
    if (ws->use_tls) return tls_write(ws->tls, p, n);
    const int chunk = n > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)n;
    const int r = (int)send(ws->fd, (const char*)p, IO_LEN(chunk), SEND_FLAGS);
    if (r > 0) return r;
    return (r < 0 && WOULD_BLOCK(sock_err())) ? 0 : -1;
}

static long io_recv(nhal_ws* ws, void* p, size_t n) {
    if (ws->use_tls) return tls_read(ws->tls, p, n);
    const int r = (int)recv(ws->fd, (char*)p, IO_LEN(n > 0x7FFFFFFFu ? 0x7FFFFFFFu : n), 0);
    if (r > 0) return r;
    return (r < 0 && WOULD_BLOCK(sock_err())) ? 0 : -1;
}

static void flush_out(nhal_ws* ws) {
    if (ws->use_tls && !ws->tls_ready) return;
    while (ws->out.len && ws->fd != BAD_SOCK) {
        const long n = io_send(ws, ws->out.d, ws->out.len);
        if (n > 0) {
            buf_eat(&ws->out, (size_t)n);
            continue;
        }
        if (n == 0) return;
        drop_socket(ws, 1006);
        return;
    }
}

static bool push_msg(nhal_ws* ws) {
    msg* m = (msg*)g_alloc->alloc(g_alloc->user, sizeof *m, _Alignof(msg));
    if (!m) return false;
    memset(m, 0, sizeof *m);
    m->size = ws->frag.len;
    m->text = ws->frag_text;
    if (m->size) {
        m->data = (unsigned char*)g_alloc->alloc(g_alloc->user, m->size, 16);
        if (!m->data) {
            g_alloc->free(g_alloc->user, m, sizeof *m);
            return false;
        }
        memcpy(m->data, ws->frag.d, m->size);
    }
    if (ws->tail) ws->tail->next = m;
    else ws->head = m;
    ws->tail = m;
    ws->frag.len = 0;
    ws->in_frag = false;
    return true;
}

static void protocol_error(nhal_ws* ws, uint16_t code) {
    send_close(ws, code, NULL);
    flush_out(ws);
    drop_socket(ws, code);
}

/* Liest vollständige Frames aus ws->in. */
static void parse_frames(nhal_ws* ws) {
    while (ws->fd != BAD_SOCK && ws->in.len >= 2) {
        const unsigned char* p = ws->in.d;
        const bool fin = (p[0] & 0x80u) != 0;
        const unsigned op = p[0] & 0x0Fu;
        if (p[0] & 0x70u || (p[1] & 0x80u)) { /* reservierte Bits oder maskierter Server-Frame */
            protocol_error(ws, 1002);
            return;
        }
        size_t hl = 2;
        uint64_t len = p[1] & 0x7Fu;
        if (len == 126) {
            if (ws->in.len < 4) return;
            len = (uint64_t)p[2] << 8 | p[3];
            hl = 4;
        } else if (len == 127) {
            if (ws->in.len < 10) return;
            len = 0;
            for (int i = 0; i < 8; ++i) len = len << 8 | p[2 + i];
            hl = 10;
        }
        if (len > NHAL_WS_MAX_MESSAGE) {
            protocol_error(ws, 1009);
            return;
        }
        if (ws->in.len < hl + len) return;
        const unsigned char* data = p + hl;
        const size_t n = (size_t)len;
        if (op >= 8) { /* Steuer-Frames */
            if (op == 9) add_frame(ws, 10u, data, n); /* Ping → Pong */
            if (op == 8) {
                ws->code = n >= 2 ? (uint16_t)(data[0] << 8 | data[1]) : 1005;
                send_close(ws, ws->code == 1005 ? 1000 : ws->code, NULL);
                buf_eat(&ws->in, hl + n);
                flush_out(ws);
                drop_socket(ws, ws->code);
                return;
            }
        } else if (op == 1 || op == 2 || op == 0) {
            if ((op == 0) != ws->in_frag) {
                protocol_error(ws, 1002);
                return;
            }
            if (op) {
                ws->in_frag = true;
                ws->frag_text = op == 1;
            }
            if (ws->frag.len + n > NHAL_WS_MAX_MESSAGE) {
                protocol_error(ws, 1009);
                return;
            }
            if (!buf_add(&ws->frag, data, n) || (fin && !push_msg(ws))) {
                protocol_error(ws, 1011);
                return;
            }
        } else {
            protocol_error(ws, 1002);
            return;
        }
        buf_eat(&ws->in, hl + n);
    }
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Prüft die Antwort auf den Handshake; true = fertig (OPEN oder Fehler). */
static void parse_handshake(nhal_ws* ws) {
    const unsigned char* end = NULL;
    for (size_t i = 0; i + 3 < ws->in.len; ++i) {
        if (!memcmp(ws->in.d + i, "\r\n\r\n", 4)) {
            end = ws->in.d + i;
            break;
        }
    }
    if (!end) {
        if (ws->in.len > 16384) drop_socket(ws, 1002);
        return;
    }
    const size_t head = (size_t)(end - ws->in.d) + 4;
    const char* s = (const char*)ws->in.d;
    bool ok = head > 12 && !memcmp(s, "HTTP/1.1 101", 12);
    bool accept_ok = false;
    const char* line = s;
    while (ok && line < (const char*)end) {
        const char* nl = line;
        while (nl < (const char*)end && *nl != '\r') ++nl;
        static const char key[] = "sec-websocket-accept:";
        if ((size_t)(nl - line) > sizeof key - 1) {
            bool match = true;
            for (size_t k = 0; k < sizeof key - 1 && match; ++k) match = lower(line[k]) == key[k];
            if (match) {
                const char* v = line + sizeof key - 1;
                while (*v == ' ') ++v;
                size_t vl = (size_t)(nl - v);
                while (vl && v[vl - 1] == ' ') --vl;
                accept_ok = vl == strlen(ws->accept) && !memcmp(v, ws->accept, vl);
            }
        }
        line = nl + 2;
    }
    if (!ok || !accept_ok) {
        drop_socket(ws, 1002);
        return;
    }
    buf_eat(&ws->in, head);
    ws->state = NHAL_WS_OPEN;
}

static void pump(nhal_ws* ws) {
    if (ws->fd == BAD_SOCK) return;
    if (ws->tcp_connecting) {
        poll_fd p;
        memset(&p, 0, sizeof p);
        p.fd = ws->fd;
        p.events = POLLOUT;
        if (do_poll(&p, 1, 0) <= 0) return;
        int err = 0;
        socklen_t el = sizeof err;
        getsockopt(ws->fd, SOL_SOCKET, SO_ERROR, (char*)&err, &el);
        if (err || (p.revents & (POLLERR | POLLHUP))) {
            drop_socket(ws, 1006);
            return;
        }
        ws->tcp_connecting = false;
        if (ws->use_tls && tls_new(ws->fd, ws->host, ws->ca_file[0] ? ws->ca_file : NULL, &ws->tls).code) {
            drop_socket(ws, 1015); /* TLS ließ sich nicht einrichten */
            return;
        }
        if (!ws->use_tls) buf_add(&ws->out, ws->request, strlen(ws->request));
    }
    if (ws->use_tls && !ws->tls_ready) {
        const int h = tls_handshake(ws->tls);
        if (h < 0) {
            drop_socket(ws, 1015); /* TLS-Handshake gescheitert (Zertifikat, Name, Protokoll) */
            return;
        }
        if (h == 0) return;
        ws->tls_ready = true;
        buf_add(&ws->out, ws->request, strlen(ws->request));
    }
    flush_out(ws);
    unsigned char tmp[16384];
    bool ended = false; /* Gegenstelle hat die Verbindung beendet */
    while (ws->fd != BAD_SOCK) {
        const long n = io_recv(ws, tmp, sizeof tmp);
        if (n > 0) {
            if (!buf_add(&ws->in, tmp, (size_t)n)) {
                protocol_error(ws, 1011);
                return;
            }
            continue;
        }
        ended = n < 0;
        break;
    }
    /* Erst auswerten, was schon da ist (etwa die Close-Nachricht vor dem Ende). */
    if (ws->state == NHAL_WS_CONNECTING && ws->fd != BAD_SOCK) parse_handshake(ws);
    if (ws->state == NHAL_WS_OPEN || ws->state == NHAL_WS_CLOSING) parse_frames(ws);
    if (ended && ws->fd != BAD_SOCK) {
        drop_socket(ws, 1006); /* ohne Close-Nachricht beendet */
        return;
    }
    flush_out(ws);
}

/* ── URL und Verbindung ────────────────────────────────────────────────── */

static nhal_status ws_connect_ex(const char* url, const nhal_ws_options* opt, nhal_ws** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!url) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "url ist NULL");
    const char* ca = opt ? opt->ca_file : NULL;
    if (ca && strlen(ca) >= 1024) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ca_file: Pfad zu lang");
    const char* p;
    bool tls = false;
    if (!strncmp(url, "ws://", 5)) p = url + 5;
    else if (!strncmp(url, "wss://", 6)) {
        p = url + 6;
        tls = true;
    } else return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "URL muss mit ws:// oder wss:// beginnen");
    char host[256], port[8];
    strcpy(port, tls ? "443" : "80");
    const char* rest;
    if (*p == '[') {
        const char* e = strchr(p, ']');
        if (!e || (size_t)(e - p - 1) >= sizeof host) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige IPv6-Adresse in der URL");
        memcpy(host, p + 1, (size_t)(e - p - 1));
        host[e - p - 1] = '\0';
        rest = e + 1;
    } else {
        size_t n = strcspn(p, ":/?");
        if (!n || n >= sizeof host) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Rechnername fehlt oder ist zu lang");
        memcpy(host, p, n);
        host[n] = '\0';
        rest = p + n;
    }
    const char* authority_end = rest;
    if (*rest == ':') {
        size_t n = strcspn(rest + 1, "/?");
        if (!n || n >= sizeof port) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Port in der URL");
        memcpy(port, rest + 1, n);
        port[n] = '\0';
        for (size_t i = 0; i < n; ++i)
            if (port[i] < '0' || port[i] > '9') return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Port in der URL");
        authority_end = rest + 1 + n;
    }
    const char* path = *authority_end ? authority_end : "/";
    if (*path == '?') path = authority_end; /* "?x" ohne Pfad: "/" davor */
    if (strlen(path) > 1024) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad zu lang");

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ADDR_FIELD(family) = AF_UNSPEC;
    hints.ADDR_FIELD(socktype) = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res)
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "Rechnername ließ sich nicht auflösen");
    const sock_t fd = socket(res->ADDR_FIELD(family), SOCK_STREAM, IPPROTO_TCP);
    if (fd == BAD_SOCK) {
        freeaddrinfo(res);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Socket");
    }
#if defined(_WIN32)
    u_long nb = 1;
    ioctlsocket(fd, FIONBIO, &nb);
#else
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
#endif
    const int rc = connect(fd, res->ADDR_FIELD(addr), (int)res->ADDR_FIELD(addrlen));
    freeaddrinfo(res);
    if (rc != 0 && !IN_PROGRESS(sock_err())) {
        sock_close(fd);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung abgelehnt oder Ziel nicht erreichbar");
    }
    nhal_ws* ws = (nhal_ws*)g_alloc->alloc(g_alloc->user, sizeof *ws, _Alignof(nhal_ws));
    if (!ws) {
        sock_close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den WebSocket");
    }
    memset(ws, 0, sizeof *ws);
    ws->fd = fd;
    ws->use_tls = tls;
    snprintf(ws->host, sizeof ws->host, "%s", host);
    if (ca) snprintf(ws->ca_file, sizeof ws->ca_file, "%s", ca);
    ws->state = NHAL_WS_CONNECTING;
    ws->tcp_connecting = true;
    ws->rng = (uint32_t)time(NULL) ^ (uint32_t)(uintptr_t)ws ^ 0xA5A5A5A5u;
    unsigned char nonce[16];
    for (int i = 0; i < 16; ++i) nonce[i] = (unsigned char)next_rand(ws);
    char key[32];
    base64(nonce, 16, key);
    char cat[96];
    snprintf(cat, sizeof cat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    unsigned char digest[20];
    sha1((const unsigned char*)cat, strlen(cat), digest);
    base64(digest, 20, ws->accept);
    const bool v6 = strchr(host, ':') != NULL;
    snprintf(ws->request, sizeof ws->request,
             "GET %s%s HTTP/1.1\r\nHost: %s%s%s%s%s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
             *path == '/' ? "" : "/", path, v6 ? "[" : "", host, v6 ? "]" : "", strcmp(port, tls ? "443" : "80") ? ":" : "",
             strcmp(port, tls ? "443" : "80") ? port : "", key);
    pump(ws);
    *out = ws;
    return nhal_status_ok();
}

static nhal_status ws_connect(const char* url, nhal_ws** out) { return ws_connect_ex(url, NULL, out); }

/* ── Tabelle ───────────────────────────────────────────────────────────── */

static nhal_ws_state ws_state(nhal_ws* ws) {
    if (!ws) return NHAL_WS_CLOSED;
    pump(ws);
    return ws->state;
}

static nhal_status ws_send(nhal_ws* ws, const void* data, size_t size, bool text) {
    if (!ws || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws oder data fehlt");
    pump(ws);
    if (ws->state == NHAL_WS_CONNECTING) return nhal_status_error(NHAL_ERR_BUSY, "Verbindung steht noch nicht");
    if (ws->state != NHAL_WS_OPEN) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung ist geschlossen");
    if (size > NHAL_WS_MAX_MESSAGE) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Nachricht größer als NHAL_WS_MAX_MESSAGE");
    if (!add_frame(ws, text ? 1u : 2u, data, size)) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Nachricht");
    flush_out(ws);
    return nhal_status_ok();
}

static nhal_status ws_recv(nhal_ws* ws, void* buffer, size_t cap, nhal_ws_message* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!ws || !out || (cap && !buffer)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws, buffer oder out fehlt");
    pump(ws);
    msg* m = ws->head;
    if (!m) {
        return ws->state == NHAL_WS_CLOSED ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung ist geschlossen")
                                           : nhal_status_error(NHAL_ERR_BUSY, "Gerade keine Nachricht");
    }
    ws->head = m->next;
    if (!ws->head) ws->tail = NULL;
    const size_t n = m->size < cap ? m->size : cap;
    if (n) memcpy(buffer, m->data, n);
    out->size = m->size;
    out->text = m->text;
    out->truncated = m->size > cap;
    if (m->data) g_alloc->free(g_alloc->user, m->data, m->size);
    g_alloc->free(g_alloc->user, m, sizeof *m);
    return nhal_status_ok();
}

static nhal_status ws_wait(nhal_ws* ws, uint32_t timeout_ms) {
    if (!ws) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws ist NULL");
    const nhal_ws_state before = ws->state;
    pump(ws);
    if (ws->head || ws->state != before) return nhal_status_ok();
    if (ws->fd == BAD_SOCK) return nhal_status_error(NHAL_ERR_BUSY, "Nichts mehr zu erwarten");
    poll_fd p;
    memset(&p, 0, sizeof p);
    p.fd = ws->fd;
    p.events = (short)(POLLIN | ((ws->tcp_connecting || ws->out.len) ? POLLOUT : 0));
    do_poll(&p, 1, timeout_ms > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)timeout_ms);
    pump(ws);
    return (ws->head || ws->state != before) ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
}

static nhal_status ws_close(nhal_ws* ws, uint16_t code, const char* reason) {
    if (!ws) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws ist NULL");
    if (reason && strlen(reason) > 123) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reason länger als 123 Bytes");
    pump(ws);
    if (ws->state == NHAL_WS_CONNECTING) {
        drop_socket(ws, 1006);
        return nhal_status_ok();
    }
    if (ws->state != NHAL_WS_OPEN) return nhal_status_ok();
    send_close(ws, code ? code : 1000, reason);
    ws->state = NHAL_WS_CLOSING;
    flush_out(ws);
    return nhal_status_ok();
}

static uint16_t ws_close_code(nhal_ws* ws) { return ws ? ws->code : 0; }

static void ws_destroy(nhal_ws* ws) {
    if (!ws) return;
    if (ws->tls) tls_free(ws->tls);
    if (ws->fd != BAD_SOCK) sock_close(ws->fd);
    while (ws->head) {
        msg* m = ws->head;
        ws->head = m->next;
        if (m->data) g_alloc->free(g_alloc->user, m->data, m->size);
        g_alloc->free(g_alloc->user, m, sizeof *m);
    }
    buf_free(&ws->out);
    buf_free(&ws->in);
    buf_free(&ws->frag);
    g_alloc->free(g_alloc->user, ws, sizeof *ws);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    (void)net_error;
    (void)to_sockaddr;
    (void)from_sockaddr;
    (void)nhal_net_parse_address;
    (void)nhal_net_format_address;
#if defined(_WIN32)
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "WSAStartup fehlgeschlagen");
    g_wsa = true;
#endif
    return nhal_status_ok();
}

static void feature_shutdown(void) {
#if defined(_WIN32)
    if (g_wsa) WSACleanup();
    g_wsa = false;
#endif
    g_alloc = NULL;
}

static const nhal_net_websocket_v1 table = {
    sizeof(nhal_net_websocket_v1), ws_connect, ws_state, ws_send, ws_recv, ws_wait, ws_close, ws_close_code, ws_destroy,
    ws_connect_ex,
};

const nhal_feature_impl nhal_impl_net_websocket = { 1u, feature_init, feature_shutdown, &table };
