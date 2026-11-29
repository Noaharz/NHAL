/*
 * Gemeinsame Teile der Winsock-Backends (intern): Fehler, sockaddr, Adressen
 * als Text und WSAStartup. Jede Quelldatei bekommt ihre eigene Kopie (static).
 */
#ifndef NHAL_WINDOWS_NET_ADDRESS_H
#define NHAL_WINDOWS_NET_ADDRESS_H

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include "nhal/features/net/address.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

static nhal_status net_error(int err) {
    switch (err) {
        case WSAEADDRINUSE: return nhal_status_error(NHAL_ERR_BUSY, "Adresse bzw. Port ist schon belegt");
        case WSAEADDRNOTAVAIL: return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Adresse gehört nicht zu diesem Rechner");
        case WSAEACCES: return nhal_status_error(NHAL_ERR_IO, "Zugriff verweigert (Port oder Broadcast)");
        case WSAEWOULDBLOCK: return nhal_status_error(NHAL_ERR_BUSY, "Sendepuffer ist voll");
        case WSAEMSGSIZE: return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Datagramm ist zu groß");
        case WSAENETUNREACH:
        case WSAEHOSTUNREACH: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Ziel ist nicht erreichbar");
        case WSAEAFNOSUPPORT: return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Adressfamilie wird nicht unterstützt");
        case WSAEMFILE: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zu viele offene Sockets");
        case WSAENOBUFS: return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
        case WSAECONNREFUSED: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung abgelehnt");
        case WSAETIMEDOUT: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zeitüberschreitung beim Verbinden");
        case WSAECONNRESET:
        case WSAECONNABORTED:
        case WSAENOTCONN:
        case WSAESHUTDOWN: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen");
        default: return nhal_status_error(NHAL_ERR_IO, "Netzwerkfehler");
    }
}

static int to_sockaddr(const nhal_net_address* a, struct sockaddr_storage* ss) {
    memset(ss, 0, sizeof *ss);
    if (a->family == NHAL_NET_IPV4) {
        struct sockaddr_in* in = (struct sockaddr_in*)ss;
        in->sin_family = AF_INET;
        in->sin_port = htons(a->port);
        memcpy(&in->sin_addr, a->bytes, 4);
        return (int)sizeof *in;
    }
    struct sockaddr_in6* in6 = (struct sockaddr_in6*)ss;
    in6->sin6_family = AF_INET6;
    in6->sin6_port = htons(a->port);
    memcpy(&in6->sin6_addr, a->bytes, 16);
    return (int)sizeof *in6;
}

static void from_sockaddr(const struct sockaddr_storage* ss, nhal_net_address* a) {
    memset(a, 0, sizeof *a);
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in* in = (const struct sockaddr_in*)ss;
        a->family = NHAL_NET_IPV4;
        a->port = ntohs(in->sin_port);
        memcpy(a->bytes, &in->sin_addr, 4);
    } else {
        const struct sockaddr_in6* in6 = (const struct sockaddr_in6*)ss;
        a->family = NHAL_NET_IPV6;
        a->port = ntohs(in6->sin6_port);
        memcpy(a->bytes, &in6->sin6_addr, 16);
    }
}

static bool parse_port(const char* s, uint16_t* port) {
    if (!*s) return false;
    unsigned long v = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return false;
        v = v * 10u + (unsigned long)(*s - '0');
        if (v > 65535u) return false;
    }
    *port = (uint16_t)v;
    return true;
}

static nhal_status nhal_net_parse_address(const char* text, nhal_net_address* out) {
    static const nhal_status bad = { NHAL_ERR_INVALID_ARGUMENT, NHAL_FEATURE_NONE,
                                     "Adresse muss die Form 1.2.3.4:port oder [::1]:port haben" };
    if (!text || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "text oder out ist NULL");
    char host[64];
    const char* port;
    memset(out, 0, sizeof *out);
    if (text[0] == '[') {
        const char* end = strchr(text, ']');
        if (!end || end[1] != ':' || (size_t)(end - text - 1) >= sizeof host) return bad;
        memcpy(host, text + 1, (size_t)(end - text - 1));
        host[end - text - 1] = '\0';
        port = end + 2;
        if (inet_pton(AF_INET6, host, out->bytes) != 1) return bad;
        out->family = NHAL_NET_IPV6;
    } else {
        const char* colon = strrchr(text, ':');
        if (!colon || (size_t)(colon - text) >= sizeof host) return bad;
        memcpy(host, text, (size_t)(colon - text));
        host[colon - text] = '\0';
        port = colon + 1;
        if (inet_pton(AF_INET, host, out->bytes) != 1) return bad;
        out->family = NHAL_NET_IPV4;
    }
    if (!parse_port(port, &out->port)) return bad;
    return nhal_status_ok();
}

static size_t nhal_net_format_address(const nhal_net_address* a, char* buf, size_t capacity) {
    char host[INET6_ADDRSTRLEN];
    if (!a || !buf || capacity == 0) return 0;
    const int af = a->family == NHAL_NET_IPV4 ? AF_INET : AF_INET6;
    if (!inet_ntop(af, a->bytes, host, sizeof host)) host[0] = '\0';
    const int n = a->family == NHAL_NET_IPV4 ? snprintf(buf, capacity, "%s:%u", host, (unsigned)a->port)
                                             : snprintf(buf, capacity, "[%s]:%u", host, (unsigned)a->port);
    if (n < 0) return 0;
    return (size_t)n < capacity ? (size_t)n : capacity - 1;
}

#endif /* NHAL_WINDOWS_NET_ADDRESS_H */
