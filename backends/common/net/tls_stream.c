/*
 * net.tls – TLS-Client und -Server über TCP; macOS, Linux, Windows.
 *
 * Der Aufbau läuft nicht blockierend in advance(): TCP fertigstellen, dann
 * den Handshake der TLS-Bibliothek des Systems treiben (common/net/tls.h).
 * Entschlüsselter Klartext landet in einem eigenen Puffer; so sieht wait()
 * auch Daten, die die Bibliothek schon gelesen hat, ohne dass der Socket
 * noch etwas meldet.
 *
 * Server: listen() lädt Zertifikat und Schlüssel einmal (tls_srv); accept()
 * nimmt die TCP-Verbindung an und startet direkt im Handshake. Der tls_srv
 * wird gezählt, damit Verbindungen den Listener überleben dürfen.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "common/net/sock.h"

#include "nhal/features/net/tls.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const nhal_allocator* g_alloc;
#if defined(_WIN32)
static bool g_wsa;
#endif

#define NHAL_TLS_SERVER
#include "common/net/tls.h"

typedef enum { ST_TCP, ST_HANDSHAKE, ST_READY, ST_FAILED } stage;

struct nhal_tls_stream {
    sock_t fd;
    nhal_tls* tls;
    stage st;
    nhal_code err;
    const char* reason;
    char name[256];
    char ca_file[1024]; /* leer = nur System */
    unsigned char rbuf[16384];
    size_t roff, rlen;
    bool eof;
    tls_srv* srv; /* nur Server-Seite: gezählte Referenz */
};

struct nhal_tls_listener {
    sock_t fd;
    tls_srv* srv;
};

static void srv_retain(tls_srv* v) {
#if defined(_WIN32)
    InterlockedIncrement((volatile LONG*)&v->refs);
#else
    __atomic_add_fetch(&v->refs, 1, __ATOMIC_RELAXED);
#endif
}

static void srv_release(tls_srv* v) {
    if (!v) return;
#if defined(_WIN32)
    const long left = InterlockedDecrement((volatile LONG*)&v->refs);
#else
    const long left = __atomic_sub_fetch(&v->refs, 1, __ATOMIC_ACQ_REL);
#endif
    if (left == 0) tls_srv_free(v);
}

static void fail(nhal_tls_stream* s, nhal_code code, const char* reason) {
    s->st = ST_FAILED;
    s->err = code;
    s->reason = reason;
}

static void advance(nhal_tls_stream* s) {
    if (s->st == ST_TCP) {
        const int c = sock_connect_done(s->fd);
        if (c == 0) return;
        if (c < 0) {
            fail(s, NHAL_ERR_UNAVAILABLE, "Verbindung abgelehnt oder Ziel nicht erreichbar");
            return;
        }
        const nhal_status t = tls_new(s->fd, s->name, s->ca_file[0] ? s->ca_file : NULL, &s->tls);
        if (t.code) {
            fail(s, t.code, t.reason);
            return;
        }
        s->st = ST_HANDSHAKE;
    }
    if (s->st == ST_HANDSHAKE) {
        const int h = tls_handshake(s->tls);
        if (h < 0) fail(s, NHAL_ERR_IO, "TLS-Handshake gescheitert (Zertifikat, Rechnername oder Protokoll)");
        else if (h > 0) s->st = ST_READY;
    }
}

/* Puffer auffüllen, wenn er leer ist. */
static void fill(nhal_tls_stream* s) {
    if (s->st != ST_READY || s->rlen || s->eof) return;
    const long n = tls_read(s->tls, s->rbuf, sizeof s->rbuf);
    if (n > 0) {
        s->roff = 0;
        s->rlen = (size_t)n;
    } else if (n < 0) {
        s->eof = true;
    }
}

static nhal_status not_ready(const nhal_tls_stream* s) {
    if (s->st == ST_FAILED) return nhal_status_error(s->err, s->reason);
    return nhal_status_error(NHAL_ERR_BUSY, "Verbindung oder Handshake läuft noch");
}

static nhal_status tls_connect(const char* host, uint16_t port, const nhal_tls_options* o, nhal_tls_stream** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!host || !*host || strlen(host) >= 256) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "host fehlt oder ist zu lang");
    if (!port) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Port 0");
    const char* ca = NULL;
    const char* name = host;
    if (o) {
        if (o->struct_size < sizeof(uint32_t)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "options.struct_size fehlt");
        if (o->struct_size >= offsetof(nhal_tls_options, ca_file) + sizeof o->ca_file) ca = o->ca_file;
        if (o->struct_size >= offsetof(nhal_tls_options, server_name) + sizeof o->server_name && o->server_name)
            name = o->server_name;
    }
    if (!*name || strlen(name) >= 256) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "server_name leer oder zu lang");
    if (ca && strlen(ca) >= 1024) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ca_file: Pfad zu lang");
    char port_text[8];
    snprintf(port_text, sizeof port_text, "%u", (unsigned)port);
    sock_t fd = BAD_SOCK;
    const nhal_status os = sock_open(host, port_text, &fd);
    if (os.code) return os;
    nhal_tls_stream* s = (nhal_tls_stream*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_tls_stream));
    if (!s) {
        sock_close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLS-Verbindung");
    }
    memset(s, 0, sizeof *s);
    s->fd = fd;
    s->st = ST_TCP;
    snprintf(s->name, sizeof s->name, "%s", name);
    if (ca) snprintf(s->ca_file, sizeof s->ca_file, "%s", ca);
    advance(s);
    *out = s;
    return nhal_status_ok();
}

static nhal_status tls_state(nhal_tls_stream* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "s ist NULL");
    advance(s);
    if (s->st != ST_READY) return not_ready(s);
    if (!s->rlen && s->eof) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung beendet");
    return nhal_status_ok();
}

static nhal_status tls_send(nhal_tls_stream* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (!s || !sent || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "s, data oder sent ist NULL");
    advance(s);
    if (s->st != ST_READY) return not_ready(s);
    size_t done = 0;
    while (done < size) {
        const long n = tls_write(s->tls, (const unsigned char*)data + done, size - done);
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        if (n < 0 && !done) {
            s->eof = true;
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung ist weg");
        }
        break;
    }
    *sent = done;
    if (size && !done) return nhal_status_error(NHAL_ERR_BUSY, "Sendepuffer voll");
    return nhal_status_ok();
}

static nhal_status tls_recv(nhal_tls_stream* s, void* buffer, size_t capacity, size_t* received) {
    if (received) *received = 0;
    if (!s || !received || !buffer || !capacity) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "s, buffer oder received fehlt");
    advance(s);
    if (s->st != ST_READY) return not_ready(s);
    fill(s);
    if (!s->rlen) {
        if (s->eof) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung beendet");
        return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts zu lesen");
    }
    const size_t k = capacity < s->rlen ? capacity : s->rlen;
    memcpy(buffer, s->rbuf + s->roff, k);
    s->roff += k;
    s->rlen -= k;
    *received = k;
    return nhal_status_ok();
}

static uint64_t now_ns(void) {
#if defined(_WIN32)
    return (uint64_t)GetTickCount64() * 1000000ull;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static nhal_status tls_wait(nhal_tls_stream* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "s ist NULL");
    const uint64_t start = now_ns();
    const stage first = s->st;
    for (;;) {
        advance(s);
        fill(s);
        uint32_t r = 0;
        bool want_out = false;
        if (s->st == ST_READY) {
            if ((events & NHAL_TLS_READABLE) && (s->rlen || s->eof)) r |= NHAL_TLS_READABLE;
            if (events & NHAL_TLS_WRITABLE) {
                poll_fd p;
                memset(&p, 0, sizeof p);
                p.fd = s->fd;
                p.events = POLLOUT;
                if (do_poll(&p, 1, 0) > 0) r |= NHAL_TLS_WRITABLE;
                else want_out = true;
            }
        }
        if (r || s->st == ST_FAILED || s->st != first) {
            if (ready) *ready = r;
            return nhal_status_ok();
        }
        const uint64_t spent = now_ns() - start;
        if (spent >= timeout_ns) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
        uint64_t left_ms = (timeout_ns - spent + 999999u) / 1000000u;
        /* Im Handshake kurz takten: ausstehende Bytes der Bibliothek meldet der Socket nicht. */
        if (s->st == ST_HANDSHAKE && left_ms > 10) left_ms = 10;
        if (left_ms > 0x7FFFFFFF) left_ms = 0x7FFFFFFF;
        poll_fd p;
        memset(&p, 0, sizeof p);
        p.fd = s->fd;
        p.events = (short)(s->st == ST_TCP || want_out ? POLLOUT : 0);
        if (s->st != ST_TCP && !s->eof && !s->rlen) p.events |= POLLIN;
        do_poll(&p, 1, (int)left_ms);
    }
}

static uint32_t tls_version_of(nhal_tls_stream* s) {
    if (!s || s->st != ST_READY) return 0;
    return tls_version(s->tls);
}

static void tls_close(nhal_tls_stream* s) {
    if (!s) return;
    if (s->tls) tls_free(s->tls);
    if (s->fd != BAD_SOCK) sock_close(s->fd);
    srv_release(s->srv);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

/* ── Server ─────────────────────────────────────────────────────────── */

static void sock_setup(sock_t fd) {
#if defined(_WIN32)
    u_long nb = 1;
    ioctlsocket(fd, FIONBIO, &nb);
#else
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
#endif
}

static nhal_status tls_listen(const nhal_net_address* bind_to, uint32_t backlog, const nhal_tls_server_options* o,
                              nhal_tls_listener** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!bind_to || (bind_to->family != NHAL_NET_IPV4 && bind_to->family != NHAL_NET_IPV6))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bind-Adresse fehlt oder hat keine gültige Familie");
    if (!o || o->struct_size < offsetof(nhal_tls_server_options, key_file) + sizeof o->key_file)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "options fehlt oder struct_size zu klein");
    if (!o->cert_file || !*o->cert_file || !o->key_file || !*o->key_file)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "cert_file und key_file sind nötig");
    tls_srv* v = NULL;
    nhal_status st = tls_srv_new(o->cert_file, o->key_file, &v);
    if (st.code) return st;
    const sock_t fd = socket(bind_to->family == NHAL_NET_IPV4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd == BAD_SOCK) {
        st = net_error(sock_err());
        tls_srv_free(v);
        return st;
    }
#if defined(_WIN32)
    const DWORD one = 1;
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one);
#else
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); /* TIME_WAIT erlaubt, aktive Server nicht */
#endif
    if (bind_to->family == NHAL_NET_IPV6) setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&one, sizeof one);
    sock_setup(fd);
    struct sockaddr_storage ss;
    const int len = (int)to_sockaddr(bind_to, &ss);
    if (bind(fd, (const struct sockaddr*)&ss, len) != 0 ||
        listen(fd, backlog ? (int)(backlog > 4096u ? 4096u : backlog) : SOMAXCONN) != 0) {
        st = net_error(sock_err());
        sock_close(fd);
        tls_srv_free(v);
        return st;
    }
    nhal_tls_listener* l = (nhal_tls_listener*)g_alloc->alloc(g_alloc->user, sizeof *l, _Alignof(nhal_tls_listener));
    if (!l) {
        sock_close(fd);
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Listener");
    }
    l->fd = fd;
    l->srv = v;
    v->refs = 1;
    *out = l;
    return nhal_status_ok();
}

static nhal_status tls_accept(nhal_tls_listener* l, nhal_tls_stream** out, nhal_net_address* peer) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!l) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "l ist NULL");
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    sock_t fd;
    do {
        fd = accept(l->fd, (struct sockaddr*)&ss, &len);
#if defined(_WIN32)
    } while (0);
#else
    } while (fd == BAD_SOCK && errno == EINTR);
#endif
    if (fd == BAD_SOCK) {
        const int e = sock_err();
#if defined(_WIN32)
        if (WOULD_BLOCK(e) || e == WSAECONNRESET) return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
#else
        if (WOULD_BLOCK(e) || e == ECONNABORTED) return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
#endif
        return net_error(e);
    }
    sock_setup(fd);
    nhal_tls_stream* s = (nhal_tls_stream*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_tls_stream));
    if (!s) {
        sock_close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLS-Verbindung");
    }
    memset(s, 0, sizeof *s);
    s->fd = fd;
    const nhal_status st = tls_new_server(fd, l->srv, &s->tls);
    if (st.code) {
        sock_close(fd);
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return st;
    }
    srv_retain(l->srv);
    s->srv = l->srv;
    s->st = ST_HANDSHAKE;
    if (peer) from_sockaddr(&ss, peer);
    advance(s);
    *out = s;
    return nhal_status_ok();
}

static nhal_status tls_listener_wait(nhal_tls_listener* l, uint64_t timeout_ns) {
    if (!l) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "l ist NULL");
    const uint64_t start = now_ns();
    for (;;) {
        const uint64_t spent = now_ns() - start;
        uint64_t left_ms = spent >= timeout_ns ? 0 : (timeout_ns - spent + 999999u) / 1000000u;
        if (left_ms > 0x7FFFFFFF) left_ms = 0x7FFFFFFF;
        poll_fd p;
        memset(&p, 0, sizeof p);
        p.fd = l->fd;
        p.events = POLLIN;
        const int r = do_poll(&p, 1, (int)left_ms);
        if (r > 0) return nhal_status_ok();
#if defined(_WIN32)
        if (r < 0 && sock_err() != WSAEINTR) return net_error(sock_err());
#else
        if (r < 0 && sock_err() != EINTR) return net_error(sock_err());
#endif
        if (!left_ms || now_ns() - start >= timeout_ns) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
    }
}

static nhal_status tls_listener_address(nhal_tls_listener* l, nhal_net_address* out) {
    if (!l || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "l oder out ist NULL");
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getsockname(l->fd, (struct sockaddr*)&ss, &len) != 0) return net_error(sock_err());
    from_sockaddr(&ss, out);
    return nhal_status_ok();
}

static void tls_listener_close(nhal_tls_listener* l) {
    if (!l) return;
    sock_close(l->fd);
    srv_release(l->srv);
    g_alloc->free(g_alloc->user, l, sizeof *l);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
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
    g_alloc = NULL;
}

static const nhal_net_tls_v1 table = {
    sizeof(nhal_net_tls_v1), tls_connect, tls_state, tls_send, tls_recv, tls_wait, tls_version_of, tls_close,
    tls_listen, tls_accept, tls_listener_wait, tls_listener_address, tls_listener_close,
};

const nhal_feature_impl nhal_impl_net_tls = { 1u, feature_init, feature_shutdown, &table };
