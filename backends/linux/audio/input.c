/*
 * audio.input – Linux (ALSA, Gerät "default" oder ein Eingang aus devices()).
 *
 * "default" ist auf Desktops meist PipeWire bzw. PulseAudio über das ALSA-
 * Plugin. Einzelne Karten öffnet NHAL über plughw, das Rate, Kanäle und Format
 * umrechnet. Ein Thread je laufender Aufnahme liest nicht blockierend und
 * wartet dazwischen höchstens 50 ms, damit stop() schnell zurückkehrt.
 */
#define _GNU_SOURCE

#include "common/audio/capture_ring.h"

#include <alsa/asoundlib.h>
#include <pthread.h>

enum { CHUNK = 512 };

struct nhal_audio_capture {
    snd_pcm_t* pcm;
    nhal_capture_ring ring;
    pthread_t thread;
    bool thread_alive;
    nhal_atomic_u32 quit;
    nhal_atomic_u32 lost;
    float chunk[CHUNK * 8]; /* höchstens 8 Kanäle */
};

static const nhal_allocator* g_alloc;

static nhal_audio_permission permission(void) { return NHAL_AUDIO_PERMISSION_GRANTED; }
static nhal_status request_permission(void) { return nhal_status_ok(); }

/* ALSA schreibt Fehler sonst selbst auf stderr; NHAL meldet den Grund im Status. */
static void quiet(const char* file, int line, const char* fn, int err, const char* fmt, ...) {
    (void)file;
    (void)line;
    (void)fn;
    (void)err;
    (void)fmt;
}

/* ── Geräte ────────────────────────────────────────────────────────────── */

static void add(nhal_audio_input_device* out, uint32_t capacity, uint32_t* count, const char* id, const char* name, bool def) {
    if (*count < capacity) {
        nhal_capture_text(out[*count].id, id);
        nhal_capture_text(out[*count].name, name);
        out[*count].is_default = def;
    }
    ++*count;
}

static nhal_status devices(nhal_audio_input_device* out, uint32_t capacity, uint32_t* count) {
    if (!count || (capacity && !out)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "count oder out fehlt");
    *count = 0;
    snd_pcm_t* pcm = NULL;
    const int rc = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (rc >= 0) snd_pcm_close(pcm);
    if (rc >= 0 || rc == -EBUSY) add(out, capacity, count, "default", "Standardgerät", true);

    snd_ctl_card_info_t* card;
    snd_pcm_info_t* info;
    snd_ctl_card_info_alloca(&card);
    snd_pcm_info_alloca(&info);
    int c = -1;
    while (snd_card_next(&c) == 0 && c >= 0) {
        char hw[32];
        snprintf(hw, sizeof hw, "hw:%d", c);
        snd_ctl_t* ctl = NULL;
        if (snd_ctl_open(&ctl, hw, SND_CTL_NONBLOCK) < 0) continue;
        if (snd_ctl_card_info(ctl, card) >= 0) {
            int dev = -1;
            while (snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
                snd_pcm_info_set_device(info, (unsigned)dev);
                snd_pcm_info_set_subdevice(info, 0);
                snd_pcm_info_set_stream(info, SND_PCM_STREAM_CAPTURE);
                if (snd_ctl_pcm_info(ctl, info) < 0) continue; /* nur Ausgabe */
                char id[NHAL_AUDIO_DEVICE_TEXT], name[NHAL_AUDIO_DEVICE_TEXT];
                snprintf(id, sizeof id, "plughw:CARD=%s,DEV=%d", snd_ctl_card_info_get_id(card), dev);
                snprintf(name, sizeof name, "%s: %s", snd_ctl_card_info_get_name(card), snd_pcm_info_get_name(info));
                add(out, capacity, count, id, name, false);
            }
        }
        snd_ctl_close(ctl);
    }
    return nhal_status_ok();
}

/* ── Aufnahme ──────────────────────────────────────────────────────────── */

static void* pump(void* arg) {
    nhal_audio_capture* s = (nhal_audio_capture*)arg;
    pthread_setname_np(pthread_self(), "nhal-audio-in");
    while (!nhal_atomic_load(&s->quit)) {
        snd_pcm_sframes_t n = snd_pcm_readi(s->pcm, s->chunk, CHUNK);
        if (n > 0) {
            nhal_capture_ring_push(&s->ring, s->chunk, (uint32_t)n);
            continue;
        }
        if (n == 0 || n == -EAGAIN) {
            n = snd_pcm_wait(s->pcm, 50);
            if (n >= 0) continue;
        }
        /* Überlauf (EPIPE) oder Ruhezustand (ESTRPIPE): neu aufsetzen; sonst ist das Gerät weg. */
        if (snd_pcm_recover(s->pcm, (int)n, 1) < 0 || snd_pcm_start(s->pcm) < 0) {
            nhal_atomic_store(&s->lost, 1);
            break;
        }
    }
    return NULL;
}

static nhal_status input_open(const nhal_audio_input_config* cfg, nhal_audio_capture** out, nhal_audio_input_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_audio_input_format f;
    const nhal_status st = nhal_capture_config(cfg, &f);
    if (st.code) return st;

    snd_pcm_t* pcm = NULL;
    int rc = snd_pcm_open(&pcm, cfg->device_id ? cfg->device_id : "default", SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (rc == -EBUSY) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahmegerät ist von einem anderen Programm belegt");
    if (rc < 0) {
        return cfg->device_id ? nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Aufnahmegerät mit dieser ID")
                              : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein ALSA-Aufnahmegerät \"default\" (kein Mikrofon oder Server?)");
    }
    unsigned rate = f.sample_rate;
    snd_pcm_uframes_t period = rate / 100u, size = rate / 10u; /* 10 ms, 100 ms */
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    rc = snd_pcm_hw_params_any(pcm, hw);
    if (rc >= 0) rc = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (rc >= 0) rc = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_FLOAT);
    if (rc >= 0) rc = snd_pcm_hw_params_set_channels(pcm, hw, f.channels);
    if (rc >= 0) rc = snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, NULL);
    if (rc >= 0) rc = snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, NULL);
    if (rc >= 0) rc = snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &size);
    if (rc >= 0) rc = snd_pcm_hw_params(pcm, hw);
    if (rc < 0) {
        snd_pcm_close(pcm);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahmegerät nimmt float32 mit dieser Kanalzahl nicht an");
    }
    f.sample_rate = rate;

    nhal_audio_capture* s = (nhal_audio_capture*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_audio_capture));
    if (!s) {
        snd_pcm_close(pcm);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Aufnahme");
    }
    memset(s, 0, sizeof *s);
    nhal_atomic_init(&s->quit, 0);
    nhal_atomic_init(&s->lost, 0);
    s->pcm = pcm;
    if (!nhal_capture_ring_init(&s->ring, g_alloc, &f)) {
        snd_pcm_close(pcm);
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Aufnahmepuffer");
    }
    if (actual) *actual = f;
    *out = s;
    return nhal_status_ok();
}

static nhal_status input_stop(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (!s->thread_alive) return nhal_status_ok();
    nhal_atomic_store(&s->quit, 1);
    pthread_join(s->thread, NULL);
    s->thread_alive = false;
    snd_pcm_drop(s->pcm);
    nhal_atomic_store(&s->lost, 0);
    return nhal_status_ok();
}

static nhal_status input_start(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (nhal_atomic_load(&s->lost)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gerät ist weg, Aufnahme neu öffnen");
    if (s->thread_alive) return nhal_status_ok();
    nhal_capture_ring_clear(&s->ring);
    nhal_atomic_store(&s->quit, 0);
    if (snd_pcm_prepare(s->pcm) < 0 || snd_pcm_start(s->pcm) < 0)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahme ließ sich nicht starten");
    if (pthread_create(&s->thread, NULL, pump, s) != 0) {
        snd_pcm_drop(s->pcm);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Audio-Thread ließ sich nicht anlegen");
    }
    s->thread_alive = true;
    return nhal_status_ok();
}

static void input_close(nhal_audio_capture* s) {
    if (!s) return;
    input_stop(s);
    snd_pcm_close(s->pcm);
    nhal_capture_ring_free(&s->ring, g_alloc);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_audio_input_state input_state(const nhal_audio_capture* s) {
    if (!s || !s->thread_alive) return NHAL_AUDIO_INPUT_STOPPED;
    return nhal_atomic_load(&((nhal_audio_capture*)s)->lost) ? NHAL_AUDIO_INPUT_LOST : NHAL_AUDIO_INPUT_RUNNING;
}

static uint32_t input_available(const nhal_audio_capture* s) { return s ? nhal_capture_ring_available(&s->ring) : 0u; }
static uint32_t input_read(nhal_audio_capture* s, float* out, uint32_t n) { return s ? nhal_capture_ring_read(&s->ring, out, n) : 0u; }
static uint64_t input_dropped(const nhal_audio_capture* s) { return s ? nhal_capture_ring_dropped(&s->ring) : 0u; }

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    snd_lib_error_set_handler(quiet); /* wie audio.output */
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    snd_lib_error_set_handler(NULL);
    g_alloc = NULL;
}

static const nhal_audio_input_v1 table = {
    sizeof(nhal_audio_input_v1), permission, request_permission, devices, input_open, input_close, input_start, input_stop,
    input_state, input_available, input_read, input_dropped,
};

const nhal_feature_impl nhal_impl_audio_input = { 1u, feature_init, feature_shutdown, &table };
