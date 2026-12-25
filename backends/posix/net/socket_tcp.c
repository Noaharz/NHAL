/*
 * net.socket_tcp – POSIX (macOS, Linux): BSD-Sockets, nicht blockierend.
 * Kein SIGPIPE: MSG_NOSIGNAL (Linux) bzw. SO_NOSIGPIPE (macOS).
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "nhal/features/net/socket_tcp.h"
#include "nhal/nhal_backend.h"
#include "posix/net/address.h"

#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <unistd.h>

struct nhal_tcp_socket {
    int fd; /* muss das erste Element bleiben: net.poll liest es */
    bool server;
    bool connecting; /* Aufbau läuft noch */
    nhal_status failed; /* Aufbau gescheitert (code != OK) */
    nhal_net_family family;
};

static const nhal_allocator* g_alloc = NULL;

static int send_flags(void) {
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

static nhal_status make_fd(nhal_net_family family, int* out) {
    const int fd = socket(family == NHAL_NET_IPV4 ? AF_INET : AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) return net_error(errno);
    const int one = 1;
    if (family == NHAL_NET_IPV6) setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    *out = fd;
    return nhal_status_ok();
}

static nhal_tcp_socket* wrap(int fd, bool server, nhal_net_family family) {
    nhal_tcp_socket* s = (nhal_tcp_socket*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_tcp_socket));
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->fd = fd;
    s->server = server;
    s->family = family;
    s->failed = nhal_status_ok();
    return s;
}

static bool valid_family(const nhal_net_address* a) {
    return a && (a->family == NHAL_NET_IPV4 || a->family == NHAL_NET_IPV6);
}

static nhal_status tcp_listen(const nhal_net_address* bind_to, uint32_t backlog, nhal_tcp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!valid_family(bind_to)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bind-Adresse fehlt oder hat keine gültige Familie");
    int fd;
    nhal_status s = make_fd(bind_to->family, &fd);
    if (s.code) return s;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); /* TIME_WAIT erlaubt, aktive Server nicht */
    struct sockaddr_storage ss;
    const socklen_t len = to_sockaddr(bind_to, &ss);
    if (bind(fd, (const struct sockaddr*)&ss, len) != 0 || listen(fd, backlog ? (int)(backlog > 4096u ? 4096u : backlog) : SOMAXCONN) != 0) {
        s = net_error(errno);
        close(fd);
        return s;
    }
    if (!(*out = wrap(fd, true, bind_to->family))) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    return nhal_status_ok();
}

static nhal_status tcp_accept(nhal_tcp_socket* srv, nhal_tcp_socket** out, nhal_net_address* peer) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!srv || !srv->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "accept braucht einen Server");
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    int fd;
    do {
        fd = accept(srv->fd, (struct sockaddr*)&ss, &len);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
        return net_error(errno);
    }
    const int one = 1;
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    (void)one;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); /* nicht auf allen Systemen geerbt */
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (!(*out = wrap(fd, false, srv->family))) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verbindung");
    }
    if (peer) from_sockaddr(&ss, peer);
    return nhal_status_ok();
}

static nhal_status tcp_connect(const nhal_net_address* to, nhal_tcp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!valid_family(to) || !to->port) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zieladresse fehlt, ungültige Familie oder Port 0");
    int fd;
    nhal_status s = make_fd(to->family, &fd);
    if (s.code) return s;
    struct sockaddr_storage ss;
    const socklen_t len = to_sockaddr(to, &ss);
    int r;
    do {
        r = connect(fd, (const struct sockaddr*)&ss, len);
    } while (r != 0 && errno == EINTR);
    const bool pending = r != 0 && (errno == EINPROGRESS || errno == EALREADY);
    if (r != 0 && !pending) {
        s = net_error(errno);
        close(fd);
        return s;
    }
    nhal_tcp_socket* sock = wrap(fd, false, to->family);
    if (!sock) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verbindung");
    }
    sock->connecting = pending;
    *out = sock;
    return nhal_status_ok();
}

/* Schließt einen laufenden Aufbau ab, sobald der Socket schreibbar ist. */
static void settle(nhal_tcp_socket* s, int timeout_ms) {
    if (!s->connecting) return;
    struct pollfd p = { s->fd, POLLOUT, 0 };
    int r;
    do {
        r = poll(&p, 1, timeout_ms);
    } while (r < 0 && errno == EINTR);
    if (r <= 0) return;
    int err = 0;
    socklen_t len = sizeof err;
    getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &err, &len);
    s->connecting = false;
    if (err) s->failed = net_error(err);
}

static nhal_status tcp_connected(nhal_tcp_socket* s) {
    if (!s || s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Verbindung");
    settle(s, 0);
    if (s->connecting) return nhal_status_error(NHAL_ERR_BUSY, "Verbindung wird noch aufgebaut");
    return s->failed;
}

static nhal_status tcp_send(nhal_tcp_socket* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (size && !data) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "data ist NULL");
    nhal_status st = tcp_connected(s);
    if (st.code) return st;
    if (!size) return nhal_status_ok();
    ssize_t n;
    do {
        n = send(s->fd, data, size, send_flags());
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Sendepuffer voll – später erneut");
        return net_error(errno);
    }
    if (sent) *sent = (size_t)n;
    return nhal_status_ok();
}

static nhal_status tcp_recv(nhal_tcp_socket* s, void* buf, size_t cap, size_t* got) {
    if (got) *got = 0;
    if (!buf || !cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer fehlt");
    nhal_status st = tcp_connected(s);
    if (st.code) return st;
    ssize_t n;
    do {
        n = recv(s->fd, buf, cap, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
        return net_error(errno);
    }
    if (n == 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen");
    if (got) *got = (size_t)n;
    return nhal_status_ok();
}

static nhal_status tcp_shutdown_send(nhal_tcp_socket* s) {
    nhal_status st = tcp_connected(s);
    if (st.code) return st;
    if (shutdown(s->fd, SHUT_WR) != 0) return net_error(errno);
    return nhal_status_ok();
}

static nhal_status tcp_wait(nhal_tcp_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !events || (events & ~(uint32_t)(NHAL_TCP_READABLE | NHAL_TCP_WRITABLE)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder Ereignisse fehlen");
    struct pollfd p = { s->fd, 0, 0 };
    if (events & NHAL_TCP_READABLE) p.events |= POLLIN;
    if (events & NHAL_TCP_WRITABLE) p.events |= POLLOUT;
    const uint64_t ms = timeout_ns == UINT64_MAX ? UINT64_MAX : (timeout_ns + 999999u) / 1000000u;
    int r;
    do {
        r = poll(&p, 1, ms > 0x7fffffffu ? -1 : (int)ms);
    } while (r < 0 && errno == EINTR);
    if (r < 0) return net_error(errno);
    if (r == 0) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
    uint32_t got = 0;
    if ((p.revents & (POLLIN | POLLHUP | POLLERR)) && (events & NHAL_TCP_READABLE)) got |= NHAL_TCP_READABLE;
    if ((p.revents & (POLLOUT | POLLHUP | POLLERR)) && (events & NHAL_TCP_WRITABLE)) got |= NHAL_TCP_WRITABLE;
    if (s->connecting && (p.revents & (POLLOUT | POLLHUP | POLLERR))) settle(s, 0);
    if (!got) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
    if (ready) *ready = got;
    return nhal_status_ok();
}

static nhal_status tcp_local_address(nhal_tcp_socket* s, nhal_net_address* out) {
    if (!s || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder out fehlt");
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getsockname(s->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(errno);
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static nhal_status tcp_peer_address(nhal_tcp_socket* s, nhal_net_address* out) {
    if (!s || !out || s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Verbindung oder out fehlt");
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getpeername(s->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(errno);
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static nhal_status tcp_set_nodelay(nhal_tcp_socket* s, bool on) {
    if (!s || s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Verbindung");
    const int v = on ? 1 : 0;
    if (setsockopt(s->fd, IPPROTO_TCP, TCP_NODELAY, &v, sizeof v) != 0) return net_error(errno);
    return nhal_status_ok();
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
    sizeof(nhal_net_socket_tcp_v1), nhal_net_parse_address, nhal_net_format_address,
    tcp_listen, tcp_accept, tcp_connect, tcp_connected, tcp_send, tcp_recv, tcp_shutdown_send, tcp_wait,
    tcp_local_address, tcp_peer_address, tcp_set_nodelay, tcp_close,
};

const nhal_feature_impl nhal_impl_net_socket_tcp = { 1u, feature_init, feature_shutdown, &table };
