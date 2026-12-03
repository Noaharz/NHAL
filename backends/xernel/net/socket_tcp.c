/*
 * net.socket_tcp – Xernel (ab 0.42.0) über die Sockets von xlibc, die der
 * Netz-Server von Xernel bedient.
 *
 * Unterschiede, die NHAL beschreibt statt versteckt:
 *   - Nur Clients über IPv4: listen/accept liefern NHAL_ERR_UNSUPPORTED,
 *     IPv6-Adressen ebenso (Xernel kennt beides noch nicht).
 *   - connect() wartet, bis die Verbindung steht (oder scheitert); danach
 *     meldet connected() sofort NHAL_OK.
 *   - send() kehrt zurück, wenn die Gegenstelle die Daten bestätigt hat; es
 *     schickt immer alles (bis 1 MiB je Aufruf).
 *   - recv() und wait() lesen mit kurzer Frist (1 ms bzw. bis zum Zeitlimit)
 *     in einen Vorlesepuffer; Xernel hat noch kein nicht blockierendes recv
 *     und kein poll.
 *   - local_address() kennt nur die IPv4-Adresse des Rechners, nicht den Port.
 *   - set_nodelay und shutdown_send gibt es nicht (UNSUPPORTED).
 */
#include "nhal/features/net/socket_tcp.h"
#include "nhal/nhal_backend.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

enum { AHEAD = 4096, SEND_MAX = 1u << 20 };

struct nhal_tcp_socket {
    int fd;
    nhal_net_address peer;
    unsigned char ahead[AHEAD];
    size_t off, len;
    bool eof;
};

static const nhal_allocator* g_alloc;

static nhal_status net_error(int err) {
    switch (err) {
    case ECONNREFUSED: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung abgelehnt");
    case ETIMEDOUT: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zeitüberschreitung beim Verbinden");
    case EHOSTUNREACH: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Ziel ist nicht erreichbar");
    case ECONNRESET:
    case ENOTCONN: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen");
    case ENOSYS: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Netz-Server erreichbar");
    case EAFNOSUPPORT: return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt nur IPv4");
    case ENOMEM: return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    default: return nhal_status_error(NHAL_ERR_IO, "Netzwerkfehler");
    }
}

/* ── Adressen (nur IPv4) ───────────────────────────────────────────────── */

static bool parse_u(const char* s, size_t n, unsigned max, unsigned* out) {
    if (!n || n > 5) return false;
    unsigned v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (unsigned)(s[i] - '0');
    }
    if (v > max) return false;
    *out = v;
    return true;
}

static nhal_status parse_address(const char* text, nhal_net_address* out) {
    if (!text || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "text oder out ist NULL");
    memset(out, 0, sizeof *out);
    if (text[0] == '[') return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    const char* p = text;
    for (int i = 0; i < 4; ++i) {
        const char* end = p;
        while (*end >= '0' && *end <= '9') ++end;
        unsigned v = 0;
        if (!parse_u(p, (size_t)(end - p), 255u, &v) || *end != (i < 3 ? '.' : ':'))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Adresse muss die Form 1.2.3.4:port haben");
        out->bytes[i] = (uint8_t)v;
        p = end + 1;
    }
    unsigned port = 0;
    if (!parse_u(p, strlen(p), 65535u, &port))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Adresse muss die Form 1.2.3.4:port haben");
    out->family = NHAL_NET_IPV4;
    out->port = (uint16_t)port;
    return nhal_status_ok();
}

static size_t format_address(const nhal_net_address* a, char* buf, size_t cap) {
    if (!a || !buf || !cap) return 0;
    const int n = a->family == NHAL_NET_IPV4
                      ? snprintf(buf, cap, "%u.%u.%u.%u:%u", a->bytes[0], a->bytes[1], a->bytes[2], a->bytes[3], a->port)
                      : snprintf(buf, cap, "[?]:%u", a->port);
    if (n < 0) return 0;
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

/* ── Sockets ───────────────────────────────────────────────────────────── */

static nhal_status tcp_listen(const nhal_net_address* bind, uint32_t backlog, nhal_tcp_socket** server) {
    (void)bind, (void)backlog;
    if (server) *server = NULL;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kann noch keine Verbindungen annehmen (kein listen)");
}

static nhal_status tcp_accept(nhal_tcp_socket* server, nhal_tcp_socket** c, nhal_net_address* peer) {
    (void)server, (void)peer;
    if (c) *c = NULL;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kann noch keine Verbindungen annehmen (kein accept)");
}

static void set_timeout(int fd, uint64_t ms) {
    struct timeval tv;
    tv.tv_sec = (long)(ms / 1000u);
    tv.tv_usec = (long)((ms % 1000u) * 1000u);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

static nhal_status tcp_connect(const nhal_net_address* to, nhal_tcp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "connection ist NULL");
    *out = NULL;
    if (!to || (to->family != NHAL_NET_IPV4 && to->family != NHAL_NET_IPV6))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zieladresse fehlt oder hat keine gültige Familie");
    if (to->family == NHAL_NET_IPV6) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return net_error(errno);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(to->port);
    memcpy(&sa.sin_addr, to->bytes, 4);
    if (connect(fd, (const struct sockaddr*)&sa, sizeof sa) != 0) {
        const nhal_status s = net_error(errno);
        close(fd);
        return s;
    }
    nhal_tcp_socket* t = (nhal_tcp_socket*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tcp_socket));
    if (!t) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    memset(t, 0, sizeof *t);
    t->fd = fd;
    t->peer = *to;
    *out = t;
    return nhal_status_ok();
}

static nhal_status tcp_connected(nhal_tcp_socket* s) {
    return s ? nhal_status_ok() : nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket ist NULL");
}

static nhal_status tcp_send(nhal_tcp_socket* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (!s || !sent || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, data oder sent fehlt");
    const unsigned char* p = (const unsigned char*)data;
    size_t done = 0;
    if (size > SEND_MAX) size = SEND_MAX;
    while (done < size) {
        const ssize_t n = send(s->fd, p + done, size - done, 0);
        if (n < 0) {
            if (done) break;
            return net_error(errno);
        }
        if (n == 0) break;
        done += (size_t)n;
    }
    *sent = done;
    return nhal_status_ok();
}

/* Liest mit Frist (ms, mindestens 1) in den Vorlesepuffer. true = Daten oder Ende. */
static bool fill(nhal_tcp_socket* s, uint64_t ms, nhal_status* err) {
    if (s->len || s->eof) return true;
    set_timeout(s->fd, ms ? ms : 1u);
    const ssize_t n = recv(s->fd, s->ahead, AHEAD, 0);
    if (n > 0) {
        s->off = 0;
        s->len = (size_t)n;
        return true;
    }
    if (n == 0) {
        s->eof = true;
        return true;
    }
    if (errno == ETIMEDOUT || errno == EAGAIN) return false;
    *err = net_error(errno);
    s->eof = true;
    return true;
}

static nhal_status tcp_recv(nhal_tcp_socket* s, void* buffer, size_t cap, size_t* received) {
    if (received) *received = 0;
    if (!s || !received || (cap && !buffer)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, buffer oder received fehlt");
    if (!cap) return nhal_status_ok();
    nhal_status err = nhal_status_ok();
    if (!fill(s, 1, &err)) return nhal_status_error(NHAL_ERR_BUSY, "Gerade ist nichts da");
    if (err.code) return err;
    if (!s->len) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat geschlossen");
    const size_t n = s->len < cap ? s->len : cap;
    memcpy(buffer, s->ahead + s->off, n);
    s->off += n;
    s->len -= n;
    *received = n;
    return nhal_status_ok();
}

static nhal_status tcp_shutdown_send(nhal_tcp_socket* s) {
    (void)s;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kann eine Richtung nicht einzeln schließen");
}

static nhal_status tcp_wait(nhal_tcp_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !ready) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder ready fehlt");
    uint32_t r = 0;
    if (events & NHAL_TCP_WRITABLE) r |= NHAL_TCP_WRITABLE; /* send wartet selbst */
    if ((events & NHAL_TCP_READABLE) && !r) {
        uint64_t ms = timeout_ns / 1000000u;
        if (ms > 0xFFFFFFFFull) ms = 0xFFFFFFFFull;
        nhal_status err = nhal_status_ok();
        if (fill(s, ms, &err)) r |= NHAL_TCP_READABLE;
    } else if ((events & NHAL_TCP_READABLE) && (s->len || s->eof)) {
        r |= NHAL_TCP_READABLE;
    }
    *ready = r;
    return r ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
}

static nhal_status tcp_local(nhal_tcp_socket* s, nhal_net_address* out) {
    (void)s;
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    memset(out, 0, sizeof *out);
    out->family = NHAL_NET_IPV4;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel nennt den lokalen Port nicht");
}

static nhal_status tcp_peer(nhal_tcp_socket* s, nhal_net_address* out) {
    if (!s || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder out fehlt");
    *out = s->peer;
    return nhal_status_ok();
}

static nhal_status tcp_nodelay(nhal_tcp_socket* s, bool on) {
    (void)s, (void)on;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt TCP_NODELAY nicht");
}

static void tcp_close(nhal_tcp_socket* s) {
    if (!s) return;
    close(s->fd);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_net_socket_tcp_v1 table = {
    sizeof(nhal_net_socket_tcp_v1), parse_address, format_address, tcp_listen, tcp_accept, tcp_connect,
    tcp_connected, tcp_send, tcp_recv, tcp_shutdown_send, tcp_wait, tcp_local, tcp_peer, tcp_nodelay, tcp_close,
};

const nhal_feature_impl nhal_impl_net_socket_tcp = { 1u, feature_init, feature_shutdown, &table };
