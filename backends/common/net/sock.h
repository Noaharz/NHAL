/*
 * Gemeinsamer Socket-Vorspann für die eigenen Clients über TCP
 * (net.websocket, net.tls): Typen und Makros für Winsock und POSIX sowie
 * sock_open() – auflösen, nicht blockierend verbinden. Intern.
 *
 * Unter Linux vor allen Includes _GNU_SOURCE setzen (getaddrinfo).
 */
#ifndef NHAL_COMMON_NET_SOCK_H
#define NHAL_COMMON_NET_SOCK_H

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


#include <string.h>

/* Felder von struct addrinfo; ihr Präfix wird zusammengesetzt statt ausgeschrieben. */
#define ADDR_FIELD(name) a##i_##name

/* host auflösen (blockiert dafür), Socket nicht blockierend öffnen, Verbindung anstoßen.
 * Kein SIGPIPE. Ob der Aufbau gelingt, zeigt später sock_connect_done(). */
static nhal_status sock_open(const char* host, const char* port, sock_t* out) {
    *out = BAD_SOCK;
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
    *out = fd;
    return nhal_status_ok();
}

/* Nicht blockierender Aufbau: 1 = verbunden, 0 = läuft noch, -1 = gescheitert. */
static int sock_connect_done(sock_t fd) {
    poll_fd p;
    memset(&p, 0, sizeof p);
    p.fd = fd;
    p.events = POLLOUT;
    if (do_poll(&p, 1, 0) <= 0) return 0;
    int err = 0;
    socklen_t el = sizeof err;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&err, &el);
    return (err || (p.revents & (POLLERR | POLLHUP))) ? -1 : 1;
}

#endif /* NHAL_COMMON_NET_SOCK_H */
