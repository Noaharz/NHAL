/*
 * ipc.local_socket – POSIX (Unix-Domain-Sockets, nicht blockierend, poll()).
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "nhal/features/ipc/local_socket.h"
#include "nhal/nhal_backend.h"
#include "posix/fs/errors.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#if defined(MSG_NOSIGNAL)
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static const nhal_allocator* g_alloc;

struct nhal_ipc_socket {
    int fd;
    int lock; /* Server: gesperrte Datei <pfad>.lock, sonst −1 */
    bool server;
    char path[sizeof(((struct sockaddr_un*)0)->sun_path)];
};

static bool valid_name(const char* n) {
    if (!n || !n[0]) return false;
    size_t len = 0;
    for (const char* p = n; *p; ++p, ++len) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return false;
    }
    return len <= 64;
}

static nhal_status make_address(const char* name, struct sockaddr_un* a) {
    if (!valid_name(name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name: 1–64 Zeichen aus A–Z, a–z, 0–9, . _ -");
#if defined(__APPLE__)
    const char* dir = getenv("TMPDIR");
#else
    const char* dir = getenv("XDG_RUNTIME_DIR");
#endif
    if (!dir || !dir[0]) dir = "/tmp";
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    const size_t dl = strlen(dir);
    const int n = snprintf(a->sun_path, sizeof a->sun_path, "%s%snhal-%s.sock", dir,
                           dl && dir[dl - 1] == '/' ? "" : "/", name);
    if (n < 0 || (size_t)n >= sizeof a->sun_path)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad für den Socket wird zu lang (Name kürzen)");
    return nhal_status_ok();
}

static bool set_flags(int fd) {
    const int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) return false;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    return true;
}

static nhal_ipc_socket* wrap(int fd, bool server, const char* path) {
    nhal_ipc_socket* s = (nhal_ipc_socket*)g_alloc->alloc(g_alloc->user, sizeof *s, 16);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->fd = fd;
    s->lock = -1;
    s->server = server;
    if (path) snprintf(s->path, sizeof s->path, "%s", path);
    return s;
}

static nhal_status ls_listen(const char* name, nhal_ipc_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    struct sockaddr_un a;
    nhal_status st = make_address(name, &a);
    if (st.code) return st;
    /* Der Server hält eine Sperre auf <pfad>.lock. Bekommen wir sie, lebt kein
     * anderer Server mehr, und eine liegengebliebene Socket-Datei darf weg.
     * (Ein Probe-connect würde dem laufenden Server eine Geisterverbindung schicken.) */
    char lock_path[sizeof a.sun_path + 8];
    snprintf(lock_path, sizeof lock_path, "%s.lock", a.sun_path);
    const int lock = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0) return nhal_posix_error(errno);
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
        close(lock);
        return nhal_status_error(NHAL_ERR_BUSY, "Unter diesem Namen lauscht schon ein Server");
    }
    unlink(a.sun_path);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return nhal_posix_error(errno);
    const mode_t old = umask(077); /* Rechte 0600: nur dieser Nutzer */
    const int rc = bind(fd, (const struct sockaddr*)&a, sizeof a);
    umask(old);
    if (rc != 0 || listen(fd, 16) != 0 || !set_flags(fd)) {
        st = nhal_posix_error(errno);
        close(fd);
        close(lock);
        return st;
    }
    *out = wrap(fd, true, a.sun_path);
    if (!*out) {
        close(fd);
        unlink(a.sun_path);
        close(lock);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    (*out)->lock = lock;
    return nhal_status_ok();
}

static nhal_status ls_accept(nhal_ipc_socket* srv, nhal_ipc_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!srv || !srv->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "accept braucht einen Server");
    int fd;
    do {
        fd = accept(srv->fd, NULL, NULL);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
        return nhal_posix_error(errno);
    }
    if (!set_flags(fd) || !(*out = wrap(fd, false, NULL))) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Verbindung ließ sich nicht einrichten");
    }
    return nhal_status_ok();
}

static nhal_status ls_connect(const char* name, nhal_ipc_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    struct sockaddr_un a;
    nhal_status st = make_address(name, &a);
    if (st.code) return st;
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return nhal_posix_error(errno);
    int rc;
    do {
        rc = connect(fd, (const struct sockaddr*)&a, sizeof a);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        const int err = errno;
        close(fd);
        if (err == ENOENT || err == ECONNREFUSED) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Niemand lauscht unter diesem Namen");
        return nhal_posix_error(err);
    }
    if (!set_flags(fd) || !(*out = wrap(fd, false, NULL))) {
        close(fd);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Verbindung ließ sich nicht einrichten");
    }
    return nhal_status_ok();
}

static nhal_status closed(void) { return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen"); }

static nhal_status ls_send(nhal_ipc_socket* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (!s || s->server || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Verbindung oder Daten fehlen");
    if (!size) return nhal_status_ok();
    ssize_t n;
    do {
        n = send(s->fd, data, size, SEND_FLAGS);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Puffer voll – später erneut");
        if (errno == EPIPE || errno == ECONNRESET) return closed();
        return nhal_posix_error(errno);
    }
    if (sent) *sent = (size_t)n;
    return nhal_status_ok();
}

static nhal_status ls_recv(nhal_ipc_socket* s, void* buf, size_t cap, size_t* got) {
    if (got) *got = 0;
    if (!s || s->server || !buf || !cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Verbindung oder Puffer fehlen");
    ssize_t n;
    do {
        n = recv(s->fd, buf, cap, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
        if (errno == ECONNRESET) return closed();
        return nhal_posix_error(errno);
    }
    if (n == 0) return closed();
    if (got) *got = (size_t)n;
    return nhal_status_ok();
}

static nhal_status ls_wait(nhal_ipc_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !events || (events & ~(uint32_t)(NHAL_IPC_READABLE | NHAL_IPC_WRITABLE)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder Ereignisse fehlen");
    struct pollfd p = { s->fd, 0, 0 };
    if (events & NHAL_IPC_READABLE) p.events |= POLLIN;
    if (events & NHAL_IPC_WRITABLE) p.events |= POLLOUT;
    const uint64_t ms64 = timeout_ns == UINT64_MAX ? UINT64_MAX : (timeout_ns + 999999u) / 1000000u;
    const int ms = ms64 > 0x7fffffffu ? -1 : (int)ms64;
    int rc;
    do {
        rc = poll(&p, 1, ms);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) return nhal_posix_error(errno);
    if (rc == 0) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
    uint32_t r = 0;
    if (p.revents & (POLLIN | POLLHUP | POLLERR)) r |= events & NHAL_IPC_READABLE; /* Schließen lässt recv() antworten */
    if (p.revents & (POLLOUT | POLLERR)) r |= events & NHAL_IPC_WRITABLE;
    if (ready) *ready = r;
    return r ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Nicht bereit");
}

static void ls_close(nhal_ipc_socket* s) {
    if (!s) return;
    close(s->fd);
    if (s->server && s->path[0]) {
        unlink(s->path); /* Socket, dann Sperrdatei entfernen – noch unter der Sperre */
        char lock_path[sizeof s->path + 8];
        snprintf(lock_path, sizeof lock_path, "%s.lock", s->path);
        unlink(lock_path);
    }
    if (s->lock >= 0) close(s->lock);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_ipc_local_socket_v1 table = {
    sizeof(nhal_ipc_local_socket_v1), ls_listen, ls_accept, ls_connect, ls_send, ls_recv, ls_wait, ls_close,
};

const nhal_feature_impl nhal_impl_ipc_local_socket = { 1u, feature_init, feature_shutdown, &table };
