/*
 * net.socket_udp – Xernel (ab 0.49.0) über die UDP-Sockets von xlibc, die
 * der Netz-Server von Xernel bedient.
 *
 * Unterschiede, die NHAL beschreibt statt versteckt:
 *   - Nur IPv4: open() mit einer IPv6-Adresse liefert NHAL_ERR_UNSUPPORTED.
 *     Adressen als Text gehen in beiden Familien.
 *   - Datagramme höchstens 1472 Bytes (keine IP-Fragmente); größere lehnt
 *     send_to() mit NHAL_ERR_INVALID_ARGUMENT ab.
 *   - recvfrom von xlibc meldet keine Kürzung: NHAL liest jedes Datagramm
 *     in einen eigenen Puffer (größer als 1472 Bytes) und kürzt selbst.
 *   - wait() wartet mit einem recvfrom mit Frist und hält das Datagramm vor
 *     (wie bei TCP, statt poll).
 */
#include "nhal/features/net/socket_udp.h"
#include "xernel/net/address.h"

#include <unistd.h>

enum { DGRAM_MAX = 2048 }; /* mehr als 1472: der Server kürzt nie */

struct nhal_udp_socket {
    int fd;
    bool pending;
    size_t len;
    nhal_net_address from;
    unsigned char buf[DGRAM_MAX];
};

static const nhal_allocator* g_alloc = NULL;

static nhal_status udp_open(const nhal_net_address* bind_to, nhal_udp_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!bind_to || (bind_to->family != NHAL_NET_IPV4 && bind_to->family != NHAL_NET_IPV6))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bind-Adresse fehlt oder hat keine gültige Familie");
    if (bind_to->family == NHAL_NET_IPV6) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Xernel kennt kein IPv6");
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return net_error(errno);
    struct sockaddr_in sa;
    to_sin(bind_to, &sa);
    if (bind(fd, (const struct sockaddr*)&sa, sizeof sa) != 0) {
        const nhal_status s = net_error(errno);
        close(fd);
        return s;
    }
    nhal_udp_socket* s = (nhal_udp_socket*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_udp_socket));
    if (!s) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    memset(s, 0, sizeof *s);
    s->fd = fd;
    *out = s;
    return nhal_status_ok();
}

static void udp_close(nhal_udp_socket* s) {
    if (!s) return;
    close(s->fd);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status udp_local_address(nhal_udp_socket* s, nhal_net_address* out) {
    if (!s || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder out fehlt");
    struct sockaddr_in sa;
    socklen_t len = sizeof sa;
    if (getsockname(s->fd, (struct sockaddr*)&sa, &len) != 0) return net_error(errno);
    from_sin(&sa, out);
    return nhal_status_ok();
}

static nhal_status udp_send_to(nhal_udp_socket* s, const nhal_net_address* to, const void* data, size_t size) {
    if (!s || !to || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, to oder data fehlt");
    if (to->family != NHAL_NET_IPV4)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zieladresse hat eine andere Familie als der Socket");
    struct sockaddr_in sa;
    to_sin(to, &sa);
    const ssize_t n = sendto(s->fd, data, size, 0, (const struct sockaddr*)&sa, sizeof sa);
    if (n < 0) return net_error(errno);
    if ((size_t)n != size) return nhal_status_error(NHAL_ERR_IO, "Datagramm wurde nur teilweise gesendet");
    return nhal_status_ok();
}

/* Ein Datagramm in den eigenen Puffer; ms = 0: nur nachsehen. true = eins da. */
static bool fetch(nhal_udp_socket* s, uint32_t ms, nhal_status* err) {
    if (s->pending) return true;
    if (ms) set_timeout_ms(s->fd, ms);
    struct sockaddr_in sa;
    socklen_t len = sizeof sa;
    const ssize_t n = recvfrom(s->fd, s->buf, sizeof s->buf, ms ? 0 : MSG_DONTWAIT, (struct sockaddr*)&sa, &len);
    if (n < 0) {
        if (errno != EAGAIN && errno != ETIMEDOUT) *err = net_error(errno);
        return false;
    }
    s->pending = true;
    s->len = (size_t)n;
    from_sin(&sa, &s->from);
    return true;
}

static nhal_status udp_recv_from(nhal_udp_socket* s, void* buf, size_t capacity, nhal_udp_datagram* out) {
    if (!s || !out || (capacity && !buf)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, buf oder out fehlt");
    memset(out, 0, sizeof *out);
    nhal_status err = nhal_status_ok();
    if (!fetch(s, 0, &err)) return err; /* nichts da ist kein Fehler */
    const size_t n = s->len < capacity ? s->len : capacity;
    if (n) memcpy(buf, s->buf, n);
    out->received = true;
    out->truncated = n < s->len;
    out->size = n;
    out->from = s->from;
    s->pending = false;
    return nhal_status_ok();
}

static nhal_status udp_wait(nhal_udp_socket* s, uint32_t timeout_ms, bool* readable) {
    if (readable) *readable = false;
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket ist NULL");
    nhal_status err = nhal_status_ok();
    const bool r = fetch(s, timeout_ms, &err);
    if (readable) *readable = r;
    return err;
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
