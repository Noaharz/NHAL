/*
 * net.http – eigener HTTP/1.1-Client über TCP; macOS, Linux, Windows.
 *
 * Wie net.websocket: alles nicht blockierend, jeder Aufruf pumpt einmal
 * (Verbindung fertigstellen, TLS-Handshake, Anfrage schreiben, Antwort
 * lesen). Die Antwort wird in einen Puffer gelesen, der Kopf einmal
 * zerlegt, der Inhalt (Content-Length, chunked oder bis zum Ende der
 * Verbindung) in einen zweiten Puffer dekodiert, aus dem read() nimmt.
 * Ist dieser Puffer voll (1 MiB), liest NHAL nicht weiter vom Socket.
 * Eine Verbindung je Anfrage (Connection: close).
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "common/net/sock.h"

#include "nhal/features/net/http.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const nhal_allocator* g_alloc;
#if defined(_WIN32)
static bool g_wsa;
#endif

#include "common/net/tls.h"

#define MAX_HEAD (64u * 1024u)
#define MAX_AHEAD (1024u * 1024u)
#define MAX_REDIRECTS 5
#define DEFAULT_TIMEOUT_NS (30ull * 1000000000ull)

typedef struct buf {
    unsigned char* d;
    size_t len, cap;
} buf;

static bool buf_add(buf* b, const void* p, size_t n) {
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096u;
        while (cap < b->len + n) cap *= 2u;
        unsigned char* d = (unsigned char*)g_alloc->alloc(g_alloc->user, cap, 16);
        if (!d) return false;
        if (b->len) memcpy(d, b->d, b->len);
        if (b->d) g_alloc->free(g_alloc->user, b->d, b->cap);
        b->d = d;
        b->cap = cap;
    }
    if (n) memcpy(b->d + b->len, p, n);
    b->len += n;
    return true;
}

static void buf_eat(buf* b, size_t n) {
    if (n >= b->len) {
        b->len = 0;
        return;
    }
    memmove(b->d, b->d + n, b->len - n);
    b->len -= n;
}

static void buf_free(buf* b) {
    if (b->d) g_alloc->free(g_alloc->user, b->d, b->cap);
    memset(b, 0, sizeof *b);
}

static bool buf_str(buf* b, const char* s) { return buf_add(b, s, strlen(s)); }

typedef enum body_mode { BODY_NONE, BODY_LENGTH, BODY_CHUNKED, BODY_UNTIL_CLOSE } body_mode;
typedef enum chunk_state { CH_SIZE, CH_DATA, CH_DATA_END, CH_TRAILER } chunk_state;

struct nhal_http_request {
    /* Anfrage (für Weiterleitungen aufbewahrt) */
    char method[16];
    char* url;
    size_t url_cap;
    buf extra_headers; /* "Name: Wert\r\n"… */
    buf body_out;      /* Inhalt der Anfrage */
    uint32_t flags;
    char ca_file[1024];
    uint64_t deadline;
    int redirects;
    /* Verbindung */
    sock_t fd;
    nhal_tls* tls;
    bool use_tls, tls_ready, connecting;
    char host[256];
    buf out; /* noch zu schreiben */
    buf in;  /* gelesen, noch nicht verarbeitet */
    bool peer_closed;
    /* Antwort */
    nhal_status failed; /* code != OK: endgültig gescheitert */
    bool have_head;
    uint32_t code;
    buf head; /* Kopfzeilen: "name\0wert\0"… (name klein geschrieben) */
    body_mode mode;
    uint64_t remaining; /* BODY_LENGTH bzw. im aktuellen Chunk */
    chunk_state cstate;
    bool body_done;
    buf body; /* dekodierter Inhalt für read() */
    bool head_request;
};

static nhal_status err(nhal_code c, const char* why) { return nhal_status_error(c, why); }

static uint64_t now_ns(void) {
#if defined(_WIN32)
    return GetTickCount64() * 1000000ull;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static bool eq_nocase(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return false;
    }
    return true;
}

/* ── URL ──────────────────────────────────────────────────────────────── */

typedef struct url_parts {
    bool tls;
    char host[256];
    char port[8];
    const char* path; /* ab "/" (oder "" = "/") */
    bool explicit_port;
} url_parts;

static nhal_status parse_url(const char* url, url_parts* u) {
    memset(u, 0, sizeof *u);
    const char* p;
    if (!strncmp(url, "http://", 7)) {
        p = url + 7;
    } else if (!strncmp(url, "https://", 8)) {
        p = url + 8;
        u->tls = true;
    } else {
        return err(NHAL_ERR_INVALID_ARGUMENT, "URL muss mit http:// oder https:// beginnen");
    }
    strcpy(u->port, u->tls ? "443" : "80");
    const char* rest;
    if (*p == '[') {
        const char* e = strchr(p, ']');
        if (!e || (size_t)(e - p - 1) >= sizeof u->host || e == p + 1) return err(NHAL_ERR_INVALID_ARGUMENT, "Ungültige IPv6-Adresse in der URL");
        memcpy(u->host, p + 1, (size_t)(e - p - 1));
        u->host[e - p - 1] = '\0';
        rest = e + 1;
    } else {
        const size_t n = strcspn(p, ":/?#");
        if (!n || n >= sizeof u->host) return err(NHAL_ERR_INVALID_ARGUMENT, "Rechnername fehlt oder ist zu lang");
        memcpy(u->host, p, n);
        u->host[n] = '\0';
        rest = p + n;
    }
    if (*rest == ':') {
        const size_t n = strcspn(rest + 1, "/?#");
        if (!n || n >= sizeof u->port) return err(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Port in der URL");
        for (size_t i = 0; i < n; ++i) {
            if (rest[1 + i] < '0' || rest[1 + i] > '9') return err(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Port in der URL");
        }
        memcpy(u->port, rest + 1, n);
        u->port[n] = '\0';
        u->explicit_port = true;
        rest += 1 + n;
    }
    u->path = rest;
    for (const char* c = url; *c; ++c) {
        if ((unsigned char)*c <= 0x20 || *c == 0x7F) return err(NHAL_ERR_INVALID_ARGUMENT, "URL enthält Leer- oder Steuerzeichen");
    }
    return nhal_status_ok();
}

static bool set_url(nhal_http_request* r, const char* url) {
    const size_t n = strlen(url) + 1;
    if (n > r->url_cap) {
        char* u = (char*)g_alloc->alloc(g_alloc->user, n, 1);
        if (!u) return false;
        if (r->url) g_alloc->free(g_alloc->user, r->url, r->url_cap);
        r->url = u;
        r->url_cap = n;
    }
    memmove(r->url, url, n);
    return true;
}

/* ── Verbindung ───────────────────────────────────────────────────────── */

static void drop_connection(nhal_http_request* r) {
    if (r->tls) tls_free(r->tls);
    r->tls = NULL;
    if (r->fd != BAD_SOCK) sock_close(r->fd);
    r->fd = BAD_SOCK;
}

static void fail(nhal_http_request* r, nhal_code code, const char* why) {
    if (r->failed.code == NHAL_OK) r->failed = err(code, why);
    drop_connection(r);
}

/* Verbindung zur aktuellen URL aufbauen und die Anfrage in out legen. */
static nhal_status open_request(nhal_http_request* r) {
    url_parts u;
    nhal_status s = parse_url(r->url, &u);
    if (!nhal_ok(s)) return s;
    drop_connection(r);
    buf_free(&r->out);
    buf_free(&r->in);
    buf_free(&r->head);
    buf_free(&r->body);
    r->have_head = false;
    r->code = 0;
    r->mode = BODY_NONE;
    r->body_done = false;
    r->peer_closed = false;
    r->tls_ready = false;
    r->use_tls = u.tls;
    memcpy(r->host, u.host, sizeof r->host);

    /* Anfrage zusammensetzen */
    bool ok = buf_str(&r->out, r->method) && buf_str(&r->out, " ") && buf_str(&r->out, u.path[0] == '/' ? "" : "/");
    const size_t path_len = strcspn(u.path, "#");
    ok = ok && buf_add(&r->out, u.path, path_len) && buf_str(&r->out, " HTTP/1.1\r\nHost: ");
    const bool v6 = strchr(u.host, ':') != NULL;
    ok = ok && (!v6 || buf_str(&r->out, "[")) && buf_str(&r->out, u.host) && (!v6 || buf_str(&r->out, "]"));
    if (u.explicit_port) ok = ok && buf_str(&r->out, ":") && buf_str(&r->out, u.port);
    ok = ok && buf_str(&r->out, "\r\nConnection: close\r\nUser-Agent: nhal\r\n");
    const bool wants_length = r->body_out.len || !strcmp(r->method, "POST") || !strcmp(r->method, "PUT") || !strcmp(r->method, "PATCH");
    if (wants_length) {
        char cl[48];
        snprintf(cl, sizeof cl, "Content-Length: %llu\r\n", (unsigned long long)r->body_out.len);
        ok = ok && buf_str(&r->out, cl);
    }
    ok = ok && buf_add(&r->out, r->extra_headers.d, r->extra_headers.len) && buf_str(&r->out, "\r\n");
    ok = ok && buf_add(&r->out, r->body_out.d, r->body_out.len);
    if (!ok) return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Anfrage");

    s = sock_open(u.host, u.port, &r->fd);
    if (!nhal_ok(s)) return s;
    r->connecting = true;
    return nhal_status_ok();
}

/* Senden/Empfangen: >0 Bytes, 0 = würde blockieren, -1 = Ende/Fehler. */
static long io_send(nhal_http_request* r, const void* p, size_t n) {
    if (r->use_tls) return tls_write(r->tls, p, n);
    const int chunk = n > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)n;
    const int k = (int)send(r->fd, (const char*)p, IO_LEN(chunk), SEND_FLAGS);
    if (k > 0) return k;
    return (k < 0 && WOULD_BLOCK(sock_err())) ? 0 : -1;
}

static long io_recv(nhal_http_request* r, void* p, size_t n) {
    if (r->use_tls) return tls_read(r->tls, p, n);
    const int k = (int)recv(r->fd, (char*)p, IO_LEN(n > 0x7FFFFFFFu ? 0x7FFFFFFFu : n), 0);
    if (k > 0) return k;
    return (k < 0 && WOULD_BLOCK(sock_err())) ? 0 : -1;
}

/* ── Antwort zerlegen ─────────────────────────────────────────────────── */

static const char* find_header(nhal_http_request* r, const char* name, size_t* index_inout) {
    size_t pos = index_inout ? *index_inout : 0;
    while (pos < r->head.len) {
        const char* n = (const char*)r->head.d + pos;
        const size_t nl = strlen(n);
        const char* v = n + nl + 1;
        const size_t vl = strlen(v);
        pos += nl + 1 + vl + 1;
        if (strlen(name) == nl && eq_nocase(n, name, nl)) {
            if (index_inout) *index_inout = pos;
            return v;
        }
    }
    if (index_inout) *index_inout = pos;
    return NULL;
}

/* Kopf ab in->d[0..end) zerlegen. false = kaputt. */
static bool parse_head(nhal_http_request* r, size_t end) {
    const char* s = (const char*)r->in.d;
    /* Statuszeile: HTTP/1.x NNN Text */
    if (end < 12 || strncmp(s, "HTTP/1.", 7) != 0 || s[8] != ' ') return false;
    if (s[9] < '1' || s[9] > '5' || s[10] < '0' || s[10] > '9' || s[11] < '0' || s[11] > '9') return false;
    r->code = (uint32_t)((s[9] - '0') * 100 + (s[10] - '0') * 10 + (s[11] - '0'));
    size_t pos = 0;
    while (pos < end && s[pos] != '\n') ++pos;
    ++pos;
    while (pos < end) {
        size_t eol = pos;
        while (eol < end && s[eol] != '\n') ++eol;
        size_t line_end = eol;
        if (line_end > pos && s[line_end - 1] == '\r') --line_end;
        if (line_end == pos) break; /* Leerzeile */
        const char* colon = memchr(s + pos, ':', line_end - pos);
        if (!colon || colon == s + pos) return false;
        const size_t nl = (size_t)(colon - (s + pos));
        size_t vs = nl + 1;
        while (pos + vs < line_end && (s[pos + vs] == ' ' || s[pos + vs] == '\t')) ++vs;
        size_t ve = line_end - pos;
        while (ve > vs && (s[pos + ve - 1] == ' ' || s[pos + ve - 1] == '\t')) --ve;
        for (size_t i = 0; i < nl; ++i) {
            const char c = (char)lower((unsigned char)s[pos + i]);
            if (!buf_add(&r->head, &c, 1)) return false;
        }
        const char zero = 0;
        if (!buf_add(&r->head, &zero, 1) || !buf_add(&r->head, s + pos + vs, ve - vs) || !buf_add(&r->head, &zero, 1)) return false;
        pos = eol + 1;
    }
    /* Inhalt: Art bestimmen */
    const char* te = find_header(r, "transfer-encoding", NULL);
    const char* cl = find_header(r, "content-length", NULL);
    if (r->head_request || r->code == 204 || r->code == 304 || (r->code >= 100 && r->code < 200)) {
        r->mode = BODY_NONE;
    } else if (te) {
        /* Nur chunked (als letzte Kodierung) verstehen wir. */
        const size_t tl = strlen(te);
        if (tl < 7 || !eq_nocase(te + tl - 7, "chunked", 7)) return false;
        r->mode = BODY_CHUNKED;
        r->cstate = CH_SIZE;
    } else if (cl) {
        uint64_t v = 0;
        if (!*cl) return false;
        for (const char* c = cl; *c; ++c) {
            if (*c < '0' || *c > '9' || v > (UINT64_MAX - 9) / 10) return false;
            v = v * 10 + (uint64_t)(*c - '0');
        }
        r->mode = BODY_LENGTH;
        r->remaining = v;
    } else {
        r->mode = BODY_UNTIL_CLOSE;
    }
    if (r->mode == BODY_NONE || (r->mode == BODY_LENGTH && r->remaining == 0)) r->body_done = true;
    return true;
}

/* Inhalt aus in nach body dekodieren. */
static void decode_body(nhal_http_request* r) {
    while (r->in.len && !r->body_done && r->failed.code == NHAL_OK) {
        if (r->body.len >= MAX_AHEAD) return; /* erst lesen lassen */
        if (r->mode == BODY_LENGTH || r->mode == BODY_UNTIL_CLOSE ||
            (r->mode == BODY_CHUNKED && r->cstate == CH_DATA)) {
            size_t take = r->in.len;
            if (r->mode != BODY_UNTIL_CLOSE && take > r->remaining) take = (size_t)r->remaining;
            if (!buf_add(&r->body, r->in.d, take)) {
                fail(r, NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Inhalt");
                return;
            }
            buf_eat(&r->in, take);
            if (r->mode != BODY_UNTIL_CLOSE) r->remaining -= take;
            if (r->mode == BODY_LENGTH && r->remaining == 0) r->body_done = true;
            if (r->mode == BODY_CHUNKED && r->remaining == 0) r->cstate = CH_DATA_END;
            continue;
        }
        /* chunked: Zeilen */
        const unsigned char* nl = memchr(r->in.d, '\n', r->in.len);
        if (!nl) {
            if (r->in.len > 4096) fail(r, NHAL_ERR_IO, "Antwort kaputt (chunked-Zeile zu lang)");
            return;
        }
        const size_t line = (size_t)(nl - r->in.d);
        size_t len = line;
        if (len && r->in.d[len - 1] == '\r') --len;
        if (r->cstate == CH_SIZE) {
            uint64_t v = 0;
            size_t i = 0;
            for (; i < len; ++i) {
                const int c = lower(r->in.d[i]);
                int d;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                else break;
                if (v > (UINT64_MAX >> 4)) {
                    fail(r, NHAL_ERR_IO, "Antwort kaputt (Chunk zu groß)");
                    return;
                }
                v = (v << 4) | (uint64_t)d;
            }
            if (i == 0 || (i < len && r->in.d[i] != ';' && r->in.d[i] != ' ')) {
                fail(r, NHAL_ERR_IO, "Antwort kaputt (chunked-Größe)");
                return;
            }
            r->remaining = v;
            r->cstate = v ? CH_DATA : CH_TRAILER;
        } else if (r->cstate == CH_DATA_END) {
            if (len != 0) {
                fail(r, NHAL_ERR_IO, "Antwort kaputt (Chunk ohne Zeilenende)");
                return;
            }
            r->cstate = CH_SIZE;
        } else { /* CH_TRAILER: bis zur Leerzeile */
            if (len == 0) r->body_done = true;
        }
        buf_eat(&r->in, line + 1);
    }
}

/* "." und ".." im Pfad auflösen (RFC 3986, 5.2.4), an Ort und Stelle; path beginnt mit "/". */
static void remove_dots(char* path) {
    const size_t end = strcspn(path, "?#");
    char tail[4096];
    if (strlen(path + end) >= sizeof tail) return;
    strcpy(tail, path + end);
    size_t w = 0, r = 0;
    while (r < end) {
        /* Segment ab path[r] (beginnt mit "/") */
        size_t seg_end = r + 1;
        while (seg_end < end && path[seg_end] != '/') ++seg_end;
        const size_t len = seg_end - r - 1;
        const char* seg = path + r + 1;
        if (len == 1 && seg[0] == '.') {
            if (seg_end == end) path[w++] = '/';
        } else if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            while (w > 0 && path[--w] != '/') {
            }
            if (seg_end == end) path[w++] = '/';
        } else {
            memmove(path + w, path + r, seg_end - r);
            w += seg_end - r;
        }
        r = seg_end;
    }
    if (w == 0) path[w++] = '/';
    strcpy(path + w, tail);
}

static bool is_redirect(uint32_t code) { return code == 301 || code == 302 || code == 303 || code == 307 || code == 308; }

/* Neue URL aus Location (absolut, "//host/…", "/pfad" oder relativ). */
static bool follow(nhal_http_request* r, const char* loc) {
    char next[4096];
    if (!strncmp(loc, "http://", 7) || !strncmp(loc, "https://", 8)) {
        if (strlen(loc) >= sizeof next) return false;
        strcpy(next, loc);
    } else {
        url_parts u;
        if (!nhal_ok(parse_url(r->url, &u))) return false;
        const size_t origin = (size_t)(u.path - r->url);
        if (loc[0] == '/' && loc[1] == '/') {
            const int n = snprintf(next, sizeof next, "%s:%s", u.tls ? "https" : "http", loc);
            if (n < 0 || (size_t)n >= sizeof next) return false;
        } else if (loc[0] == '/') {
            if (origin + strlen(loc) >= sizeof next) return false;
            memcpy(next, r->url, origin);
            strcpy(next + origin, loc);
        } else {
            /* relativ zum Ordner des bisherigen Pfads */
            size_t dir = strcspn(u.path, "?#");
            while (dir > 0 && u.path[dir - 1] != '/') --dir;
            if (origin + dir + 1 + strlen(loc) >= sizeof next) return false;
            memcpy(next, r->url, origin + dir);
            size_t k = origin + dir;
            if (dir == 0) next[k++] = '/';
            strcpy(next + k, loc);
        }
    }
    {
        url_parts n;
        if (!nhal_ok(parse_url(next, &n))) return false;
        if (n.path[0] == '/') remove_dots(next + (n.path - next));
    }
    if (r->code == 303 || ((r->code == 301 || r->code == 302) && !strcmp(r->method, "POST"))) {
        if (strcmp(r->method, "HEAD") != 0) strcpy(r->method, "GET");
        buf_free(&r->body_out);
    }
    return set_url(r, next);
}

static void pump(nhal_http_request* r) {
    if (r->failed.code != NHAL_OK) return;
    if (now_ns() > r->deadline) {
        fail(r, NHAL_ERR_UNAVAILABLE, "Zeit um (timeout_ns der Anfrage)");
        return;
    }
    if (r->fd == BAD_SOCK) return; /* fertig */
    if (r->connecting) {
        const int c = sock_connect_done(r->fd);
        if (c == 0) return;
        if (c < 0) {
            fail(r, NHAL_ERR_UNAVAILABLE, "Verbindung abgelehnt oder Ziel nicht erreichbar");
            return;
        }
        r->connecting = false;
        if (r->use_tls) {
            const nhal_status s = tls_new(r->fd, r->host, r->ca_file[0] ? r->ca_file : NULL, &r->tls);
            if (!nhal_ok(s)) {
                fail(r, s.code == NHAL_ERR_UNSUPPORTED ? NHAL_ERR_UNSUPPORTED : NHAL_ERR_UNAVAILABLE, s.reason);
                return;
            }
        }
    }
    if (r->use_tls && !r->tls_ready) {
        const int h = tls_handshake(r->tls);
        if (h < 0) {
            fail(r, NHAL_ERR_UNAVAILABLE, "TLS-Handshake gescheitert (Zertifikat, Name oder Protokoll)");
            return;
        }
        if (h == 0) return;
        r->tls_ready = true;
    }
    while (r->out.len) {
        const long n = io_send(r, r->out.d, r->out.len);
        if (n > 0) {
            buf_eat(&r->out, (size_t)n);
            continue;
        }
        if (n == 0) break;
        /* Server hat geschlossen, bevor alles raus war: die Antwort kann trotzdem schon da sein. */
        buf_free(&r->out);
        break;
    }
    unsigned char tmp[16384];
    while (r->fd != BAD_SOCK && !r->peer_closed) {
        if (r->have_head && r->body.len >= MAX_AHEAD) break; /* Gegendruck */
        const long n = io_recv(r, tmp, sizeof tmp);
        if (n > 0) {
            if (!buf_add(&r->in, tmp, (size_t)n)) {
                fail(r, NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Antwort");
                return;
            }
            if (r->have_head) decode_body(r);
            if (!r->have_head && r->in.len > MAX_HEAD) break;
            if (r->have_head && r->body.len >= MAX_AHEAD) break;
            continue;
        }
        if (n < 0) r->peer_closed = true;
        break;
    }
    if (!r->have_head) {
        /* Ende des Kopfs suchen */
        size_t end = 0;
        bool found = false;
        for (size_t i = 0; i + 1 < r->in.len; ++i) {
            if (r->in.d[i] == '\n' && (r->in.d[i + 1] == '\n' || (i + 2 < r->in.len && r->in.d[i + 1] == '\r' && r->in.d[i + 2] == '\n'))) {
                end = i + (r->in.d[i + 1] == '\n' ? 2 : 3);
                found = true;
                break;
            }
        }
        if (!found) {
            if (r->in.len > MAX_HEAD) fail(r, NHAL_ERR_IO, "Kopf der Antwort zu groß (über 64 KiB)");
            else if (r->peer_closed) fail(r, NHAL_ERR_IO, "Verbindung endete vor dem Kopf der Antwort");
            return;
        }
        if (!parse_head(r, end)) {
            fail(r, NHAL_ERR_IO, "Kopf der Antwort ist kein gültiges HTTP/1.x");
            return;
        }
        buf_eat(&r->in, end);
        if (r->code >= 100 && r->code < 200) { /* 100 Continue u. ä.: überspringen */
            buf_free(&r->head);
            pump(r);
            return;
        }
        const char* loc = find_header(r, "location", NULL);
        if ((r->flags & NHAL_HTTP_FOLLOW_REDIRECTS) && is_redirect(r->code) && loc) {
            if (++r->redirects > MAX_REDIRECTS) {
                fail(r, NHAL_ERR_IO, "Mehr als 5 Weiterleitungen");
                return;
            }
            char loc_copy[4096];
            if (strlen(loc) >= sizeof loc_copy || (strcpy(loc_copy, loc), !follow(r, loc_copy))) {
                fail(r, NHAL_ERR_IO, "Weiterleitung mit ungültiger Location");
                return;
            }
            const nhal_status s = open_request(r);
            if (!nhal_ok(s)) {
                fail(r, s.code, s.reason);
                return;
            }
            pump(r);
            return;
        }
        r->have_head = true;
        decode_body(r);
    }
    if (r->peer_closed && r->have_head && !r->body_done) {
        decode_body(r);
        if (r->in.len == 0 || r->body.len < MAX_AHEAD) {
            if (r->mode == BODY_UNTIL_CLOSE && r->in.len == 0) r->body_done = true;
            else if (r->in.len == 0) fail(r, NHAL_ERR_IO, "Verbindung endete mitten im Inhalt");
        }
    }
    if (r->body_done && r->in.len == 0) drop_connection(r);
}

/* ── Tabelle ──────────────────────────────────────────────────────────── */

static void free_request(nhal_http_request* r) {
    drop_connection(r);
    buf_free(&r->extra_headers);
    buf_free(&r->body_out);
    buf_free(&r->out);
    buf_free(&r->in);
    buf_free(&r->head);
    buf_free(&r->body);
    if (r->url) g_alloc->free(g_alloc->user, r->url, r->url_cap);
    g_alloc->free(g_alloc->user, r, sizeof *r);
}

static nhal_status http_start(const nhal_http_desc* d, nhal_http_request** out) {
    if (out) *out = NULL;
    if (!d || !out || d->struct_size < sizeof *d || !d->url)
        return err(NHAL_ERR_INVALID_ARGUMENT, "desc (mit struct_size und url) und out sind nötig");
    if (d->body_size && !d->body) return err(NHAL_ERR_INVALID_ARGUMENT, "body fehlt bei body_size > 0");
    const char* method = d->method ? d->method : "GET";
    const size_t ml = strlen(method);
    if (!ml || ml >= 16) return err(NHAL_ERR_INVALID_ARGUMENT, "Methode fehlt oder ist zu lang");
    for (size_t i = 0; i < ml; ++i) {
        if (method[i] < 'A' || method[i] > 'Z') return err(NHAL_ERR_INVALID_ARGUMENT, "Methode: nur Großbuchstaben (GET, POST …)");
    }
    url_parts u;
    nhal_status s = parse_url(d->url, &u);
    if (!nhal_ok(s)) return s;
    if (d->ca_file && strlen(d->ca_file) >= 1024) return err(NHAL_ERR_INVALID_ARGUMENT, "ca_file: Pfad zu lang");

    nhal_http_request* r = (nhal_http_request*)g_alloc->alloc(g_alloc->user, sizeof *r, _Alignof(nhal_http_request));
    if (!r) return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Anfrage");
    memset(r, 0, sizeof *r);
    r->fd = BAD_SOCK;
    memcpy(r->method, method, ml + 1);
    r->flags = d->flags;
    r->head_request = !strcmp(method, "HEAD");
    if (d->ca_file) strcpy(r->ca_file, d->ca_file);
    r->deadline = now_ns() + (d->timeout_ns ? d->timeout_ns : DEFAULT_TIMEOUT_NS);
    bool ok = set_url(r, d->url);
    for (size_t i = 0; ok && d->headers && d->headers[i]; ++i) {
        const char* h = d->headers[i];
        const char* colon = strchr(h, ':');
        if (!colon || colon == h || strpbrk(h, "\r\n")) {
            free_request(r);
            return err(NHAL_ERR_INVALID_ARGUMENT, "Kopfzeile: \"Name: Wert\" ohne Zeilenumbruch");
        }
        const size_t nl = (size_t)(colon - h);
        if ((nl == 4 && eq_nocase(h, "host", 4)) || (nl == 14 && eq_nocase(h, "content-length", 14)) ||
            (nl == 10 && eq_nocase(h, "connection", 10)) || (nl == 17 && eq_nocase(h, "transfer-encoding", 17))) {
            free_request(r);
            return err(NHAL_ERR_INVALID_ARGUMENT, "Host, Content-Length, Connection und Transfer-Encoding setzt NHAL selbst");
        }
        ok = buf_str(&r->extra_headers, h) && buf_str(&r->extra_headers, "\r\n");
    }
    ok = ok && buf_add(&r->body_out, d->body, d->body_size);
    if (!ok) {
        free_request(r);
        return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Anfrage");
    }
    s = open_request(r);
    if (!nhal_ok(s)) {
        free_request(r);
        return s;
    }
    pump(r);
    *out = r;
    return nhal_status_ok();
}

static nhal_status http_status(nhal_http_request* r, uint32_t* code) {
    if (code) *code = 0;
    if (!r || !code) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage und code sind nötig");
    pump(r);
    if (r->have_head) {
        *code = r->code;
        return nhal_status_ok();
    }
    if (r->failed.code != NHAL_OK) return r->failed;
    return err(NHAL_ERR_BUSY, "Kopf der Antwort noch nicht da");
}

static nhal_status head_ready(nhal_http_request* r) {
    pump(r);
    if (r->have_head) return nhal_status_ok();
    if (r->failed.code != NHAL_OK) return r->failed;
    return err(NHAL_ERR_BUSY, "Kopf der Antwort noch nicht da");
}

static nhal_status http_header(nhal_http_request* r, const char* name, char* buf_out, size_t cap, size_t* length) {
    if (length) *length = 0;
    if (buf_out && cap) buf_out[0] = '\0';
    if (!r || !name || !*name || !length || (!buf_out && cap)) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage, Name und length sind nötig");
    const nhal_status s = head_ready(r);
    if (!nhal_ok(s)) return s;
    size_t pos = 0, total = 0;
    bool any = false;
    const char* v;
    while ((v = find_header(r, name, &pos)) != NULL) {
        total += (any ? 2 : 0) + strlen(v);
        any = true;
    }
    if (!any) return err(NHAL_ERR_NOT_FOUND, "Kopfzeile fehlt");
    *length = total;
    if (total + 1 > cap) return err(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein (length nennt die Länge)");
    size_t k = 0;
    pos = 0;
    any = false;
    while ((v = find_header(r, name, &pos)) != NULL) {
        if (any) {
            buf_out[k++] = ',';
            buf_out[k++] = ' ';
        }
        const size_t vl = strlen(v);
        memcpy(buf_out + k, v, vl);
        k += vl;
        any = true;
    }
    buf_out[k] = '\0';
    return nhal_status_ok();
}

static nhal_status http_headers(nhal_http_request* r, nhal_http_header_fn fn, void* user) {
    if (!r || !fn) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage und fn sind nötig");
    const nhal_status s = head_ready(r);
    if (!nhal_ok(s)) return s;
    size_t pos = 0;
    while (pos < r->head.len) {
        const char* n = (const char*)r->head.d + pos;
        const char* v = n + strlen(n) + 1;
        pos += strlen(n) + 1 + strlen(v) + 1;
        if (!fn(user, n, v)) break;
    }
    return nhal_status_ok();
}

static nhal_status http_read(nhal_http_request* r, void* buffer, size_t cap, size_t* received) {
    if (received) *received = 0;
    if (!r || !received || !buffer || !cap) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage, buffer (capacity > 0) und received sind nötig");
    pump(r);
    if (r->body.len) {
        const size_t n = cap < r->body.len ? cap : r->body.len;
        memcpy(buffer, r->body.d, n);
        buf_eat(&r->body, n);
        *received = n;
        if (n) decode_body(r); /* Platz frei: Gepuffertes weiter dekodieren */
        return nhal_status_ok();
    }
    if (r->failed.code != NHAL_OK) return r->failed;
    if (!r->have_head) return err(NHAL_ERR_BUSY, "Kopf der Antwort noch nicht da");
    if (r->body_done) return nhal_status_ok(); /* Ende: *received = 0 */
    return err(NHAL_ERR_BUSY, "Gerade nichts da");
}

static nhal_status http_wait(nhal_http_request* r, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!r || !ready || !events || (events & ~(uint32_t)(NHAL_HTTP_HEADERS | NHAL_HTTP_BODY)))
        return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage, ready und events (HEADERS/BODY) sind nötig");
    const uint64_t start = now_ns();
    for (;;) {
        pump(r);
        uint32_t got = 0;
        if ((events & NHAL_HTTP_HEADERS) && r->have_head) got |= NHAL_HTTP_HEADERS;
        if ((events & NHAL_HTTP_BODY) && r->have_head && (r->body.len || r->body_done)) got |= NHAL_HTTP_BODY;
        if (got) {
            *ready = got;
            return nhal_status_ok();
        }
        if (r->failed.code != NHAL_OK) return r->failed;
        const uint64_t spent = now_ns() - start;
        if (spent >= timeout_ns) return err(NHAL_ERR_BUSY, "Zeit um");
        uint64_t left = timeout_ns - spent;
        const uint64_t to_deadline = r->deadline > now_ns() ? r->deadline - now_ns() : 0;
        if (left > to_deadline) left = to_deadline + 1000000u;
        int ms = (int)((left + 999999u) / 1000000u > 1000u ? 1000u : (left + 999999u) / 1000000u);
        if (r->fd == BAD_SOCK) return err(NHAL_ERR_BUSY, "Zeit um");
        poll_fd p;
        memset(&p, 0, sizeof p);
        p.fd = r->fd;
        p.events = (short)(POLLIN | ((r->connecting || r->out.len || (r->use_tls && !r->tls_ready)) ? POLLOUT : 0));
        if (r->have_head && r->body.len >= MAX_AHEAD) p.events = 0; /* App muss erst lesen */
        if (ms < 1) ms = 1;
        do_poll(&p, 1, ms);
    }
}

static void http_close(nhal_http_request* r) {
    if (r) free_request(r);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    (void)net_error;
    (void)to_sockaddr;
    (void)from_sockaddr;
    (void)nhal_net_parse_address;
    (void)nhal_net_format_address;
#if defined(_WIN32)
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return err(NHAL_ERR_UNAVAILABLE, "WSAStartup fehlgeschlagen");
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

static const nhal_net_http_v1 table = {
    sizeof(nhal_net_http_v1), http_start, http_status, http_header, http_headers, http_read, http_wait, http_close,
};

const nhal_feature_impl nhal_impl_net_http = { 1u, feature_init, feature_shutdown, &table };
