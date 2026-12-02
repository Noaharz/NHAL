/*
 * ipc.local_socket – Xernel (ab 0.38.0) über Endpunkte, Call/Reply und den
 * Namensdienst.
 *
 * Xernel kennt Nachrichten (ein Wort + bis zu 104 Bytes), keinen Bytestrom.
 * NHAL baut den Strom so:
 *   - Ein Prozess, der lauscht, legt einmal einen Endpunkt an und startet einen
 *     Empfangs-Thread. Unter dem Namen registriert er eine Kopie des Endpunkts
 *     mit einer Marke (Badge) für diesen Server.
 *   - connect() schlägt den Namen nach und ruft CONNECT. Der Server legt die
 *     Verbindung an und antwortet mit einer eigenen Kopie des Endpunkts, deren
 *     Marke die Verbindung benennt.
 *   - Alles Weitere ruft der Client: DATA (bis zu 104 Bytes hin), PULL (bis zu
 *     104 Bytes zurück), PROBE (lesbar/schreibbar?) und CLOSE. Der Client
 *     braucht dadurch keinen eigenen Endpunkt und keinen Thread.
 *   - Auf der Serverseite liegen beide Richtungen in Ringpuffern (je 64 KiB).
 *     Der Empfangs-Thread füllt und leert sie; wait() der Serverseite wartet
 *     auf einer Bedingungsvariable.
 *
 * Unterschiede, die NHAL beschreibt statt versteckt:
 *   - wait() auf der Clientseite fragt im Millisekundentakt nach: Der Client
 *     hat keinen eigenen Endpunkt, auf dem er warten könnte.
 *   - Stirbt der Server, scheitern die Calls des Clients sofort (EPIPE); die
 *     Verbindung gilt dann als geschlossen. Antwortet ein lebender Server
 *     5 s lang nicht, gilt sie ebenso als geschlossen.
 *   - Der Endpunkt lebt so lange wie der Prozess: Ein Prozess belegt
 *     höchstens einen, auch nach close() und shutdown. Namen toter Server
 *     räumt der Namensdienst selbst ab.
 *   - Namen gehen mit dem Präfix "nhal." an den Namensdienst (höchstens 64
 *     Bytes); längere NHAL-Namen werden mit einer Prüfsumme gekürzt.
 *   - Höchstens 16 Server und 64 Verbindungen je Prozess.
 */
#include "nhal/features/ipc/local_socket.h"
#include "nhal/nhal_backend.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xernel/ipc.h>

enum { RING = 64 * 1024, MAX_LISTENERS = 16, MAX_CONNS = 64, CHUNK = XERNEL_MSG_DATA };

/* Operationen im Wort der Nachricht. */
enum { OP_CONNECT = 1, OP_DATA, OP_PULL, OP_PROBE, OP_CLOSE, OP_STOP };
/* Antworten: Bits für PROBE, W_CLOSED für DATA und PULL. */
enum { P_READ = 1, P_WRITE = 2, P_CLOSED = 4 };
#define W_CLOSED (1ull << 63)
#define W_GONE UINT64_MAX /* vor Xernel 0.38: niemand konnte antworten */
#define CALL_TIMEOUT_NS 5000000000ull /* länger antwortet ein lebender Server nie */

typedef struct ring {
    unsigned char* d;
    size_t head, len;
} ring;

typedef struct conn {
    bool used, accepted, client_closed, server_closed;
    uint64_t badge, listener;
    ring in;  /* Client → Server */
    ring out; /* Server → Client */
} conn;

typedef struct listener {
    bool used;
    uint64_t badge;
    char name[65];
} listener;

enum { K_LISTENER = 1, K_SERVER_CONN, K_CLIENT };

struct nhal_ipc_socket {
    int kind;
    uint64_t badge;     /* Server und Serverseite: Marke in den Tabellen */
    xernel_slot_t slot; /* Client: Kopie des Server-Endpunkts mit Marke */
};

static const nhal_allocator* g_alloc;

static struct {
    pthread_mutex_t m;
    pthread_cond_t cv;
    bool running;
    xernel_slot_t ep; /* unmarkiert; XERNEL_NO_CAP = noch keiner */
    pthread_t thread;
    uint64_t next_badge;
    listener ls[MAX_LISTENERS];
    conn cs[MAX_CONNS];
} G;

/* ── Hilfen ─────────────────────────────────────────────────────────────── */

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

/* "nhal." + Name; über 55 Zeichen: 47 Zeichen + '~' + FNV-1a als 8 Hex-Ziffern.
 * '~' ist in NHAL-Namen verboten, also gibt es keine Überschneidung. */
static void service_name(const char* n, char out[65]) {
    const size_t len = strlen(n);
    if (len <= 55) {
        snprintf(out, 65, "nhal.%s", n);
        return;
    }
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) h = (h ^ (unsigned char)n[i]) * 16777619u;
    snprintf(out, 65, "nhal.%.47s~%08x", n, (unsigned)h);
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static size_t ring_put(ring* r, const unsigned char* src, size_t n) {
    const size_t room = RING - r->len;
    if (n > room) n = room;
    for (size_t i = 0; i < n; ++i) r->d[(r->head + r->len + i) % RING] = src[i];
    r->len += n;
    return n;
}

static size_t ring_take(ring* r, unsigned char* dst, size_t n) {
    if (n > r->len) n = r->len;
    for (size_t i = 0; i < n; ++i) dst[i] = r->d[(r->head + i) % RING];
    r->head = (r->head + n) % RING;
    r->len -= n;
    return n;
}

static listener* find_listener(uint64_t badge) {
    for (int i = 0; i < MAX_LISTENERS; ++i)
        if (G.ls[i].used && G.ls[i].badge == badge) return &G.ls[i];
    return NULL;
}

static conn* find_conn(uint64_t badge) {
    for (int i = 0; i < MAX_CONNS; ++i)
        if (G.cs[i].used && G.cs[i].badge == badge) return &G.cs[i];
    return NULL;
}

/* Gibt die Verbindung frei, sobald beide Seiten geschlossen haben. */
static void conn_maybe_free(conn* c) {
    if (!c->client_closed || !c->server_closed) return;
    g_alloc->free(g_alloc->user, c->in.d, RING);
    g_alloc->free(g_alloc->user, c->out.d, RING);
    memset(c, 0, sizeof *c);
}

/* ── Empfangs-Thread ────────────────────────────────────────────────────── */

/* Bearbeitet eine Nachricht unter G.m; *give = Cap für die Antwort. */
static bool handle(struct xernel_msg* m, xernel_slot_t* give) {
    const uint64_t op = m->word, badge = m->badge;
    struct xernel_msg a;
    memset(&a, 0, sizeof a);
    *give = XERNEL_NO_CAP;
    if (op == OP_STOP && badge == 0) {
        *m = a;
        return false;
    }
    if (op == OP_CONNECT) {
        a.word = 1; /* niemand lauscht */
        const listener* l = find_listener(badge);
        conn* c = NULL;
        for (int i = 0; l && i < MAX_CONNS && !c; ++i)
            if (!G.cs[i].used) c = &G.cs[i];
        if (l && c) {
            unsigned char* in = (unsigned char*)g_alloc->alloc(g_alloc->user, RING, 16);
            unsigned char* out = (unsigned char*)g_alloc->alloc(g_alloc->user, RING, 16);
            const uint64_t b = G.next_badge++;
            xernel_slot_t s = XERNEL_NO_CAP;
            if (in && out && xernel_cap_mint(G.ep, b, &s) == 0) {
                memset(c, 0, sizeof *c);
                c->used = true;
                c->badge = b;
                c->listener = badge;
                c->in.d = in;
                c->out.d = out;
                *give = s;
                a.word = 0;
            } else {
                if (in) g_alloc->free(g_alloc->user, in, RING);
                if (out) g_alloc->free(g_alloc->user, out, RING);
                a.word = 2; /* kein Platz */
            }
        }
    } else {
        conn* c = find_conn(badge);
        const bool gone = !c || c->server_closed;
        switch (op) {
        case OP_DATA:
            if (gone || m->len > CHUNK) a.word = W_CLOSED;
            else a.word = ring_put(&c->in, m->data, (size_t)m->len);
            break;
        case OP_PULL: {
            uint64_t want = CHUNK;
            if (m->len >= 8) memcpy(&want, m->data, 8);
            if (want > CHUNK) want = CHUNK;
            a.len = c ? ring_take(&c->out, a.data, (size_t)want) : 0;
            if (a.len == 0 && gone) a.word = W_CLOSED;
            break;
        }
        case OP_PROBE:
            if (!c) a.word = P_READ | P_WRITE | P_CLOSED;
            else {
                if (c->out.len || c->server_closed) a.word |= P_READ;
                if (c->in.len < RING || c->server_closed) a.word |= P_WRITE;
                if (c->server_closed) a.word |= P_CLOSED;
            }
            break;
        case OP_CLOSE:
            if (c) {
                c->client_closed = true;
                conn_maybe_free(c);
            }
            break;
        default: a.word = W_CLOSED; break;
        }
    }
    *m = a;
    pthread_cond_broadcast(&G.cv);
    return true;
}

static void* rx_main(void* arg) {
    (void)arg;
    int failures = 0;
    for (;;) {
        struct xernel_msg m;
        memset(&m, 0, sizeof m);
        xernel_slot_t cap = XERNEL_NO_CAP, reply = XERNEL_NO_CAP;
        if (xernel_recv(G.ep, &m, &cap, &reply) != 0) {
            if (++failures > 100) break; /* Endpunkt kaputt: lieber aufhören als kreiseln */
            usleep(1000);
            continue;
        }
        failures = 0;
        if (cap != XERNEL_NO_CAP) xernel_slot_free(cap); /* NHAL schickt nie Caps mit */
        xernel_slot_t give = XERNEL_NO_CAP;
        pthread_mutex_lock(&G.m);
        const bool go_on = handle(&m, &give);
        pthread_mutex_unlock(&G.m);
        if (reply != XERNEL_NO_CAP) xernel_reply(reply, &m, give);
        if (give != XERNEL_NO_CAP) xernel_slot_free(give);
        if (!go_on) break;
    }
    return NULL;
}

/* Legt beim ersten listen() Endpunkt und Thread an. Unter G.m. */
static nhal_status ensure_running(void) {
    if (G.running) return nhal_status_ok();
    if (G.ep == XERNEL_NO_CAP && xernel_endpoint_new(&G.ep) != 0) {
        G.ep = XERNEL_NO_CAP;
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Xernel gibt keinen Endpunkt her (Budget oder Grenze erreicht)");
    }
    if (pthread_create(&G.thread, NULL, rx_main, NULL) != 0)
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Empfangs-Thread lässt sich nicht starten");
    G.running = true;
    return nhal_status_ok();
}

/* ── Client: ein Call auf die Verbindung ───────────────────────────────── */

static bool client_call(nhal_ipc_socket* s, uint64_t op, const void* data, size_t len, struct xernel_msg* out) {
    memset(out, 0, sizeof *out);
    out->word = op;
    out->len = len;
    if (len) memcpy(out->data, data, len);
    if (xernel_call_timeout(s->slot, out, XERNEL_NO_CAP, NULL, CALL_TIMEOUT_NS) != 0) return false; /* EPIPE, ETIMEDOUT */
    return out->word != W_GONE;
}

static nhal_ipc_socket* new_socket(int kind) {
    nhal_ipc_socket* s = (nhal_ipc_socket*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_ipc_socket));
    if (s) {
        s->kind = kind;
        s->badge = 0;
        s->slot = XERNEL_NO_CAP;
    }
    return s;
}

/* ── Tabelle ────────────────────────────────────────────────────────────── */

static nhal_status ls_listen(const char* name, nhal_ipc_socket** server) {
    if (!server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "server ist NULL");
    *server = NULL;
    if (!valid_name(name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name: 1–64 Zeichen aus A–Z, a–z, 0–9, . _ -");
    nhal_ipc_socket* s = new_socket(K_LISTENER);
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    pthread_mutex_lock(&G.m);
    nhal_status st = ensure_running();
    listener* l = NULL;
    for (int i = 0; st.code == NHAL_OK && i < MAX_LISTENERS && !l; ++i)
        if (!G.ls[i].used) l = &G.ls[i];
    if (st.code == NHAL_OK && !l) st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Höchstens 16 Server je Prozess");
    xernel_slot_t minted = XERNEL_NO_CAP;
    const uint64_t badge = G.next_badge++;
    if (st.code == NHAL_OK && xernel_cap_mint(G.ep, badge, &minted) != 0)
        st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Keine Cap-Plätze mehr frei");
    if (st.code == NHAL_OK) {
        service_name(name, l->name);
        if (xernel_name_register(l->name, minted) != 0) {
            const int e = errno;
            st = e == EEXIST  ? nhal_status_error(NHAL_ERR_BUSY, "Unter dem Namen lauscht schon ein Server")
                 : e == ENOSYS ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Namensdienst erreichbar")
                 : e == ENOSPC ? nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Der Namensdienst ist voll")
                               : nhal_status_error(NHAL_ERR_IO, "Der Namensdienst lehnt den Namen ab");
        } else {
            l->used = true;
            l->badge = badge;
            s->badge = badge;
        }
    }
    pthread_mutex_unlock(&G.m);
    if (minted != XERNEL_NO_CAP) xernel_slot_free(minted); /* der Namensdienst hat seine Kopie */
    if (st.code != NHAL_OK) {
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return st;
    }
    *server = s;
    return nhal_status_ok();
}

static bool pending_of(uint64_t listener_badge, conn** first) {
    conn* best = NULL;
    for (int i = 0; i < MAX_CONNS; ++i) {
        conn* c = &G.cs[i];
        if (c->used && !c->accepted && !c->server_closed && c->listener == listener_badge && (!best || c->badge < best->badge))
            best = c;
    }
    if (first) *first = best;
    return best != NULL;
}

static nhal_status ls_accept(nhal_ipc_socket* server, nhal_ipc_socket** connection) {
    if (!server || !connection || server->kind != K_LISTENER)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "server ist kein lauschender Socket");
    *connection = NULL;
    nhal_ipc_socket* s = new_socket(K_SERVER_CONN);
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    pthread_mutex_lock(&G.m);
    conn* c = NULL;
    const bool got = pending_of(server->badge, &c);
    if (got) {
        c->accepted = true;
        s->badge = c->badge;
    }
    pthread_mutex_unlock(&G.m);
    if (!got) {
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet keine Verbindung");
    }
    *connection = s;
    return nhal_status_ok();
}

static nhal_status ls_connect(const char* name, nhal_ipc_socket** connection) {
    if (!connection) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "connection ist NULL");
    *connection = NULL;
    if (!valid_name(name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name: 1–64 Zeichen aus A–Z, a–z, 0–9, . _ -");
    char full[65];
    service_name(name, full);
    xernel_slot_t l = XERNEL_NO_CAP;
    if (xernel_name_lookup(full, &l) != 0) {
        const int e = errno;
        return e == ENOENT   ? nhal_status_error(NHAL_ERR_NOT_FOUND, "Niemand lauscht unter dem Namen")
               : e == ENOSYS ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Namensdienst erreichbar")
               : e == EMFILE ? nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Keine Cap-Plätze mehr frei")
                             : nhal_status_error(NHAL_ERR_IO, "Der Namensdienst lehnt die Anfrage ab");
    }
    struct xernel_msg m;
    memset(&m, 0, sizeof m);
    m.word = OP_CONNECT;
    xernel_slot_t got = XERNEL_NO_CAP;
    const int rc = xernel_call_timeout(l, &m, XERNEL_NO_CAP, &got, CALL_TIMEOUT_NS);
    xernel_slot_free(l);
    if (rc != 0 || m.word != 0 || got == XERNEL_NO_CAP) {
        if (got != XERNEL_NO_CAP) xernel_slot_free(got);
        if (rc == 0 && m.word == 2) return nhal_status_error(NHAL_ERR_BUSY, "Der Server hat keinen Platz für weitere Verbindungen");
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "Niemand lauscht unter dem Namen");
    }
    nhal_ipc_socket* s = new_socket(K_CLIENT);
    if (!s) {
        struct xernel_msg bye;
        memset(&bye, 0, sizeof bye);
        bye.word = OP_CLOSE;
        xernel_call_timeout(got, &bye, XERNEL_NO_CAP, NULL, CALL_TIMEOUT_NS);
        xernel_slot_free(got);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    s->slot = got;
    *connection = s;
    return nhal_status_ok();
}

static nhal_status ls_send(nhal_ipc_socket* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (!s || !sent || (size && !data) || s->kind == K_LISTENER)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, data oder sent fehlt");
    const unsigned char* p = (const unsigned char*)data;
    size_t done = 0;
    if (s->kind == K_CLIENT) {
        while (done < size) {
            const size_t n = size - done < CHUNK ? size - done : CHUNK;
            struct xernel_msg m;
            if (!client_call(s, OP_DATA, p + done, n, &m) || m.word == W_CLOSED) {
                if (done) break;
                return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Die Gegenstelle hat geschlossen");
            }
            done += (size_t)m.word;
            if (m.word < n) break; /* Puffer der Gegenstelle voll */
        }
    } else {
        pthread_mutex_lock(&G.m);
        conn* c = find_conn(s->badge);
        if (!c || c->client_closed) {
            pthread_mutex_unlock(&G.m);
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Die Gegenstelle hat geschlossen");
        }
        done = ring_put(&c->out, p, size);
        pthread_mutex_unlock(&G.m);
    }
    *sent = done;
    if (size && !done) return nhal_status_error(NHAL_ERR_BUSY, "Der Puffer der Gegenstelle ist voll");
    return nhal_status_ok();
}

static nhal_status ls_recv(nhal_ipc_socket* s, void* buffer, size_t capacity, size_t* received) {
    if (received) *received = 0;
    if (!s || !received || (capacity && !buffer) || s->kind == K_LISTENER)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket, buffer oder received fehlt");
    unsigned char* p = (unsigned char*)buffer;
    size_t got = 0;
    bool closed = false;
    if (s->kind == K_CLIENT) {
        while (got < capacity) {
            const uint64_t want = capacity - got;
            struct xernel_msg m;
            if (!client_call(s, OP_PULL, &want, sizeof want, &m)) {
                closed = true;
                break;
            }
            if (m.word == W_CLOSED) closed = true;
            const size_t n = m.len <= want ? (size_t)m.len : (size_t)want;
            memcpy(p + got, m.data, n);
            got += n;
            if (n < CHUNK) break; /* mehr ist gerade nicht da */
        }
    } else {
        pthread_mutex_lock(&G.m);
        conn* c = find_conn(s->badge);
        if (c) got = ring_take(&c->in, p, capacity);
        closed = !c || c->client_closed;
        pthread_mutex_unlock(&G.m);
    }
    *received = got;
    if (got || !capacity) return nhal_status_ok();
    return closed ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Die Gegenstelle hat geschlossen")
                  : nhal_status_error(NHAL_ERR_BUSY, "Gerade ist nichts da");
}

/* Bereitschaft unter G.m (Server und Serverseite). */
static uint32_t local_ready(const nhal_ipc_socket* s, uint32_t events) {
    uint32_t r = 0;
    if (s->kind == K_LISTENER) {
        if (pending_of(s->badge, NULL)) r |= NHAL_IPC_READABLE;
    } else {
        const conn* c = find_conn(s->badge);
        if (!c || c->client_closed || c->in.len) r |= NHAL_IPC_READABLE;
        if (!c || c->client_closed || c->out.len < RING) r |= NHAL_IPC_WRITABLE;
    }
    return r & events;
}

static nhal_status ls_wait(nhal_ipc_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !ready) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder ready fehlt");
    events &= NHAL_IPC_READABLE | NHAL_IPC_WRITABLE;
    const uint64_t start = now_ns();
    const uint64_t end = timeout_ns > UINT64_MAX - start ? UINT64_MAX : start + timeout_ns;
    if (s->kind == K_CLIENT) {
        for (;;) {
            struct xernel_msg m;
            uint32_t r = NHAL_IPC_READABLE | NHAL_IPC_WRITABLE; /* Gegenstelle weg: beides meldet den Fehler */
            if (client_call(s, OP_PROBE, NULL, 0, &m))
                r = ((m.word & P_READ) ? NHAL_IPC_READABLE : 0u) | ((m.word & P_WRITE) ? NHAL_IPC_WRITABLE : 0u);
            r &= events;
            if (r) {
                *ready = r;
                return nhal_status_ok();
            }
            const uint64_t now = now_ns();
            if (now >= end) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
            const uint64_t left_us = (end - now) / 1000u;
            usleep((unsigned)(left_us < 1000u ? (left_us ? left_us : 1u) : 1000u));
        }
    }
    pthread_mutex_lock(&G.m);
    for (;;) {
        const uint32_t r = local_ready(s, events);
        if (r) {
            pthread_mutex_unlock(&G.m);
            *ready = r;
            return nhal_status_ok();
        }
        if (now_ns() >= end) break;
        /* Xernel: timedwait misst auf CLOCK_MONOTONIC */
        struct timespec ts = { (time_t)(end / 1000000000u), (long)(end % 1000000000u) };
        pthread_cond_timedwait(&G.cv, &G.m, &ts);
    }
    pthread_mutex_unlock(&G.m);
    return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
}

static void ls_close(nhal_ipc_socket* s) {
    if (!s) return;
    if (s->kind == K_CLIENT) {
        struct xernel_msg m;
        client_call(s, OP_CLOSE, NULL, 0, &m);
        xernel_slot_free(s->slot);
    } else {
        pthread_mutex_lock(&G.m);
        if (s->kind == K_LISTENER) {
            listener* l = find_listener(s->badge);
            if (l) {
                xernel_name_unregister(l->name);
                for (int i = 0; i < MAX_CONNS; ++i) {
                    conn* c = &G.cs[i];
                    if (c->used && !c->accepted && c->listener == l->badge) {
                        c->server_closed = true;
                        conn_maybe_free(c);
                    }
                }
                memset(l, 0, sizeof *l);
            }
        } else {
            conn* c = find_conn(s->badge);
            if (c) {
                c->server_closed = true;
                conn_maybe_free(c);
            }
        }
        pthread_cond_broadcast(&G.cv);
        pthread_mutex_unlock(&G.m);
    }
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

/* ── Feature ────────────────────────────────────────────────────────────── */

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    const xernel_slot_t keep = G.ep; /* ein früherer Endpunkt bleibt nutzbar */
    memset(&G, 0, sizeof G);
    G.ep = keep == 0 ? XERNEL_NO_CAP : keep;
    G.next_badge = 1;
    pthread_mutex_init(&G.m, NULL);
    pthread_cond_init(&G.cv, NULL);
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    if (G.running) {
        struct xernel_msg m;
        memset(&m, 0, sizeof m);
        m.word = OP_STOP;
        if (xernel_call(G.ep, &m, XERNEL_NO_CAP, NULL) == 0) pthread_join(G.thread, NULL);
        else pthread_detach(G.thread);
        G.running = false;
    }
    for (int i = 0; i < MAX_LISTENERS; ++i)
        if (G.ls[i].used) xernel_name_unregister(G.ls[i].name);
    for (int i = 0; i < MAX_CONNS; ++i) {
        conn* c = &G.cs[i];
        if (!c->used) continue;
        c->client_closed = c->server_closed = true;
        conn_maybe_free(c);
    }
    pthread_cond_destroy(&G.cv);
    pthread_mutex_destroy(&G.m);
    g_alloc = NULL;
}

static const nhal_ipc_local_socket_v1 table = {
    sizeof(nhal_ipc_local_socket_v1), ls_listen, ls_accept, ls_connect, ls_send, ls_recv, ls_wait, ls_close,
};

const nhal_feature_impl nhal_impl_ipc_local_socket = { 1u, feature_init, feature_shutdown, &table };
