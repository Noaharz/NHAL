/*
 * audio.output – Web (Web Audio, AudioWorklet).
 *
 * Jeder Stream hat einen eigenen AudioContext und einen AudioWorkletNode
 * (output.js). Der Worklet bittet den Hauptthread um Blöcke; NHAL ruft dort
 * render() der App in einen Puffer im Wasm-Speicher und schickt den Block an
 * den Worklet. Kein SharedArrayBuffer nötig, also keine COOP/COEP-Header.
 * Ohne Web Audio (z. B. node) liefert open() NHAL_ERR_UNAVAILABLE.
 */
#include "nhal/features/audio/output.h"
#include "nhal/nhal_backend.h"

#include <emscripten.h>
#include <string.h>

struct nhal_audio_stream {
    int id; /* Eintrag in der JS-Tabelle */
    nhal_audio_render_fn render;
    void* user;
    uint32_t channels;
    uint32_t frames_per_buffer;
    float* buffer;
    size_t buffer_bytes;
    uint64_t frames;
    int running;
};

static const nhal_allocator* g_alloc = NULL;

/* Vom Browser gerufen: Puffer füllen. */
EMSCRIPTEN_KEEPALIVE void nhal_web_audio_render(nhal_audio_stream* s, uint32_t frames) {
    memset(s->buffer, 0, (size_t)frames * s->channels * sizeof(float));
    s->render(s->user, s->buffer, frames, s->channels);
    s->frames += frames;
}

/* output.js: AudioContext und AudioWorklet anlegen. */
extern int nhal_web_audio_open(int stream, int rate, int channels, int frames, int buffer);

/* clang-format off */
EM_JS(int, nhal_js_audio_rate, (int id), { return globalThis.nhalAudio.streams[id].ctx.sampleRate | 0; })

EM_JS(void, nhal_js_audio_start, (int id), {
    const s = globalThis.nhalAudio.streams[id];
    s.started = true;
    if (s.node) s.node.connect(s.ctx.destination); /* sonst verbindet output.js nach dem Laden */
    s.ctx.resume();
})

EM_JS(void, nhal_js_audio_stop, (int id), {
    const s = globalThis.nhalAudio.streams[id];
    s.started = false;
    if (s.node) { try { s.node.disconnect(); } catch (e) {} }
    s.ctx.suspend();
})

/* 0 läuft, 1 angehalten oder Worklet lädt noch, 2 Worklet ließ sich nicht laden */
EM_JS(int, nhal_js_audio_suspended, (int id), {
    const s = globalThis.nhalAudio.streams[id];
    if (s.failed) return 2;
    return s.ctx.state !== "running" || !s.node ? 1 : 0;
})

EM_JS(void, nhal_js_audio_close, (int id), {
    const s = globalThis.nhalAudio.streams[id];
    s.started = false;
    if (s.node) { s.node.port.onmessage = null; try { s.node.disconnect(); } catch (e) {} }
    s.ctx.close();
    delete globalThis.nhalAudio.streams[id];
})
/* clang-format on */

static uint32_t round_frames(uint32_t want) { /* Vielfaches der 128 Frames des Worklets, 128..16384 */
    uint32_t f = (want + 127u) / 128u * 128u;
    return f < 128u ? 128u : f > 16384u ? 16384u : f;
}

static nhal_status audio_open(const nhal_audio_config* cfg, nhal_audio_stream** out, nhal_audio_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!cfg || !cfg->render) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "config.render fehlt");
    const uint32_t channels = cfg->channels ? cfg->channels : 2u;
    if (channels > 32) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Kanäle");
    const uint32_t frames = round_frames(cfg->frames_per_buffer ? cfg->frames_per_buffer : 1024u);

    nhal_audio_stream* s = (nhal_audio_stream*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_audio_stream));
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Audio-Stream");
    memset(s, 0, sizeof *s);
    s->render = cfg->render;
    s->user = cfg->user;
    s->channels = channels;
    s->frames_per_buffer = frames;
    s->buffer_bytes = (size_t)frames * channels * sizeof(float);
    s->buffer = (float*)g_alloc->alloc(g_alloc->user, s->buffer_bytes, 16);
    if (!s->buffer) {
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Audio-Puffer");
    }
    s->id = nhal_web_audio_open((int)(intptr_t)s, (int)cfg->sample_rate, (int)channels, (int)frames,
                               (int)(intptr_t)s->buffer);
    if (s->id <= 0) {
        const char* why = s->id == -1   ? "Dieser Browser bzw. diese Umgebung hat kein Web Audio"
                          : s->id == -3 ? "Kein AudioWorklet (nur in sicheren Kontexten: https oder localhost)"
                                        : "AudioContext ließ sich mit diesem Format nicht anlegen";
        g_alloc->free(g_alloc->user, s->buffer, s->buffer_bytes);
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, why);
    }
    if (actual) {
        actual->sample_rate = (uint32_t)nhal_js_audio_rate(s->id);
        actual->channels = channels;
        actual->frames_per_buffer = frames;
    }
    *out = s;
    return nhal_status_ok();
}

static nhal_status audio_start(nhal_audio_stream* s) {
    nhal_js_audio_start(s->id);
    s->running = 1;
    return nhal_status_ok();
}

static nhal_status audio_stop(nhal_audio_stream* s) {
    nhal_js_audio_stop(s->id);
    s->running = 0;
    return nhal_status_ok();
}

static void audio_close(nhal_audio_stream* s) {
    if (!s) return;
    nhal_js_audio_close(s->id);
    g_alloc->free(g_alloc->user, s->buffer, s->buffer_bytes);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_audio_state audio_state(const nhal_audio_stream* s) {
    if (!s->running) return NHAL_AUDIO_STOPPED;
    const int st = nhal_js_audio_suspended(s->id);
    return st == 2 ? NHAL_AUDIO_STOPPED : st ? NHAL_AUDIO_SUSPENDED : NHAL_AUDIO_RUNNING;
}

static uint64_t audio_frames(const nhal_audio_stream* s) { return s->frames; }

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_audio_output_v1 table = {
    sizeof(nhal_audio_output_v1), audio_open, audio_close, audio_start, audio_stop, audio_state, audio_frames,
};

const nhal_feature_impl nhal_impl_audio_output = { 1u, feature_init, feature_shutdown, &table };
