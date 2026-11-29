/*
 * audio.output – Linux (ALSA, Gerät "default").
 *
 * "default" ist auf Desktops meist PipeWire bzw. PulseAudio über das ALSA-
 * Plugin; die rechnen Rate und Format selbst um. Ein eigener Thread ruft
 * render() der App und schreibt mit snd_pcm_writei. Bei Unterlauf (EPIPE)
 * setzt NHAL den Strom neu auf.
 */
#define _GNU_SOURCE

#include "nhal/features/audio/output.h"
#include "nhal/nhal_backend.h"

#include <alsa/asoundlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

struct nhal_audio_stream {
    snd_pcm_t* pcm;
    nhal_audio_render_fn render;
    void* user;
    uint32_t channels, rate, frames_per_buffer;
    float* buffer;
    size_t buffer_bytes;
    pthread_t thread;
    bool thread_alive;
    atomic_bool running;
    atomic_bool quit;
    _Atomic uint64_t frames;
};

static const nhal_allocator* g_alloc;

static void* pump(void* arg) {
    nhal_audio_stream* s = (nhal_audio_stream*)arg;
    pthread_setname_np(pthread_self(), "nhal-audio");
    while (!atomic_load(&s->quit)) {
        if (!atomic_load(&s->running)) {
            struct timespec ts = { 0, 2000000 };
            nanosleep(&ts, NULL);
            continue;
        }
        const uint32_t n = s->frames_per_buffer;
        memset(s->buffer, 0, s->buffer_bytes);
        s->render(s->user, s->buffer, n, s->channels);
        const float* p = s->buffer;
        snd_pcm_uframes_t left = n;
        while (left && !atomic_load(&s->quit)) {
            const snd_pcm_sframes_t w = snd_pcm_writei(s->pcm, p, left);
            if (w == -EAGAIN) continue;
            if (w < 0) {
                if (snd_pcm_recover(s->pcm, (int)w, 1) < 0) break; /* z. B. Gerät weg */
                continue;
            }
            p += (size_t)w * s->channels;
            left -= (snd_pcm_uframes_t)w;
        }
        atomic_fetch_add(&s->frames, n);
    }
    return NULL;
}

static nhal_status audio_open(const nhal_audio_config* cfg, nhal_audio_stream** out, nhal_audio_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!cfg || !cfg->render) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "config.render fehlt");
    const uint32_t channels = cfg->channels ? cfg->channels : 2u;
    if (channels > 32) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Kanäle");

    snd_pcm_t* pcm = NULL;
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein ALSA-Gerät \"default\" (kein Audiogerät oder Server?)");
    unsigned rate = cfg->sample_rate ? cfg->sample_rate : 48000u;
    snd_pcm_uframes_t period = cfg->frames_per_buffer ? cfg->frames_per_buffer : 512u;
    snd_pcm_uframes_t buffer_size = period * 3u;
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    int rc = snd_pcm_hw_params_any(pcm, hw);
    if (rc >= 0) rc = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (rc >= 0) rc = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_FLOAT_LE);
    if (rc >= 0) rc = snd_pcm_hw_params_set_channels(pcm, hw, channels);
    if (rc >= 0) rc = snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, NULL);
    if (rc >= 0) rc = snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, NULL);
    if (rc >= 0) rc = snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer_size);
    if (rc >= 0) rc = snd_pcm_hw_params(pcm, hw);
    if (rc < 0) {
        snd_pcm_close(pcm);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gerät nimmt float32 mit dieser Kanalzahl nicht an");
    }
    snd_pcm_hw_params_get_period_size(hw, &period, NULL);

    nhal_audio_stream* s = (nhal_audio_stream*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_audio_stream));
    if (!s) {
        snd_pcm_close(pcm);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Audio-Stream");
    }
    memset(s, 0, sizeof *s);
    s->pcm = pcm;
    s->render = cfg->render;
    s->user = cfg->user;
    s->channels = channels;
    s->rate = rate;
    s->frames_per_buffer = (uint32_t)period;
    s->buffer_bytes = (size_t)period * channels * sizeof(float);
    s->buffer = (float*)g_alloc->alloc(g_alloc->user, s->buffer_bytes, 16);
    atomic_init(&s->running, false);
    atomic_init(&s->quit, false);
    atomic_init(&s->frames, 0);
    if (!s->buffer || pthread_create(&s->thread, NULL, pump, s) != 0) {
        if (s->buffer) g_alloc->free(g_alloc->user, s->buffer, s->buffer_bytes);
        g_alloc->free(g_alloc->user, s, sizeof *s);
        snd_pcm_close(pcm);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Audio-Thread oder Puffer ließ sich nicht anlegen");
    }
    s->thread_alive = true;
    if (actual) {
        actual->sample_rate = rate;
        actual->channels = channels;
        actual->frames_per_buffer = (uint32_t)period;
    }
    *out = s;
    return nhal_status_ok();
}

static nhal_status audio_start(nhal_audio_stream* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Stream ist NULL");
    snd_pcm_prepare(s->pcm);
    atomic_store(&s->running, true);
    return nhal_status_ok();
}

static nhal_status audio_stop(nhal_audio_stream* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Stream ist NULL");
    atomic_store(&s->running, false);
    snd_pcm_drop(s->pcm); /* bricht auch ein laufendes writei ab */
    return nhal_status_ok();
}

static void audio_close(nhal_audio_stream* s) {
    if (!s) return;
    atomic_store(&s->quit, true);
    snd_pcm_drop(s->pcm);
    if (s->thread_alive) pthread_join(s->thread, NULL);
    snd_pcm_close(s->pcm);
    g_alloc->free(g_alloc->user, s->buffer, s->buffer_bytes);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_audio_state audio_state(const nhal_audio_stream* s) {
    return s && atomic_load(&((nhal_audio_stream*)s)->running) ? NHAL_AUDIO_RUNNING : NHAL_AUDIO_STOPPED;
}

static uint64_t audio_frames(const nhal_audio_stream* s) {
    return s ? atomic_load(&((nhal_audio_stream*)s)->frames) : 0u;
}

/* ALSA schreibt Fehler sonst selbst auf stderr; NHAL meldet den Grund im Status. */
static void quiet(const char* file, int line, const char* fn, int err, const char* fmt, ...) {
    (void)file;
    (void)line;
    (void)fn;
    (void)err;
    (void)fmt;
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    snd_lib_error_set_handler(quiet);
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    snd_lib_error_set_handler(NULL);
    g_alloc = NULL;
}

static const nhal_audio_output_v1 table = {
    sizeof(nhal_audio_output_v1), audio_open, audio_close, audio_start, audio_stop, audio_state, audio_frames,
};

const nhal_feature_impl nhal_impl_audio_output = { 1u, feature_init, feature_shutdown, &table };
