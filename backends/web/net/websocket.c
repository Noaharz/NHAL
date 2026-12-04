/*
 * net.websocket – Web: WebSocket des Browsers (ws:// und wss://).
 *
 * Nachrichten sammelt JS in einer Warteschlange; Text kommt als UTF-8.
 * wait() kann im Browser nicht blockieren: es meldet nur, ob schon etwas da
 * ist bzw. sich der Zustand geändert hat. close() nimmt nur die Codes, die
 * Browser erlauben (1000 oder 3000–4999).
 */
#include "nhal/features/net/websocket.h"
#include "nhal/nhal_backend.h"

#include <emscripten.h>
#include <string.h>

/* clang-format off */
EM_JS(int, ws_js_open, (const char* url), {
    const g = globalThis.nhalWs = globalThis.nhalWs || { objs: [null] };
    let ws;
    try { ws = new WebSocket(UTF8ToString(url)); } catch (e) { return 0; }
    ws.binaryType = "arraybuffer";
    const o = { ws: ws, q: [], code: 0 };
    ws.onmessage = (e) => {
        const text = typeof e.data === "string";
        o.q.push({ text: text, bytes: text ? new TextEncoder().encode(e.data) : new Uint8Array(e.data) });
    };
    ws.onclose = (e) => { o.code = e.code || 1006; };
    g.objs.push(o);
    return g.objs.length - 1;
})
EM_JS(int, ws_js_state, (int id), {
    const o = globalThis.nhalWs.objs[id];
    return o ? o.ws.readyState : 3;
})
EM_JS(int, ws_js_send, (int id, const void* data, int size, int text), {
    const o = globalThis.nhalWs.objs[id];
    if (!o) return 2;
    if (o.ws.readyState === 0) return 1;
    if (o.ws.readyState !== 1) return 2;
    const bytes = HEAPU8.slice(data, data + size);
    o.ws.send(text ? new TextDecoder().decode(bytes) : bytes);
    return 0;
})
EM_JS(double, ws_js_peek, (int id), {
    const o = globalThis.nhalWs.objs[id];
    return o && o.q.length ? o.q[0].bytes.length : -1;
})
EM_JS(int, ws_js_take, (int id, void* dst, int cap), {
    const o = globalThis.nhalWs.objs[id];
    const m = o.q.shift();
    HEAPU8.set(m.bytes.subarray(0, Math.min(cap, m.bytes.length)), dst);
    return m.text ? 1 : 0;
})
EM_JS(void, ws_js_close, (int id, int code, const char* reason), {
    const o = globalThis.nhalWs.objs[id];
    if (o && o.ws.readyState < 2) o.ws.close(code, reason ? UTF8ToString(reason) : undefined);
})
EM_JS(int, ws_js_code, (int id), {
    const o = globalThis.nhalWs.objs[id];
    return o ? o.code : 0;
})
EM_JS(void, ws_js_free, (int id), {
    const g = globalThis.nhalWs;
    const o = g.objs[id];
    if (!o) return;
    o.ws.onmessage = o.ws.onclose = null;
    if (o.ws.readyState < 2) o.ws.close();
    g.objs[id] = null;
})
/* clang-format on */

struct nhal_ws {
    int id;
    nhal_ws_state seen;
};

static const nhal_allocator* g_alloc;

static nhal_status ws_connect(const char* url, nhal_ws** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!url || (strncmp(url, "ws://", 5) && strncmp(url, "wss://", 6)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "URL muss mit ws:// oder wss:// beginnen");
    const int id = ws_js_open(url);
    if (!id) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Der Browser lehnt die URL ab");
    nhal_ws* ws = (nhal_ws*)g_alloc->alloc(g_alloc->user, sizeof *ws, _Alignof(nhal_ws));
    if (!ws) {
        ws_js_free(id);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den WebSocket");
    }
    ws->id = id;
    ws->seen = NHAL_WS_CONNECTING;
    *out = ws;
    return nhal_status_ok();
}

static nhal_status ws_connect_ex(const char* url, const nhal_ws_options* opt, nhal_ws** out) {
    if (out) *out = NULL;
    if (opt && opt->ca_file)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Im Browser gelten nur die Zertifikate des Browsers (kein ca_file)");
    return ws_connect(url, out);
}

static nhal_ws_state ws_state(nhal_ws* ws) { return ws ? (nhal_ws_state)ws_js_state(ws->id) : NHAL_WS_CLOSED; }

static nhal_status ws_send(nhal_ws* ws, const void* data, size_t size, bool text) {
    if (!ws || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws oder data fehlt");
    if (size > NHAL_WS_MAX_MESSAGE) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Nachricht größer als NHAL_WS_MAX_MESSAGE");
    switch (ws_js_send(ws->id, data, (int)size, text)) {
    case 0: return nhal_status_ok();
    case 1: return nhal_status_error(NHAL_ERR_BUSY, "Verbindung steht noch nicht");
    default: return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung ist geschlossen");
    }
}

static nhal_status ws_recv(nhal_ws* ws, void* buffer, size_t cap, nhal_ws_message* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!ws || !out || (cap && !buffer)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws, buffer oder out fehlt");
    const double size = ws_js_peek(ws->id);
    if (size < 0) {
        return ws_state(ws) == NHAL_WS_CLOSED ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Verbindung ist geschlossen")
                                              : nhal_status_error(NHAL_ERR_BUSY, "Gerade keine Nachricht");
    }
    out->size = (size_t)size;
    out->truncated = out->size > cap;
    out->text = ws_js_take(ws->id, buffer, (int)(cap > 0x7FFFFFFFu ? 0x7FFFFFFFu : cap)) != 0;
    return nhal_status_ok();
}

static nhal_status ws_wait(nhal_ws* ws, uint32_t timeout_ms) {
    (void)timeout_ms; /* der Browser kann nicht blockieren */
    if (!ws) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws ist NULL");
    const nhal_ws_state now = ws_state(ws);
    const bool changed = now != ws->seen;
    ws->seen = now;
    return (changed || ws_js_peek(ws->id) >= 0) ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts");
}

static nhal_status ws_close(nhal_ws* ws, uint16_t code, const char* reason) {
    if (!ws) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ws ist NULL");
    if (reason && strlen(reason) > 123) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "reason länger als 123 Bytes");
    if (!code) code = 1000;
    if (code != 1000 && (code < 3000 || code > 4999))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Browser erlauben nur Code 1000 oder 3000–4999");
    ws_js_close(ws->id, code, reason);
    return nhal_status_ok();
}

static uint16_t ws_close_code(nhal_ws* ws) { return ws ? (uint16_t)ws_js_code(ws->id) : 0; }

static void ws_destroy(nhal_ws* ws) {
    if (!ws) return;
    ws_js_free(ws->id);
    g_alloc->free(g_alloc->user, ws, sizeof *ws);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_net_websocket_v1 table = {
    sizeof(nhal_net_websocket_v1), ws_connect, ws_state, ws_send, ws_recv, ws_wait, ws_close, ws_close_code, ws_destroy,
    ws_connect_ex,
};

const nhal_feature_impl nhal_impl_net_websocket = { 1u, feature_init, feature_shutdown, &table };
