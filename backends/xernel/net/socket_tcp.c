/*
 * net.socket_tcp – Xernel über die Sockets von xlibc, die der Netz-Server
 * von Xernel bedient (Clients ab 0.42.0, Server ab 0.49.0, poll und
 * shutdown ab 0.50.0).
 *
 * Unterschiede, die NHAL beschreibt statt versteckt:
 *   - Nur IPv4: IPv6-Adressen liefern NHAL_ERR_UNSUPPORTED (Adressen als
 *     Text gehen in beiden Familien).
 *   - connect() wartet, bis die Verbindung steht (oder scheitert); danach
 *     meldet connected() sofort NHAL_OK.
 *   - send() kehrt zurück, wenn die Gegenstelle die Daten bestätigt hat; es
 *     schickt immer alles (bis 1 MiB je Aufruf).
 *   - wait(…, NHAL_TCP_WRITABLE, …) meldet sofort bereit (send wartet selbst).
 *     Auf Lesbares wartet wait() mit einem recv bzw. accept mit Frist und
 *     hält das Ergebnis vor (geht ab 0.49, ohne poll).
 *   - Xernel sendet ohne Nagle: set_nodelay(true) ist ohne Wirkung und
 *     gelingt, set_nodelay(false) liefert NHAL_ERR_UNSUPPORTED.
 *   - listen(): höchstens 16 wartende Verbindungen; Xernel kennt kein
 *     TIME_WAIT, ein Port ist nach close() sofort wieder frei.
 */
#include "nhal/features/net/socket_tcp.h"
#include "xernel/net/address.h"

#include <fcntl.h>
#include <unistd.h>

enum { AHEAD = 4096, SEND_MAX = 1u << 20, BACKLOG_MAX = 16 };

struct nhal_tcp_socket {
    int fd;
    bool server;
    nhal_net_address peer;
    /* Server: in wait() angenommene Verbindung */
    int ready_fd;
    nhal_net_address ready_peer;
    /* Verbindung: Vorlesepuffer (für wait und das Ende) */
    unsigned char ahead[AHEAD];
    size_t off, len;
    bool eof;
    nhal_status eof_err;
};

static const nhal_allocator* g_alloc;

static nhal_tcp_socket* wrap(int fd, bool server, const nhal_net_address* peer) {
    nhal_tcp_socket* t = (nhal_tcp_socket*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tcp_socket));
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->fd = fd;
    t->server = server;
    t->ready_fd = -1;
    if (peer) t->peer = *peer;
    return t;
}

static nhal_status check_family(const nhal_net_address* a, const char* what) {
    if (!a || (a->family != NHAL_NET_IPV4 && a->family != NHAL_NET_IPV6))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, what);
    if (a->family == NHAL_NET_IPV6) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    return nhal_status_ok();
}

/* ── Server ────────────────────────────────────────────────────────────── */

static nhal_status tcp_listen(const nhal_net_address* bind_to, uint32_t backlog, nhal_tcp_socket** server) {
    if (!server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "server ist NULL");
    *server = NULL;
    nhal_status s = check_family(bind_to, "Bind-Adresse fehlt oder hat keine gültige Familie");
    if (s.code) return s;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return net_error(errno);
    struct sockaddr_in sa;
    to_sin(bind_to, &sa);
    const int bl = backlog == 0 || backlog > BACKLOG_MAX ? BACKLOG_MAX : (int)backlog;
    if (bind(fd, (const struct sockaddr*)&sa, sizeof sa) != 0 || listen(fd, bl) != 0 ||
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != 0) {
        s = net_error(errno);
        close(fd);
        return s;
    }
    nhal_tcp_socket* t = wrap(fd, true, NULL);
    if (!t) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    *server = t;
    return nhal_status_ok();
}

static nhal_status tcp_accept(nhal_tcp_socket* srv, nhal_tcp_socket** c, nhal_net_address* peer) {
    if (c) *c = NULL;
    if (!srv || !c) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Server oder connection fehlt");
    if (!srv->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket ist kein Server");
    nhal_net_address from;
    int fd = srv->ready_fd;
    if (fd >= 0) {
        from = srv->ready_peer;
        srv->ready_fd = -1;
    } else {
        struct sockaddr_in sa;
        socklen_t len = sizeof sa;
        fd = accept(srv->fd, (struct sockaddr*)&sa, &len); /* Server-Socket ist O_NONBLOCK */
        if (fd < 0) return errno == EAGAIN ? nhal_status_error(NHAL_ERR_BUSY, "Keine Verbindung wartet") : net_error(errno);
        from_sin(&sa, &from);
    }
    nhal_tcp_socket* t = wrap(fd, false, &from);
    if (!t) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    if (peer) *peer = from;
    *c = t;
    return nhal_status_ok();
}

/* ── Verbindungen ──────────────────────────────────────────────────────── */

static nhal_status tcp_connect(const nhal_net_address* to, nhal_tcp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "connection ist NULL");
    *out = NULL;
    nhal_status s = check_family(to, "Zieladresse fehlt oder hat keine gültige Familie");
    if (s.code) return s;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return net_error(errno);
    struct sockaddr_in sa;
    to_sin(to, &sa);
    if (connect(fd, (const struct sockaddr*)&sa, sizeof sa) != 0) {
        s = net_error(errno);
        close(fd);
        return s;
    }
    nhal_tcp_socket* t = wrap(fd, false, to);
    if (!t) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    *out = t;
    return nhal_status_ok();
}

static nhal_status tcp_connected(nhal_tcp_socket* s) {
    return s ? nhal_status_ok() : nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket ist NULL");
}

static nhal_status tcp_send(nhal_tcp_socket* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (!s || !sent || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, data oder sent fehlt");
    if (s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Auf einem Server-Socket wird nicht gesendet");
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

/* Liest in den Vorlesepuffer; ms = 0: nur nachsehen. true = Daten oder Ende. */
static bool fill(nhal_tcp_socket* s, uint64_t ms) {
    if (s->len || s->eof) return true;
    if (ms) set_timeout_ms(s->fd, ms);
    const ssize_t n = recv(s->fd, s->ahead, AHEAD, ms ? 0 : MSG_DONTWAIT);
    if (n > 0) {
        s->off = 0;
        s->len = (size_t)n;
        return true;
    }
    if (n < 0 && (errno == EAGAIN || errno == ETIMEDOUT)) return false;
    s->eof = true;
    s->eof_err = n == 0 ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat geschlossen") : net_error(errno);
    return true;
}

static nhal_status tcp_recv(nhal_tcp_socket* s, void* buffer, size_t cap, size_t* received) {
    if (received) *received = 0;
    if (!s || !received || (cap && !buffer)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, buffer oder received fehlt");
    if (s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Auf einem Server-Socket wird nicht gelesen");
    if (!cap) return nhal_status_ok();
    if (!fill(s, 0)) return nhal_status_error(NHAL_ERR_BUSY, "Gerade ist nichts da");
    if (!s->len) return s->eof_err;
    const size_t n = s->len < cap ? s->len : cap;
    memcpy(buffer, s->ahead + s->off, n);
    s->off += n;
    s->len -= n;
    *received = n;
    return nhal_status_ok();
}

static nhal_status tcp_shutdown_send(nhal_tcp_socket* s) {
    if (!s || s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket fehlt oder ist ein Server");
    return shutdown(s->fd, SHUT_WR) == 0 ? nhal_status_ok() : net_error(errno);
}

/* Server: nimmt mit Frist eine Verbindung vorab an. true = eine da. */
static bool take(nhal_tcp_socket* srv, uint64_t ms, nhal_status* err) {
    if (srv->ready_fd >= 0) return true;
    struct sockaddr_in sa;
    socklen_t len = sizeof sa;
    int fd = accept(srv->fd, (struct sockaddr*)&sa, &len);
    if (fd < 0 && errno == EAGAIN && ms) {
        /* blockierend mit Frist, danach wieder ohne Warten */
        fcntl(srv->fd, F_SETFL, fcntl(srv->fd, F_GETFL, 0) & ~O_NONBLOCK);
        set_timeout_ms(srv->fd, ms);
        len = sizeof sa;
        fd = accept(srv->fd, (struct sockaddr*)&sa, &len);
        const int e = errno;
        fcntl(srv->fd, F_SETFL, fcntl(srv->fd, F_GETFL, 0) | O_NONBLOCK);
        errno = e;
    }
    if (fd < 0) {
        if (errno != EAGAIN && errno != ETIMEDOUT) *err = net_error(errno);
        return false;
    }
    srv->ready_fd = fd;
    from_sin(&sa, &srv->ready_peer);
    return true;
}

static nhal_status tcp_wait(nhal_tcp_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !ready) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder ready fehlt");
    uint64_t ms = (timeout_ns + 999999u) / 1000000u;
    if (ms > 0xFFFFFFFFull) ms = 0xFFFFFFFFull;
    uint32_t r = 0;
    nhal_status err = nhal_status_ok();
    if (s->server) {
        if ((events & NHAL_TCP_READABLE) && take(s, ms, &err)) r |= NHAL_TCP_READABLE;
        if (err.code) return err;
    } else {
        if (events & NHAL_TCP_WRITABLE) r |= NHAL_TCP_WRITABLE; /* send wartet selbst */
        if ((events & NHAL_TCP_READABLE) && fill(s, r ? 0 : ms)) r |= NHAL_TCP_READABLE;
    }
    *ready = r;
    return r ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
}

static nhal_status name_of(nhal_tcp_socket* s, bool peer, nhal_net_address* out) {
    if (!s || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder out fehlt");
    struct sockaddr_in sa;
    socklen_t len = sizeof sa;
    if ((peer ? getpeername : getsockname)(s->fd, (struct sockaddr*)&sa, &len) != 0) return net_error(errno);
    from_sin(&sa, out);
    return nhal_status_ok();
}

static nhal_status tcp_local(nhal_tcp_socket* s, nhal_net_address* out) { return name_of(s, false, out); }

static nhal_status tcp_peer(nhal_tcp_socket* s, nhal_net_address* out) {
    if (s && out && !s->server) {
        *out = s->peer;
        return nhal_status_ok();
    }
    return name_of(s, true, out);
}

static nhal_status tcp_nodelay(nhal_tcp_socket* s, bool on) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket ist NULL");
    return on ? nhal_status_ok() : nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel sendet immer ohne Nagle");
}

static void tcp_close(nhal_tcp_socket* s) {
    if (!s) return;
    if (s->ready_fd >= 0) close(s->ready_fd);
    close(s->fd);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_net_socket_tcp_v1 table = {
    sizeof(nhal_net_socket_tcp_v1), nhal_net_parse_address, nhal_net_format_address, tcp_listen, tcp_accept, tcp_connect,
    tcp_connected, tcp_send, tcp_recv, tcp_shutdown_send, tcp_wait, tcp_local, tcp_peer, tcp_nodelay, tcp_close,
};

const nhal_feature_impl nhal_impl_net_socket_tcp = { 1u, feature_init, feature_shutdown, &table };
