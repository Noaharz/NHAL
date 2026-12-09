/*
 * Gemeinsame Teile der Xernel-Netz-Backends (intern): Fehler, sockaddr_in,
 * Adressen als Text. Jede Quelldatei bekommt ihre eigene Kopie (static).
 *
 * Xernel kennt nur IPv4-Sockets. Adressen als Text gehen trotzdem in beiden
 * Familien (IPv6 parst und schreibt NHAL selbst, xlibc kann es nicht), damit
 * parse_address/format_address überall gleich arbeiten.
 */
#ifndef NHAL_XERNEL_NET_ADDRESS_H
#define NHAL_XERNEL_NET_ADDRESS_H

#include "nhal/features/net/address.h"
#include "nhal/nhal_backend.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

static nhal_status net_error(int err) {
    switch (err) {
    case EADDRINUSE: return nhal_status_error(NHAL_ERR_BUSY, "Adresse bzw. Port ist schon belegt");
    case EADDRNOTAVAIL: return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Adresse gehört nicht zu diesem Rechner");
    case EAGAIN: return nhal_status_error(NHAL_ERR_BUSY, "Gerade geht nichts");
    case EMSGSIZE: return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Datagramm ist zu groß (Xernel: höchstens 1472 Bytes)");
    case ECONNREFUSED: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung abgelehnt");
    case ETIMEDOUT: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zeitüberschreitung beim Verbinden");
    case EHOSTUNREACH: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Ziel ist nicht erreichbar");
    case ECONNRESET:
    case EPIPE:
    case ENOTCONN: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen");
    case ENOSYS: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Netz-Server erreichbar");
    case EAFNOSUPPORT: return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt nur IPv4");
    case EMFILE: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zu viele offene Sockets");
    case ENOMEM: return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    default: return nhal_status_error(NHAL_ERR_IO, "Netzwerkfehler");
    }
}

static void to_sin(const nhal_net_address* a, struct sockaddr_in* sa) {
    memset(sa, 0, sizeof *sa);
    sa->sin_family = AF_INET;
    sa->sin_port = htons(a->port);
    memcpy(&sa->sin_addr, a->bytes, 4);
}

static void from_sin(const struct sockaddr_in* sa, nhal_net_address* a) {
    memset(a, 0, sizeof *a);
    a->family = NHAL_NET_IPV4;
    a->port = ntohs(sa->sin_port);
    memcpy(a->bytes, &sa->sin_addr, 4);
}

/* Zeitlimit für blockierende Aufrufe (recv, accept); 0 hieße bei Xernel „ewig“. */
static void set_timeout_ms(int fd, uint64_t ms) {
    if (!ms) ms = 1;
    struct timeval tv;
    tv.tv_sec = (long)(ms / 1000u);
    tv.tv_usec = (long)((ms % 1000u) * 1000u);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

/* ── Adressen als Text ─────────────────────────────────────────────────── */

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

static bool parse_v4(const char* s, size_t n, uint8_t out[4]) {
    size_t i = 0;
    for (int part = 0; part < 4; ++part) {
        unsigned v = 0, digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            v = v * 10u + (unsigned)(s[i++] - '0');
            if (++digits > 3 || v > 255u) return false;
        }
        if (!digits) return false;
        out[part] = (uint8_t)v;
        if (part < 3) {
            if (i >= n || s[i] != '.') return false;
            ++i;
        }
    }
    return i == n;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* IPv6 als Text (RFC 4291 2.2): Gruppen, einmal "::", am Ende auch a.b.c.d. */
static bool parse_v6(const char* s, size_t n, uint8_t out[16]) {
    uint16_t g[8];
    int count = 0, gap = -1;
    size_t i = 0;
    if (n >= 2 && s[0] == ':' && s[1] == ':') {
        gap = 0;
        i = 2;
    } else if (n && s[0] == ':') {
        return false;
    }
    while (i < n) {
        size_t start = i;
        unsigned v = 0;
        while (i < n && hex_digit(s[i]) >= 0 && i - start < 4) v = (v << 4) | (unsigned)hex_digit(s[i++]);
        if (i < n && s[i] == '.') { /* eingebettete IPv4-Adresse am Ende */
            if (count > 6) return false;
            uint8_t v4[4];
            if (!parse_v4(s + start, n - start, v4)) return false;
            g[count++] = (uint16_t)(v4[0] << 8 | v4[1]);
            g[count++] = (uint16_t)(v4[2] << 8 | v4[3]);
            i = n;
            break;
        }
        if (i == start || count == 8) return false;
        g[count++] = (uint16_t)v;
        if (i == n) break;
        if (s[i] != ':') return false;
        ++i;
        if (i < n && s[i] == ':') {
            if (gap >= 0) return false;
            gap = count;
            ++i;
        } else if (i == n) {
            return false; /* endet auf einem einzelnen ':' */
        }
    }
    if (gap < 0 ? count != 8 : count > 7) return false;
    memset(out, 0, 16);
    const int tail = gap < 0 ? 0 : count - gap;
    for (int k = 0; k < count; ++k) {
        const int pos = (gap < 0 || k < gap) ? k : 8 - tail + (k - gap);
        out[2 * pos] = (uint8_t)(g[k] >> 8);
        out[2 * pos + 1] = (uint8_t)g[k];
    }
    return true;
}

static nhal_status nhal_net_parse_address(const char* text, nhal_net_address* out) {
    static const nhal_status bad = { NHAL_ERR_INVALID_ARGUMENT, NHAL_FEATURE_NONE,
                                     "Adresse muss die Form 1.2.3.4:port oder [::1]:port haben" };
    if (!text || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "text oder out ist NULL");
    memset(out, 0, sizeof *out);
    if (text[0] == '[') {
        const char* end = strchr(text, ']');
        if (!end || end[1] != ':' || !parse_v6(text + 1, (size_t)(end - text - 1), out->bytes)) return bad;
        if (!parse_port(end + 2, &out->port)) return bad;
        out->family = NHAL_NET_IPV6;
        return nhal_status_ok();
    }
    const char* colon = strrchr(text, ':');
    if (!colon || !parse_v4(text, (size_t)(colon - text), out->bytes) || !parse_port(colon + 1, &out->port)) return bad;
    out->family = NHAL_NET_IPV4;
    return nhal_status_ok();
}

/* IPv6 nach RFC 5952: Kleinbuchstaben, längste Nullfolge (ab 2 Gruppen) als "::". */
static void format_v6(const uint8_t b[16], char* host, size_t cap) {
    uint16_t g[8];
    for (int i = 0; i < 8; ++i) g[i] = (uint16_t)(b[2 * i] << 8 | b[2 * i + 1]);
    int best = -1, best_len = 1;
    for (int i = 0; i < 8;) {
        int k = i;
        while (k < 8 && g[k] == 0) ++k;
        if (k - i > best_len) {
            best = i;
            best_len = k - i;
        }
        i = k > i ? k : i + 1;
    }
    size_t len = 0;
    host[0] = '\0';
    for (int i = 0; i < 8 && len < cap; ++i) {
        if (i == best) {
            len += (size_t)snprintf(host + len, cap - len, "::");
            i += best_len - 1;
            continue;
        }
        const bool sep = i > 0 && i != best + best_len;
        len += (size_t)snprintf(host + len, cap - len, sep ? ":%x" : "%x", (unsigned)g[i]);
    }
}

static size_t nhal_net_format_address(const nhal_net_address* a, char* buf, size_t capacity) {
    if (!a || !buf || !capacity) return 0;
    char host[48];
    int n;
    if (a->family == NHAL_NET_IPV4) {
        n = snprintf(buf, capacity, "%u.%u.%u.%u:%u", a->bytes[0], a->bytes[1], a->bytes[2], a->bytes[3],
                     (unsigned)a->port);
    } else {
        format_v6(a->bytes, host, sizeof host);
        n = snprintf(buf, capacity, "[%s]:%u", host, (unsigned)a->port);
    }
    if (n < 0) return 0;
    return (size_t)n < capacity ? (size_t)n : capacity - 1;
}

#endif /* NHAL_XERNEL_NET_ADDRESS_H */
