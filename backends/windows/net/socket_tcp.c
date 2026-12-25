/*
 * net.socket_tcp – Windows (Winsock 2), nicht blockierend.
 *
 * Unterschiede zu POSIX, die NHAL angleicht:
 *   - SO_REUSEADDR erlaubt unter Windows, einen aktiven Port zu kapern; NHAL
 *     setzt stattdessen SO_EXCLUSIVEADDRUSE. TIME_WAIT blockiert unter Windows
 *     ohnehin keinen neuen Server.
 *   - Kein SIGPIPE unter Windows; Schreiben auf eine geschlossene Verbindung
 *     liefert WSAECONNRESET bzw. WSAESHUTDOWN → NHAL_ERR_UNAVAILABLE.
 */
#include "windows/net/address.h"

#include "nhal/features/net/socket_tcp.h"

struct nhal_tcp_socket {
    SOCKET fd; /* muss das erste Element bleiben: net.poll liest es */
    bool server;
    bool connecting;
    nhal_status failed;
    nhal_net_family family;
};

static const nhal_allocator* g_alloc = NULL;
static bool g_wsa;

static nhal_status make_fd(nhal_net_family family, SOCKET* out) {
    const SOCKET fd = socket(family == NHAL_NET_IPV4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return net_error(WSAGetLastError());
    if (family == NHAL_NET_IPV6) {
        const DWORD one = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&one, sizeof one);
    }
    u_long nonblocking = 1;
    ioctlsocket(fd, FIONBIO, &nonblocking);
    *out = fd;
    return nhal_status_ok();
}

static nhal_tcp_socket* wrap(SOCKET fd, bool server, nhal_net_family family) {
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
    SOCKET fd;
    nhal_status s = make_fd(bind_to->family, &fd);
    if (s.code) return s;
    const DWORD one = 1;
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one);
    struct sockaddr_storage ss;
    const int len = to_sockaddr(bind_to, &ss);
    if (bind(fd, (const struct sockaddr*)&ss, len) != 0 ||
        listen(fd, backlog ? (int)(backlog > 4096u ? 4096u : backlog) : SOMAXCONN) != 0) {
        s = net_error(WSAGetLastError());
        closesocket(fd);
        return s;
    }
    if (!(*out = wrap(fd, true, bind_to->family))) {
        closesocket(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    return nhal_status_ok();
}

static nhal_status tcp_accept(nhal_tcp_socket* srv, nhal_tcp_socket** out, nhal_net_address* peer) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!srv || !srv->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "accept braucht einen Server");
    struct sockaddr_storage ss;
    int len = (int)sizeof ss;
    const SOCKET fd = accept(srv->fd, (struct sockaddr*)&ss, &len);
    if (fd == INVALID_SOCKET) {
        const int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAECONNRESET) return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
        return net_error(e);
    }
    u_long nonblocking = 1;
    ioctlsocket(fd, FIONBIO, &nonblocking);
    if (!(*out = wrap(fd, false, srv->family))) {
        closesocket(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verbindung");
    }
    if (peer) from_sockaddr(&ss, peer);
    return nhal_status_ok();
}

static nhal_status tcp_connect(const nhal_net_address* to, nhal_tcp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!valid_family(to) || !to->port) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zieladresse fehlt, ungültige Familie oder Port 0");
    SOCKET fd;
    nhal_status s = make_fd(to->family, &fd);
    if (s.code) return s;
    struct sockaddr_storage ss;
    const int len = to_sockaddr(to, &ss);
    const int r = connect(fd, (const struct sockaddr*)&ss, len);
    const int e = r != 0 ? WSAGetLastError() : 0;
    const bool pending = r != 0 && (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY);
    if (r != 0 && !pending) {
        closesocket(fd);
        return net_error(e);
    }
    nhal_tcp_socket* sock = wrap(fd, false, to->family);
    if (!sock) {
        closesocket(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verbindung");
    }
    sock->connecting = pending;
    *out = sock;
    return nhal_status_ok();
}

/* Laufenden Aufbau abschließen: WSAPoll meldet Erfolg (POLLWRNORM) bzw. Fehler (POLLERR/POLLHUP). */
static void settle(nhal_tcp_socket* s, int timeout_ms) {
    if (!s->connecting) return;
    WSAPOLLFD p = { s->fd, POLLWRNORM, 0 };
    if (WSAPoll(&p, 1, timeout_ms) <= 0) return;
    s->connecting = false;
    if (p.revents & (POLLERR | POLLHUP)) {
        int err = 0, len = (int)sizeof err;
        getsockopt(s->fd, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
        s->failed = net_error(err ? err : WSAECONNREFUSED);
    }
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
    const int n = send(s->fd, (const char*)data, size > 0x7fffffffu ? 0x7fffffff : (int)size, 0);
    if (n == SOCKET_ERROR) {
        const int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Sendepuffer voll – später erneut");
        return net_error(e);
    }
    if (sent) *sent = (size_t)n;
    return nhal_status_ok();
}

static nhal_status tcp_recv(nhal_tcp_socket* s, void* buf, size_t cap, size_t* got) {
    if (got) *got = 0;
    if (!buf || !cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer fehlt");
    nhal_status st = tcp_connected(s);
    if (st.code) return st;
    const int n = recv(s->fd, (char*)buf, cap > 0x7fffffffu ? 0x7fffffff : (int)cap, 0);
    if (n == SOCKET_ERROR) {
        const int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
        return net_error(e);
    }
    if (n == 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen");
    if (got) *got = (size_t)n;
    return nhal_status_ok();
}

static nhal_status tcp_shutdown_send(nhal_tcp_socket* s) {
    nhal_status st = tcp_connected(s);
    if (st.code) return st;
    if (shutdown(s->fd, SD_SEND) != 0) return net_error(WSAGetLastError());
    return nhal_status_ok();
}

static nhal_status tcp_wait(nhal_tcp_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !events || (events & ~(uint32_t)(NHAL_TCP_READABLE | NHAL_TCP_WRITABLE)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder Ereignisse fehlen");
    WSAPOLLFD p = { s->fd, 0, 0 };
    if (events & NHAL_TCP_READABLE) p.events |= POLLRDNORM;
    if (events & NHAL_TCP_WRITABLE) p.events |= POLLWRNORM;
    const uint64_t ms = timeout_ns == UINT64_MAX ? UINT64_MAX : (timeout_ns + 999999u) / 1000000u;
    const int r = WSAPoll(&p, 1, ms > 0x7fffffffu ? -1 : (int)ms);
    if (r == SOCKET_ERROR) return net_error(WSAGetLastError());
    if (r == 0) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
    uint32_t got = 0;
    if ((p.revents & (POLLRDNORM | POLLHUP | POLLERR)) && (events & NHAL_TCP_READABLE)) got |= NHAL_TCP_READABLE;
    if ((p.revents & (POLLWRNORM | POLLHUP | POLLERR)) && (events & NHAL_TCP_WRITABLE)) got |= NHAL_TCP_WRITABLE;
    if (s->connecting && (p.revents & (POLLWRNORM | POLLHUP | POLLERR))) settle(s, 0);
    if (!got) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
    if (ready) *ready = got;
    return nhal_status_ok();
}

static nhal_status tcp_local_address(nhal_tcp_socket* s, nhal_net_address* out) {
    if (!s || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder out fehlt");
    struct sockaddr_storage ss;
    int len = (int)sizeof ss;
    if (getsockname(s->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(WSAGetLastError());
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static nhal_status tcp_peer_address(nhal_tcp_socket* s, nhal_net_address* out) {
    if (!s || !out || s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Verbindung oder out fehlt");
    struct sockaddr_storage ss;
    int len = (int)sizeof ss;
    if (getpeername(s->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(WSAGetLastError());
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static nhal_status tcp_set_nodelay(nhal_tcp_socket* s, bool on) {
    if (!s || s->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Verbindung");
    const DWORD v = on ? 1u : 0u;
    if (setsockopt(s->fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&v, sizeof v) != 0) return net_error(WSAGetLastError());
    return nhal_status_ok();
}

static void tcp_close(nhal_tcp_socket* s) {
    if (!s) return;
    closesocket(s->fd);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "WSAStartup fehlgeschlagen");
    g_wsa = true;
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    if (g_wsa) WSACleanup();
    g_wsa = false;
    g_alloc = NULL;
}

static const nhal_net_socket_tcp_v1 table = {
    sizeof(nhal_net_socket_tcp_v1), nhal_net_parse_address, nhal_net_format_address,
    tcp_listen, tcp_accept, tcp_connect, tcp_connected, tcp_send, tcp_recv, tcp_shutdown_send, tcp_wait,
    tcp_local_address, tcp_peer_address, tcp_set_nodelay, tcp_close,
};

const nhal_feature_impl nhal_impl_net_socket_tcp = { 1u, feature_init, feature_shutdown, &table };
