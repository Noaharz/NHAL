/*
 * net.http – Web: fetch() des Browsers.
 *
 * JS liest den Inhalt über response.body.getReader() in eine Warteschlange;
 * read() nimmt daraus. wait() kann im Browser nicht blockieren: es meldet
 * nur, was schon da ist. Ohne NHAL_HTTP_FOLLOW_REDIRECTS fragt NHAL mit
 * redirect: "manual"; verrät der Browser dann nur eine undurchsichtige
 * Weiterleitung, scheitert die Anfrage mit NHAL_ERR_UNSUPPORTED (der Browser
 * gibt weder Statuscode noch Location heraus).
 */
#include "nhal/features/net/http.h"
#include "nhal/nhal_backend.h"

#include <emscripten.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>

/* Zustand in JS: 0 läuft, 1 Kopf da, 2 Inhalt vollständig,
 * -1 Netzwerkfehler, -2 Zeit um, -3 undurchsichtige Weiterleitung, -4 Lesefehler */
/* clang-format off */
EM_JS(int, http_js_start, (const char* method, const char* url, const char* headers, const void* body, int body_size,
                           int follow, double timeout_ms), {
    const g = globalThis.nhalHttp = globalThis.nhalHttp || { objs: [null] };
    const o = { state: 0, status: 0, headers: null, q: [], off: 0, ctl: new AbortController(), timer: 0 };
    const init = { method: UTF8ToString(method), redirect: follow ? "follow" : "manual", signal: o.ctl.signal,
                   headers: [] };
    const lines = UTF8ToString(headers).split("\n");
    for (const l of lines) {
        const c = l.indexOf(":");
        if (c > 0) init.headers.push([l.slice(0, c).trim(), l.slice(c + 1).trim()]);
    }
    if (body_size > 0) init.body = HEAPU8.slice(body, body + body_size);
    o.timer = setTimeout(() => { if (o.state >= 0 && o.state < 2) { o.state = -2; o.ctl.abort(); } }, timeout_ms);
    let p;
    try { p = fetch(UTF8ToString(url), init); } catch (e) { return 0; }
    p.then((r) => {
        if (o.state < 0) return;
        if (r.type === "opaqueredirect") { o.state = -3; clearTimeout(o.timer); return; }
        o.status = r.status;
        o.headers = r.headers;
        o.state = 1;
        if (!r.body) { o.state = 2; clearTimeout(o.timer); return; }
        const reader = r.body.getReader();
        const pump = () => reader.read().then((x) => {
            if (o.state < 0) return;
            if (x.done) { o.state = 2; clearTimeout(o.timer); return; }
            if (x.value && x.value.length) o.q.push(x.value);
            pump();
        }, () => { if (o.state >= 0) o.state = -4; clearTimeout(o.timer); });
        pump();
    }, () => { if (o.state >= 0) o.state = -1; clearTimeout(o.timer); });
    g.objs.push(o);
    return g.objs.length - 1;
})
EM_JS(int, http_js_state, (int id), { return globalThis.nhalHttp.objs[id].state; })
EM_JS(int, http_js_status, (int id), { return globalThis.nhalHttp.objs[id].status; })
EM_JS(int, http_js_queued, (int id), { return globalThis.nhalHttp.objs[id].q.length; })
EM_JS(int, http_js_take, (int id, void* dst, int cap), {
    const o = globalThis.nhalHttp.objs[id];
    let n = 0;
    while (n < cap && o.q.length) {
        const c = o.q[0];
        const k = Math.min(cap - n, c.length - o.off);
        HEAPU8.set(c.subarray(o.off, o.off + k), dst + n);
        n += k;
        o.off += k;
        if (o.off === c.length) { o.q.shift(); o.off = 0; }
    }
    return n;
})
/* Länge des Werts in UTF-8 (ohne Nullbyte), -1 = fehlt; schreibt, wenn er passt. */
EM_JS(int, http_js_header, (int id, const char* name, char* dst, int cap), {
    const o = globalThis.nhalHttp.objs[id];
    let v = null;
    try { v = o.headers.get(UTF8ToString(name)); } catch (e) { v = null; }
    if (v === null) return -1;
    const n = lengthBytesUTF8(v);
    if (n + 1 <= cap) stringToUTF8(v, dst, cap);
    return n;
})
/* Alle Kopfzeilen als "name\0wert\0…" in einen neuen Speicherblock; *size = Länge. */
EM_JS(void*, http_js_all_headers, (int id, int* size), {
    const o = globalThis.nhalHttp.objs[id];
    const parts = [];
    o.headers.forEach((v, k) => { parts.push(k, v); });
    const enc = parts.map((s) => new TextEncoder().encode(s));
    let total = 0;
    for (const e of enc) total += e.length + 1;
    const p = _malloc(total || 1);
    let at = p;
    for (const e of enc) { HEAPU8.set(e, at); at += e.length; HEAPU8[at++] = 0; }
    HEAP32[size >> 2] = total;
    return p;
})
EM_JS(void, http_js_free, (int id), {
    const g = globalThis.nhalHttp;
    const o = g.objs[id];
    if (!o) return;
    clearTimeout(o.timer);
    if (o.state >= 0 && o.state < 2) { o.state = -5; o.ctl.abort(); }
    g.objs[id] = null;
})
/* clang-format on */

struct nhal_http_request {
    int id;
};

static const nhal_allocator* g_alloc;

static nhal_status err(nhal_code c, const char* why) { return nhal_status_error(c, why); }

static nhal_status failure(int state) {
    switch (state) {
    case -2: return err(NHAL_ERR_UNAVAILABLE, "Zeit um (timeout_ns der Anfrage)");
    case -3: return err(NHAL_ERR_UNSUPPORTED, "Weiterleitung: im Browser nur mit NHAL_HTTP_FOLLOW_REDIRECTS");
    case -4: return err(NHAL_ERR_IO, "Inhalt ließ sich nicht lesen");
    default: return err(NHAL_ERR_UNAVAILABLE, "fetch gescheitert (Netz, Name, CORS oder TLS; der Browser sagt nicht, was)");
    }
}

static nhal_status http_start(const nhal_http_desc* d, nhal_http_request** out) {
    if (out) *out = NULL;
    if (!d || !out || d->struct_size < sizeof *d || !d->url)
        return err(NHAL_ERR_INVALID_ARGUMENT, "desc (mit struct_size und url) und out sind nötig");
    if (strncmp(d->url, "http://", 7) && strncmp(d->url, "https://", 8))
        return err(NHAL_ERR_INVALID_ARGUMENT, "URL muss mit http:// oder https:// beginnen");
    for (const char* c = d->url; *c; ++c) {
        if ((unsigned char)*c <= 0x20 || *c == 0x7F) return err(NHAL_ERR_INVALID_ARGUMENT, "URL enthält Leer- oder Steuerzeichen");
    }
    if (d->body_size && !d->body) return err(NHAL_ERR_INVALID_ARGUMENT, "body fehlt bei body_size > 0");
    if (d->body_size > 0x7FFFFFFFu) return err(NHAL_ERR_INVALID_ARGUMENT, "body zu groß");
    if (d->ca_file) return err(NHAL_ERR_UNSUPPORTED, "Im Browser gelten nur die Zertifikate des Browsers (kein ca_file)");
    const char* method = d->method ? d->method : "GET";
    const size_t ml = strlen(method);
    if (!ml || ml >= 16) return err(NHAL_ERR_INVALID_ARGUMENT, "Methode fehlt oder ist zu lang");
    for (size_t i = 0; i < ml; ++i) {
        if (method[i] < 'A' || method[i] > 'Z') return err(NHAL_ERR_INVALID_ARGUMENT, "Methode: nur Großbuchstaben (GET, POST …)");
    }
    /* Kopfzeilen mit "\n" verbinden */
    size_t total = 1;
    for (size_t i = 0; d->headers && d->headers[i]; ++i) {
        const char* h = d->headers[i];
        const char* colon = strchr(h, ':');
        if (!colon || colon == h || strpbrk(h, "\r\n")) return err(NHAL_ERR_INVALID_ARGUMENT, "Kopfzeile: \"Name: Wert\" ohne Zeilenumbruch");
        const size_t nl = (size_t)(colon - h);
        if ((nl == 4 && !strncasecmp(h, "host", 4)) || (nl == 14 && !strncasecmp(h, "content-length", 14)) ||
            (nl == 10 && !strncasecmp(h, "connection", 10)) || (nl == 17 && !strncasecmp(h, "transfer-encoding", 17)))
            return err(NHAL_ERR_INVALID_ARGUMENT, "Host, Content-Length, Connection und Transfer-Encoding setzt NHAL selbst");
        total += strlen(h) + 1;
    }
    char* joined = (char*)g_alloc->alloc(g_alloc->user, total, 1);
    if (!joined) return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Anfrage");
    size_t k = 0;
    for (size_t i = 0; d->headers && d->headers[i]; ++i) {
        const size_t n = strlen(d->headers[i]);
        memcpy(joined + k, d->headers[i], n);
        k += n;
        joined[k++] = '\n';
    }
    joined[k] = '\0';
    nhal_http_request* r = (nhal_http_request*)g_alloc->alloc(g_alloc->user, sizeof *r, _Alignof(nhal_http_request));
    if (!r) {
        g_alloc->free(g_alloc->user, joined, total);
        return err(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Anfrage");
    }
    const double timeout_ms = (double)(d->timeout_ns ? d->timeout_ns : 30000000000ull) / 1e6;
    r->id = http_js_start(method, d->url, joined, d->body, (int)d->body_size, (d->flags & NHAL_HTTP_FOLLOW_REDIRECTS) != 0, timeout_ms);
    g_alloc->free(g_alloc->user, joined, total);
    if (!r->id) {
        g_alloc->free(g_alloc->user, r, sizeof *r);
        return err(NHAL_ERR_INVALID_ARGUMENT, "Der Browser lehnt die Anfrage ab");
    }
    *out = r;
    return nhal_status_ok();
}

static nhal_status head_ready(nhal_http_request* r) {
    const int st = http_js_state(r->id);
    if (st > 0) return nhal_status_ok();
    if (st < 0) return failure(st);
    return err(NHAL_ERR_BUSY, "Kopf der Antwort noch nicht da");
}

static nhal_status http_status(nhal_http_request* r, uint32_t* code) {
    if (code) *code = 0;
    if (!r || !code) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage und code sind nötig");
    const nhal_status s = head_ready(r);
    if (nhal_ok(s)) *code = (uint32_t)http_js_status(r->id);
    return s;
}

static nhal_status http_header(nhal_http_request* r, const char* name, char* buf, size_t cap, size_t* length) {
    if (length) *length = 0;
    if (buf && cap) buf[0] = '\0';
    if (!r || !name || !*name || !length || (!buf && cap)) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage, Name und length sind nötig");
    const nhal_status s = head_ready(r);
    if (!nhal_ok(s)) return s;
    const int n = http_js_header(r->id, name, buf, (int)(cap > 0x7FFFFFFFu ? 0x7FFFFFFFu : cap));
    if (n < 0) return err(NHAL_ERR_NOT_FOUND, "Kopfzeile fehlt (oder der Server gibt sie für CORS nicht frei)");
    *length = (size_t)n;
    if ((size_t)n + 1 > cap) return err(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein (length nennt die Länge)");
    return nhal_status_ok();
}

static nhal_status http_headers(nhal_http_request* r, nhal_http_header_fn fn, void* user) {
    if (!r || !fn) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage und fn sind nötig");
    const nhal_status s = head_ready(r);
    if (!nhal_ok(s)) return s;
    int size = 0;
    char* all = (char*)http_js_all_headers(r->id, &size);
    for (int pos = 0; pos < size;) {
        const char* n = all + pos;
        const char* v = n + strlen(n) + 1;
        pos += (int)(strlen(n) + 1 + strlen(v) + 1);
        if (!fn(user, n, v)) break;
    }
    free(all);
    return nhal_status_ok();
}

static nhal_status http_read(nhal_http_request* r, void* buffer, size_t cap, size_t* received) {
    if (received) *received = 0;
    if (!r || !received || !buffer || !cap) return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage, buffer (capacity > 0) und received sind nötig");
    if (http_js_queued(r->id)) {
        *received = (size_t)http_js_take(r->id, buffer, (int)(cap > 0x7FFFFFFFu ? 0x7FFFFFFFu : cap));
        return nhal_status_ok();
    }
    const int st = http_js_state(r->id);
    if (st < 0) return failure(st);
    if (st == 2) return nhal_status_ok(); /* Ende: *received = 0 */
    return err(NHAL_ERR_BUSY, st == 0 ? "Kopf der Antwort noch nicht da" : "Gerade nichts da");
}

static nhal_status http_wait(nhal_http_request* r, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    (void)timeout_ns; /* der Browser kann nicht blockieren */
    if (ready) *ready = 0;
    if (!r || !ready || !events || (events & ~(uint32_t)(NHAL_HTTP_HEADERS | NHAL_HTTP_BODY)))
        return err(NHAL_ERR_INVALID_ARGUMENT, "Anfrage, ready und events (HEADERS/BODY) sind nötig");
    const int st = http_js_state(r->id);
    uint32_t got = 0;
    if ((events & NHAL_HTTP_HEADERS) && st > 0) got |= NHAL_HTTP_HEADERS;
    if ((events & NHAL_HTTP_BODY) && st > 0 && (st == 2 || http_js_queued(r->id))) got |= NHAL_HTTP_BODY;
    if (got) {
        *ready = got;
        return nhal_status_ok();
    }
    if (st < 0) return failure(st);
    return err(NHAL_ERR_BUSY, "Gerade nichts (im Browser blockiert wait nicht)");
}

static void http_close(nhal_http_request* r) {
    if (!r) return;
    http_js_free(r->id);
    g_alloc->free(g_alloc->user, r, sizeof *r);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_net_http_v1 table = {
    sizeof(nhal_net_http_v1), http_start, http_status, http_header, http_headers, http_read, http_wait, http_close,
};

const nhal_feature_impl nhal_impl_net_http = { 1u, feature_init, feature_shutdown, &table };
