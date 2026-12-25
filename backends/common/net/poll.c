/*
 * net.poll – macOS, Linux (poll + Pipe) und Windows (WSAPoll + UDP-Socket).
 *
 * Die Socket-Strukturen von net.socket_tcp und net.socket_udp beginnen auf
 * diesen Plattformen mit dem Socket des Systems (int bzw. SOCKET); ein Zeiger
 * auf die Struktur zeigt damit auf ihn (C erlaubt den Zugriff auf das erste
 * Element über den Strukturzeiger).
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "nhal/features/net/poll.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sys_sock;
#define pollfd_t WSAPOLLFD
#define sys_poll(p, n, ms) WSAPoll((p), (ULONG)(n), (ms))
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
typedef int sys_sock;
#define pollfd_t struct pollfd
#define sys_poll(p, n, ms) poll((p), (nfds_t)(n), (ms))
#endif

typedef struct entry {
    const void* socket;
    sys_sock fd;
    uint32_t events;
    void* user;
} entry;

struct nhal_net_poller {
    entry* entries;
    size_t count, cap;
    pollfd_t* fds; /* [0] = Weckkanal, dann die Einträge */
    size_t fds_cap;
    size_t next; /* ab hier beim nächsten wait() melden (Fairness) */
#if defined(_WIN32)
    SOCKET wake_rx, wake_tx;
#else
    int wake_rx, wake_tx;
#endif
};

static const nhal_allocator* g_alloc;
#if defined(_WIN32)
static bool g_wsa;
#endif

static nhal_status err(nhal_code c, const char* why) { return nhal_status_error(c, why); }

static bool grow(void** p, size_t* cap, size_t need, size_t elem, size_t align) {
    if (need <= *cap) return true;
    size_t n = *cap ? *cap * 2 : 16;
    while (n < need) n *= 2;
    void* q = g_alloc->alloc(g_alloc->user, n * elem, align);
    if (!q) return false;
    if (*p) {
        memcpy(q, *p, *cap * elem);
        g_alloc->free(g_alloc->user, *p, *cap * elem);
    }
    *p = q;
    *cap = n;
    return true;
}

#if defined(_WIN32)
static nhal_status make_wake(nhal_net_poller* p) {
    p->wake_rx = p->wake_tx = INVALID_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return err(NHAL_ERR_UNAVAILABLE, "Kein Socket zum Wecken");
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = (int)sizeof a;
    u_long nb = 1;
    if (bind(s, (struct sockaddr*)&a, sizeof a) != 0 || getsockname(s, (struct sockaddr*)&a, &len) != 0 ||
        connect(s, (struct sockaddr*)&a, sizeof a) != 0 || ioctlsocket(s, FIONBIO, &nb) != 0) {
        closesocket(s);
        return err(NHAL_ERR_UNAVAILABLE, "Weck-Socket auf 127.0.0.1 ließ sich nicht einrichten");
    }
    p->wake_rx = p->wake_tx = s; /* an sich selbst verbunden: senden und empfangen */
    return nhal_status_ok();
}
static void close_wake(nhal_net_poller* p) {
    if (p->wake_rx != INVALID_SOCKET) closesocket(p->wake_rx);
}
static void drain_wake(nhal_net_poller* p) {
    char buf[64];
    while (recv(p->wake_rx, buf, sizeof buf, 0) > 0) {
    }
}
#else
static nhal_status make_wake(nhal_net_poller* p) {
    int fds[2];
    if (pipe(fds) != 0) return err(NHAL_ERR_UNAVAILABLE, "Keine Pipe zum Wecken");
    for (int i = 0; i < 2; ++i) {
        fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL, 0) | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    p->wake_rx = fds[0];
    p->wake_tx = fds[1];
    return nhal_status_ok();
}
static void close_wake(nhal_net_poller* p) {
    close(p->wake_rx);
    close(p->wake_tx);
}
static void drain_wake(nhal_net_poller* p) {
    char buf[64];
    while (read(p->wake_rx, buf, sizeof buf) > 0) {
    }
}
#endif

static nhal_status pl_create(nhal_net_poller** out) {
    if (!out) return err(NHAL_ERR_INVALID_ARGUMENT, "out fehlt");
    *out = NULL;
    nhal_net_poller* p = (nhal_net_poller*)g_alloc->alloc(g_alloc->user, sizeof *p, _Alignof(nhal_net_poller));
    if (!p) return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Poller");
    memset(p, 0, sizeof *p);
    const nhal_status s = make_wake(p);
    if (!nhal_ok(s)) {
        g_alloc->free(g_alloc->user, p, sizeof *p);
        return s;
    }
    *out = p;
    return nhal_status_ok();
}

static void pl_destroy(nhal_net_poller* p) {
    if (!p) return;
    close_wake(p);
    if (p->entries) g_alloc->free(g_alloc->user, p->entries, p->cap * sizeof(entry));
    if (p->fds) g_alloc->free(g_alloc->user, p->fds, p->fds_cap * sizeof(pollfd_t));
    g_alloc->free(g_alloc->user, p, sizeof *p);
}

static entry* find(nhal_net_poller* p, const void* socket) {
    for (size_t i = 0; i < p->count; ++i) {
        if (p->entries[i].socket == socket) return &p->entries[i];
    }
    return NULL;
}

static nhal_status add(nhal_net_poller* p, const void* socket, uint32_t events, void* user) {
    if (!p || !socket) return err(NHAL_ERR_INVALID_ARGUMENT, "Poller und Socket sind nötig");
    if (events & ~(uint32_t)(NHAL_POLL_READABLE | NHAL_POLL_WRITABLE))
        return err(NHAL_ERR_INVALID_ARGUMENT, "events: nur READABLE und WRITABLE");
    if (find(p, socket)) return err(NHAL_ERR_INVALID_ARGUMENT, "Socket steht schon im Poller");
    if (!grow((void**)&p->entries, &p->cap, p->count + 1, sizeof(entry), _Alignof(entry)))
        return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Eintrag");
    entry* e = &p->entries[p->count++];
    e->socket = socket;
    e->fd = *(const sys_sock*)socket; /* erstes Element der Socket-Struktur */
    e->events = events;
    e->user = user;
    return nhal_status_ok();
}

static nhal_status pl_add_tcp(nhal_net_poller* p, nhal_tcp_socket* s, uint32_t events, void* user) {
    return add(p, s, events, user);
}

static nhal_status pl_add_udp(nhal_net_poller* p, nhal_udp_socket* s, uint32_t events, void* user) {
    return add(p, s, events, user);
}

static nhal_status pl_modify(nhal_net_poller* p, const void* socket, uint32_t events, void* user) {
    if (!p || !socket) return err(NHAL_ERR_INVALID_ARGUMENT, "Poller und Socket sind nötig");
    if (events & ~(uint32_t)(NHAL_POLL_READABLE | NHAL_POLL_WRITABLE))
        return err(NHAL_ERR_INVALID_ARGUMENT, "events: nur READABLE und WRITABLE");
    entry* e = find(p, socket);
    if (!e) return err(NHAL_ERR_NOT_FOUND, "Socket steht nicht im Poller");
    e->events = events;
    e->user = user;
    return nhal_status_ok();
}

static nhal_status pl_remove(nhal_net_poller* p, const void* socket) {
    if (!p || !socket) return err(NHAL_ERR_INVALID_ARGUMENT, "Poller und Socket sind nötig");
    entry* e = find(p, socket);
    if (!e) return err(NHAL_ERR_NOT_FOUND, "Socket steht nicht im Poller");
    *e = p->entries[--p->count]; /* Reihenfolge ist egal */
    return nhal_status_ok();
}

static uint64_t now_ms(void) {
#if defined(_WIN32)
    return GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

static nhal_status pl_wait(nhal_net_poller* p, nhal_net_poll_event* out, size_t capacity, uint64_t timeout_ns, size_t* count) {
    if (count) *count = 0;
    if (!p || !count || (!out && capacity) || capacity == 0)
        return err(NHAL_ERR_INVALID_ARGUMENT, "Poller, count und Platz für mindestens ein Ereignis sind nötig");
    if (!grow((void**)&p->fds, &p->fds_cap, p->count + 1, sizeof(pollfd_t), _Alignof(pollfd_t)))
        return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Abfrage");
    p->fds[0].fd = p->wake_rx;
    p->fds[0].events = POLLIN;
    p->fds[0].revents = 0;
    for (size_t i = 0; i < p->count; ++i) {
        pollfd_t* f = &p->fds[i + 1];
        f->fd = p->entries[i].fd;
        f->events = (short)(((p->entries[i].events & NHAL_POLL_READABLE) ? POLLIN : 0) |
                            ((p->entries[i].events & NHAL_POLL_WRITABLE) ? POLLOUT : 0));
        f->revents = 0;
    }
    const uint64_t total_ms = timeout_ns == UINT64_MAX ? 0 : (timeout_ns + 999999u) / 1000000u;
    const uint64_t start = now_ms();
    for (;;) {
        int ms = -1;
        if (timeout_ns != UINT64_MAX) {
            const uint64_t spent = now_ms() - start;
            const uint64_t left = spent >= total_ms ? 0 : total_ms - spent;
            ms = left > 0x7FFFFFFF ? 0x7FFFFFFF : (int)left;
        }
        const int rc = sys_poll(p->fds, p->count + 1, ms);
#if defined(_WIN32)
        if (rc == SOCKET_ERROR) return err(NHAL_ERR_IO, "WSAPoll schlug fehl");
#else
        if (rc < 0) {
            if (errno == EINTR) continue;
            return err(NHAL_ERR_IO, "poll schlug fehl");
        }
#endif
        if (rc == 0) return err(NHAL_ERR_BUSY, "Zeit um");
        break;
    }
    size_t n = 0;
    const size_t total = p->count;
    const size_t first = total ? p->next % total : 0;
    size_t last_reported = first;
    for (size_t k = 0; k < total && n < capacity; ++k) {
        const size_t i = (first + k) % total;
        const short r = p->fds[i + 1].revents;
        if (!r) continue;
        uint32_t ev = 0;
        if (r & (POLLIN | POLLHUP)) ev |= NHAL_POLL_READABLE;
        if (r & POLLOUT) ev |= NHAL_POLL_WRITABLE;
        if (r & (POLLERR | POLLNVAL)) ev |= NHAL_POLL_ERROR;
        ev &= p->entries[i].events | NHAL_POLL_ERROR;
        if (!ev) continue;
        out[n].user = p->entries[i].user;
        out[n].events = ev;
        ++n;
        last_reported = i;
    }
    if (n) p->next = last_reported + 1;
    if (p->fds[0].revents) drain_wake(p);
    *count = n;
    return nhal_status_ok(); /* n == 0: geweckt (oder nur nicht verlangte Ereignisse) */
}

static nhal_status pl_wake(nhal_net_poller* p) {
    if (!p) return err(NHAL_ERR_INVALID_ARGUMENT, "Poller fehlt");
    const char b = 1;
#if defined(_WIN32)
    if (send(p->wake_tx, &b, 1, 0) != 1 && WSAGetLastError() != WSAEWOULDBLOCK) return err(NHAL_ERR_IO, "Wecken schlug fehl");
#else
    if (write(p->wake_tx, &b, 1) != 1 && errno != EAGAIN) return err(NHAL_ERR_IO, "Wecken schlug fehl");
#endif
    return nhal_status_ok();
}

static nhal_status pl_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return err(NHAL_ERR_UNAVAILABLE, "WSAStartup schlug fehl");
    g_wsa = true;
#endif
    return nhal_status_ok();
}

static void pl_shutdown(void) {
#if defined(_WIN32)
    if (g_wsa) WSACleanup();
    g_wsa = false;
#endif
}

static const nhal_net_poll_v1 table = {
    sizeof(nhal_net_poll_v1), pl_create, pl_destroy, pl_add_tcp, pl_add_udp, pl_modify, pl_remove, pl_wait, pl_wake,
};

const nhal_feature_impl nhal_impl_net_poll = { 1u, pl_init, pl_shutdown, &table };
