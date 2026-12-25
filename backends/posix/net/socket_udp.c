/*
 * net.socket_udp – POSIX (macOS, Linux): BSD-Sockets, nicht blockierend.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "nhal/features/net/socket_udp.h"
#include "nhal/nhal_backend.h"
#include "posix/net/address.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct nhal_udp_socket {
    int fd; /* muss das erste Element bleiben: net.poll liest es */
    nhal_net_family family;
};

static const nhal_allocator* g_alloc = NULL;

static nhal_status udp_open(const nhal_net_address* bind_to, nhal_udp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!bind_to || (bind_to->family != NHAL_NET_IPV4 && bind_to->family != NHAL_NET_IPV6)) {
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bind-Adresse fehlt oder hat keine gültige Familie");
    }
    const int af = bind_to->family == NHAL_NET_IPV4 ? AF_INET : AF_INET6;
    const int fd = socket(af, SOCK_DGRAM, 0);
    if (fd < 0) return net_error(errno);
    const int one = 1;
    if (af == AF_INET6) setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    const int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct sockaddr_storage ss;
    const socklen_t len = to_sockaddr(bind_to, &ss);
    if (bind(fd, (const struct sockaddr*)&ss, len) != 0) {
        const nhal_status s = net_error(errno);
        close(fd);
        return s;
    }
    nhal_udp_socket* sock = (nhal_udp_socket*)g_alloc->alloc(g_alloc->user, sizeof *sock, _Alignof(nhal_udp_socket));
    if (!sock) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    sock->fd = fd;
    sock->family = bind_to->family;
    *out = sock;
    return nhal_status_ok();
}

static void udp_close(nhal_udp_socket* s) {
    if (!s) return;
    close(s->fd);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status udp_local_address(nhal_udp_socket* s, nhal_net_address* out) {
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getsockname(s->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(errno);
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static nhal_status udp_send_to(nhal_udp_socket* s, const nhal_net_address* to, const void* data, size_t size) {
    if (!to || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "to oder data ist NULL");
    if (to->family != s->family) {
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zieladresse hat eine andere Familie als der Socket");
    }
    struct sockaddr_storage ss;
    const socklen_t len = to_sockaddr(to, &ss);
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    ssize_t n;
    do {
        n = sendto(s->fd, data, size, flags, (const struct sockaddr*)&ss, len);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return net_error(errno == EWOULDBLOCK ? EAGAIN : errno);
    if ((size_t)n != size) return nhal_status_error(NHAL_ERR_IO, "Datagramm wurde nur teilweise gesendet");
    return nhal_status_ok();
}

static nhal_status udp_recv_from(nhal_udp_socket* s, void* buf, size_t capacity, nhal_udp_datagram* out) {
    if (!out || (capacity && !buf)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "buf oder out ist NULL");
    memset(out, 0, sizeof *out);
    struct sockaddr_storage ss;
    struct iovec iov = { buf, capacity };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_name = &ss;
    msg.msg_namelen = sizeof ss;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    ssize_t n;
    do {
        n = recvmsg(s->fd, &msg, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_ok(); /* nichts da */
        /* ICMP "Port nicht erreichbar" einer früheren Sendung meldet das System
         * hier; das betrifft kein empfangenes Datagramm. */
        if (errno == ECONNREFUSED) return nhal_status_ok();
        return net_error(errno);
    }
    out->received = true;
    out->truncated = (msg.msg_flags & MSG_TRUNC) != 0;
    out->size = (size_t)n;
    from_sockaddr(&ss, &out->from);
    return nhal_status_ok();
}

static nhal_status udp_wait(nhal_udp_socket* s, uint32_t timeout_ms, bool* readable) {
    struct pollfd p = { s->fd, POLLIN, 0 };
    int r;
    do {
        r = poll(&p, 1, timeout_ms > 0x7fffffffu ? 0x7fffffff : (int)timeout_ms);
    } while (r < 0 && errno == EINTR);
    if (r < 0) return net_error(errno);
    if (readable) *readable = r > 0 && (p.revents & (POLLIN | POLLERR)) != 0;
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_net_socket_udp_v1 table = {
    sizeof(nhal_net_socket_udp_v1), nhal_net_parse_address, nhal_net_format_address, udp_open, udp_close,
    udp_local_address, udp_send_to, udp_recv_from, udp_wait,
};

const nhal_feature_impl nhal_impl_net_socket_udp = { 1u, feature_init, feature_shutdown, &table };
