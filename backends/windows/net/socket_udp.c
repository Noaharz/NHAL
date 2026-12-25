/*
 * net.socket_udp – Windows (Winsock 2), nicht blockierend.
 *
 * Unterschiede zu POSIX, die NHAL angleicht:
 *   - Ein zu kleiner Puffer meldet Winsock als WSAEMSGSIZE; NHAL liefert das
 *     Datagramm wie überall gekürzt mit truncated = true.
 *   - ICMP "Port nicht erreichbar" einer früheren Sendung würde jedes weitere
 *     Empfangen mit WSAECONNRESET abbrechen; SIO_UDP_CONNRESET schaltet das ab.
 */
#include "windows/net/address.h"

#include <mstcpip.h>

#include "nhal/features/net/socket_udp.h"

#include <stdio.h>
#include <string.h>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

struct nhal_udp_socket {
    SOCKET fd; /* muss das erste Element bleiben: net.poll liest es */
    nhal_net_family family;
};

static const nhal_allocator* g_alloc = NULL;
static bool g_wsa;

static nhal_status udp_open(const nhal_net_address* bind_to, nhal_udp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!bind_to || (bind_to->family != NHAL_NET_IPV4 && bind_to->family != NHAL_NET_IPV6))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bind-Adresse fehlt oder hat keine gültige Familie");
    const int af = bind_to->family == NHAL_NET_IPV4 ? AF_INET : AF_INET6;
    const SOCKET fd = socket(af, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == INVALID_SOCKET) return net_error(WSAGetLastError());
    if (af == AF_INET6) {
        const DWORD one = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&one, sizeof one);
    }
    u_long nonblocking = 1;
    ioctlsocket(fd, FIONBIO, &nonblocking);
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(fd, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &ret, NULL, NULL);
    struct sockaddr_storage ss;
    const int len = to_sockaddr(bind_to, &ss);
    if (bind(fd, (const struct sockaddr*)&ss, len) != 0) {
        const nhal_status s = net_error(WSAGetLastError());
        closesocket(fd);
        return s;
    }
    nhal_udp_socket* sock = (nhal_udp_socket*)g_alloc->alloc(g_alloc->user, sizeof *sock, _Alignof(nhal_udp_socket));
    if (!sock) {
        closesocket(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    sock->fd = fd;
    sock->family = bind_to->family;
    *out = sock;
    return nhal_status_ok();
}

static void udp_close(nhal_udp_socket* s) {
    if (!s) return;
    closesocket(s->fd);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status udp_local_address(nhal_udp_socket* s, nhal_net_address* out) {
    struct sockaddr_storage ss;
    int len = (int)sizeof ss;
    if (getsockname(s->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(WSAGetLastError());
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static nhal_status udp_send_to(nhal_udp_socket* s, const nhal_net_address* to, const void* data, size_t size) {
    if (!to || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "to oder data ist NULL");
    if (to->family != s->family) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zieladresse hat eine andere Familie als der Socket");
    if (size > 0x7fffffffu) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Datagramm ist zu groß");
    struct sockaddr_storage ss;
    const int len = to_sockaddr(to, &ss);
    const int n = sendto(s->fd, (const char*)data, (int)size, 0, (const struct sockaddr*)&ss, len);
    if (n == SOCKET_ERROR) return net_error(WSAGetLastError());
    if ((size_t)n != size) return nhal_status_error(NHAL_ERR_IO, "Datagramm wurde nur teilweise gesendet");
    return nhal_status_ok();
}

static nhal_status udp_recv_from(nhal_udp_socket* s, void* buf, size_t capacity, nhal_udp_datagram* out) {
    if (!out || (capacity && !buf)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "buf oder out ist NULL");
    memset(out, 0, sizeof *out);
    struct sockaddr_storage ss;
    int len = (int)sizeof ss;
    char dummy;
    WSABUF wb = { capacity ? (ULONG)(capacity > 0x7fffffffu ? 0x7fffffffu : capacity) : 1u, capacity ? (char*)buf : &dummy };
    DWORD got = 0, flags = 0;
    if (WSARecvFrom(s->fd, &wb, 1, &got, &flags, (struct sockaddr*)&ss, &len, NULL, NULL) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAECONNRESET) return nhal_status_ok(); /* nichts da */
        if (err != WSAEMSGSIZE) return net_error(err);
        out->truncated = true; /* Winsock füllt den Puffer und verwirft den Rest */
        got = wb.len;
    }
    out->received = true;
    out->size = capacity ? (size_t)got : 0u;
    if (!capacity && got) out->truncated = true;
    from_sockaddr(&ss, &out->from);
    return nhal_status_ok();
}

static nhal_status udp_wait(nhal_udp_socket* s, uint32_t timeout_ms, bool* readable) {
    WSAPOLLFD p = { s->fd, POLLRDNORM, 0 };
    const int r = WSAPoll(&p, 1, timeout_ms > 0x7fffffffu ? 0x7fffffff : (int)timeout_ms);
    if (r == SOCKET_ERROR) return net_error(WSAGetLastError());
    if (readable) *readable = r > 0 && (p.revents & (POLLRDNORM | POLLERR)) != 0;
    return nhal_status_ok();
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

static const nhal_net_socket_udp_v1 table = {
    sizeof(nhal_net_socket_udp_v1), nhal_net_parse_address, nhal_net_format_address, udp_open, udp_close,
    udp_local_address, udp_send_to, udp_recv_from, udp_wait,
};

const nhal_feature_impl nhal_impl_net_socket_udp = { 1u, feature_init, feature_shutdown, &table };
