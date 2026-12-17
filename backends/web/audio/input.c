/*
 * audio.input – Web (getUserMedia mit AudioWorklet).
 *
 * Alles läuft im Hauptthread: Der Worklet (input.js) schickt Blöcke, NHAL
 * legt sie in denselben Ringpuffer wie die anderen Plattformen. Das Mikrofon
 * öffnet erst start(); stop() gibt es wieder frei, damit die Anzeige des
 * Browsers ausgeht. Kein SharedArrayBuffer nötig.
 */
#include "common/audio/capture_ring.h"

#include <emscripten.h>

enum { BLOCK = 512 }; /* Frames je Block aus dem Worklet */

struct nhal_audio_capture {
    int id; /* Eintrag in der JS-Tabelle, 0 = gestoppt */
    nhal_audio_input_format format;
    nhal_capture_ring ring;
    float* block;
    size_t block_bytes;
    bool has_device;
    char device_id[NHAL_AUDIO_DEVICE_TEXT];
};

static const nhal_allocator* g_alloc;

/* input.js */
extern int nhal_web_input_init(void); /* 0 = Browser kann kein Mikrofon */
extern void nhal_web_input_exit(void);
extern int nhal_web_input_permission(void);
extern void nhal_web_input_request(void);
extern int nhal_web_input_count(void);
extern int nhal_web_input_device(int index, char* id, char* name, int cap); /* 1 = Standardgerät */
extern int nhal_web_input_start(void* capture, int rate, int channels, int frames, float* block, const char* device_id);
extern int nhal_web_input_state(int id);
extern void nhal_web_input_stop(int id);

static bool g_available;

/* Vom Browser gerufen: ein Block liegt in s->block. */
EMSCRIPTEN_KEEPALIVE void nhal_web_input_push(nhal_audio_capture* s) { nhal_capture_ring_push(&s->ring, s->block, BLOCK); }

static nhal_status unsupported(void) {
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Kein Mikrofonzugriff (nur im Browser und in sicheren Kontexten: https oder localhost)");
}

static nhal_status denied(void) {
    return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Mikrofon nicht erlaubt (Seiten-Einstellungen des Browsers)");
}

static nhal_audio_permission permission(void) {
    return g_available ? (nhal_audio_permission)nhal_web_input_permission() : NHAL_AUDIO_PERMISSION_DENIED;
}

static nhal_status request_permission(void) {
    if (!g_available) return unsupported();
    const nhal_audio_permission p = permission();
    if (p == NHAL_AUDIO_PERMISSION_DENIED) return denied();
    if (p == NHAL_AUDIO_PERMISSION_PENDING) nhal_web_input_request();
    return nhal_status_ok();
}

static nhal_status devices(nhal_audio_input_device* out, uint32_t capacity, uint32_t* count) {
    if (!count || (capacity && !out)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "count oder out fehlt");
    *count = g_available ? (uint32_t)nhal_web_input_count() : 0u;
    for (uint32_t i = 0; i < *count && i < capacity; ++i)
        out[i].is_default = nhal_web_input_device((int)i, out[i].id, out[i].name, NHAL_AUDIO_DEVICE_TEXT) != 0;
    return nhal_status_ok();
}

static void destroy(nhal_audio_capture* s) {
    if (s->block) g_alloc->free(g_alloc->user, s->block, s->block_bytes);
    nhal_capture_ring_free(&s->ring, g_alloc);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status input_open(const nhal_audio_input_config* cfg, nhal_audio_capture** out, nhal_audio_input_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_audio_input_format f;
    const nhal_status st = nhal_capture_config(cfg, &f);
    if (st.code) return st;
    if (!g_available) return unsupported();
    if (cfg->device_id) {
        bool found = false;
        const int n = nhal_web_input_count();
        for (int i = 0; i < n && !found; ++i) {
            nhal_audio_input_device d;
            nhal_web_input_device(i, d.id, d.name, NHAL_AUDIO_DEVICE_TEXT);
            found = d.id[0] && strcmp(d.id, cfg->device_id) == 0;
        }
        if (!found) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Aufnahmegerät mit dieser ID");
    }
    nhal_audio_capture* s = (nhal_audio_capture*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_audio_capture));
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Aufnahme");
    memset(s, 0, sizeof *s);
    s->format = f;
    s->block_bytes = (size_t)BLOCK * f.channels * sizeof(float);
    s->block = (float*)g_alloc->alloc(g_alloc->user, s->block_bytes, 16);
    if (!s->block || !nhal_capture_ring_init(&s->ring, g_alloc, &f)) {
        destroy(s);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Aufnahmepuffer");
    }
    if (cfg->device_id) {
        s->has_device = true;
        nhal_capture_text(s->device_id, cfg->device_id);
    }
    if (actual) *actual = f;
    *out = s;
    return nhal_status_ok();
}

static nhal_status input_start(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (s->id) {
        return nhal_web_input_state(s->id) == NHAL_AUDIO_INPUT_LOST
                   ? nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gerät ist weg, Aufnahme neu öffnen")
                   : nhal_status_ok();
    }
    const nhal_audio_permission p = permission();
    if (p == NHAL_AUDIO_PERMISSION_DENIED) return denied();
    if (p == NHAL_AUDIO_PERMISSION_PENDING) return nhal_status_error(NHAL_ERR_BUSY, "Erst request_permission() und auf die Antwort warten");
    nhal_capture_ring_clear(&s->ring);
    s->id = nhal_web_input_start(s, (int)s->format.sample_rate, (int)s->format.channels, BLOCK, s->block,
                                 s->has_device ? s->device_id : NULL);
    return nhal_status_ok();
}

static nhal_status input_stop(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (s->id) nhal_web_input_stop(s->id);
    s->id = 0;
    return nhal_status_ok();
}

static void input_close(nhal_audio_capture* s) {
    if (!s) return;
    input_stop(s);
    destroy(s);
}

static nhal_audio_input_state input_state(const nhal_audio_capture* s) {
    return s && s->id ? (nhal_audio_input_state)nhal_web_input_state(s->id) : NHAL_AUDIO_INPUT_STOPPED;
}

static uint32_t input_available(const nhal_audio_capture* s) { return s ? nhal_capture_ring_available(&s->ring) : 0u; }
static uint32_t input_read(nhal_audio_capture* s, float* out, uint32_t n) { return s ? nhal_capture_ring_read(&s->ring, out, n) : 0u; }
static uint64_t input_dropped(const nhal_audio_capture* s) { return s ? nhal_capture_ring_dropped(&s->ring) : 0u; }

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    g_available = nhal_web_input_init() != 0;
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    if (g_available) nhal_web_input_exit();
    g_available = false;
    g_alloc = NULL;
}

static const nhal_audio_input_v1 table = {
    sizeof(nhal_audio_input_v1), permission, request_permission, devices, input_open, input_close, input_start, input_stop,
    input_state, input_available, input_read, input_dropped,
};

const nhal_feature_impl nhal_impl_audio_input = { 1u, feature_init, feature_shutdown, &table };
