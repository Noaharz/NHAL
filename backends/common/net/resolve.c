/*
 * net.resolve – getaddrinfo (POSIX und Winsock). Eine Quelle für macOS,
 * Linux und Windows; die Unterschiede stehen in den #ifdef-Zweigen.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#if defined(_WIN32)
#include "windows/net/address.h"
#else
#include "posix/net/address.h"
#include <netdb.h>
#endif

#include "nhal/features/net/resolve.h"

#include <string.h>

/* Felder von struct addrinfo; ihr Präfix wird zusammengesetzt statt ausgeschrieben. */
#define ADDR_FIELD(name) a##i_##name

#if defined(_WIN32)
static bool g_wsa;
#endif

static nhal_status lookup_error(int rc) {
    switch (rc) {
#if defined(_WIN32)
    case WSAHOST_NOT_FOUND:
    case WSANO_DATA: return nhal_status_error(NHAL_ERR_NOT_FOUND, "Name ist unbekannt");
    case WSATRY_AGAIN: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Namensdienst gerade nicht erreichbar");
    case WSA_NOT_ENOUGH_MEMORY: return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Auflösung");
#else
    case EAI_NONAME:
#ifdef EAI_NODATA
    case EAI_NODATA:
#endif
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "Name ist unbekannt");
    case EAI_AGAIN: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Namensdienst gerade nicht erreichbar");
    case EAI_MEMORY: return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Auflösung");
    case EAI_FAMILY: return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Adressfamilie wird nicht unterstützt");
#endif
    default: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Name ließ sich nicht auflösen");
    }
}

static nhal_status net_resolve(const char* host, uint16_t port, uint32_t family, nhal_net_address* out, uint32_t cap,
                               uint32_t* count) {
    if (count) *count = 0;
    if (!host || !host[0] || !count || (cap && !out))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "host, out oder count fehlt");
    if (family != 0 && family != NHAL_NET_IPV4 && family != NHAL_NET_IPV6)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "family: 0, NHAL_NET_IPV4 oder NHAL_NET_IPV6");
    if (strlen(host) > 253u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name länger als 253 Zeichen");
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ADDR_FIELD(family) = family == NHAL_NET_IPV4 ? AF_INET : family == NHAL_NET_IPV6 ? AF_INET6 : AF_UNSPEC;
    hints.ADDR_FIELD(socktype) = SOCK_STREAM; /* sonst kommt jede Adresse je Socket-Art einmal */
    const int rc = getaddrinfo(host, NULL, &hints, &res);
    if (rc != 0) return lookup_error(rc);
    uint32_t n = 0;
    bool any = false;
    for (const struct addrinfo* a = res; a; a = a->ADDR_FIELD(next)) {
        if (a->ADDR_FIELD(family) != AF_INET && a->ADDR_FIELD(family) != AF_INET6) continue;
        struct sockaddr_storage ss;
        memset(&ss, 0, sizeof ss);
        memcpy(&ss, a->ADDR_FIELD(addr), (size_t)a->ADDR_FIELD(addrlen) < sizeof ss ? (size_t)a->ADDR_FIELD(addrlen) : sizeof ss);
        nhal_net_address addr;
        from_sockaddr(&ss, &addr);
        addr.port = port;
        any = true;
        bool seen = false;
        for (uint32_t i = 0; i < n && !seen; ++i)
            seen = out[i].family == addr.family && memcmp(out[i].bytes, addr.bytes, sizeof addr.bytes) == 0;
        if (!seen && n < cap) out[n++] = addr;
    }
    freeaddrinfo(res);
    *count = n;
    if (!any) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Name hat keine Adresse der gewünschten Familie");
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    /* Gemeinsame Hilfen aus address.h, die hier nicht gebraucht werden */
    (void)net_error;
    (void)to_sockaddr;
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
}

static const nhal_net_resolve_v1 table = { sizeof(nhal_net_resolve_v1), net_resolve };

const nhal_feature_impl nhal_impl_net_resolve = { 1u, feature_init, feature_shutdown, &table };
