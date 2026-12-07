/*
 * audio.mixer – plattformunabhängig, reines C, freestanding-fähig (ohne libm).
 *
 * Steuer-Thread → Audio-Thread: Ein-Schreiber-ein-Leser-Ring aus Befehlen
 * (Atomics, keine Sperren). Der Zustand der Stimmen-Slots (frei/belegt und
 * Generation) liegt in je einem atomaren Wort, damit play() einen freien Slot
 * findet und voice_playing() ohne Befehl antworten kann.
 *
 * Strom-Stimmen haben statt eines Sounds eine kleine Schlange von Puffern der
 * App (höchstens STREAM_QUEUE). Der Audio-Thread zählt fertig gespielte
 * Puffer in einem atomaren Zähler je Slot; der Steuer-Thread zählt die
 * eingereichten und lehnt ab, wenn die Schlange voll ist.
 *
 * Hall je Bus: 8 Kammfilter mit gedämpfter Rückkopplung parallel, danach 4
 * Allpässe in Reihe (Schroeder/Moorer); jeder Kanal hat eigene, leicht
 * versetzte Längen, damit Stereo breit klingt. Den Speicher holt
 * bus_set_reverb() auf dem Steuer-Thread (einmal je Bus, frei erst mit
 * destroy); der Audio-Thread allokiert nicht.
 *
 * render() arbeitet in Blöcken von BLOCK Frames: Bus-Puffer nullen, Stimmen
 * auf ihre Busse mischen, Busse von der höchsten Nummer abwärts filtern,
 * Lautstärke anwenden und in den Eltern-Bus addieren, am Master begrenzen.
 */
#include "nhal/features/audio/mixer.h"
#include "nhal/nhal_backend.h"

#include "common/atomic.h"
#include <string.h>

#define BLOCK 256u
#define QUEUE 1024u /* Zweierpotenz */
#define STREAM_QUEUE 8u /* Zweierpotenz */
#define PI_F 3.14159265358979f

static const nhal_allocator* g_alloc;

/* ── kleine Mathematik (freestanding, ohne libm) ───────────────────────── */

static float sin_f(float x) {
    while (x > PI_F) x -= 2.0f * PI_F;
    while (x < -PI_F) x += 2.0f * PI_F;
    if (x > 0.5f * PI_F) x = PI_F - x; /* sin(π − x) = sin(x) */
    if (x < -0.5f * PI_F) x = -PI_F - x;
    const float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f * (1.0f - x2 / 110.0f)))));
}

static float cos_f(float x) { return sin_f(x + 0.5f * PI_F); }

static bool finite_f(float v) { return v == v && v < 3.0e38f && v > -3.0e38f; }

/* ── Strukturen ────────────────────────────────────────────────────────── */

typedef enum cmd_type {
    CMD_PLAY = 1,
    CMD_STOP,
    CMD_SET,
    CMD_BUS_VOLUME,
    CMD_BUS_FILTER,
    CMD_BUS_PARENT,
    CMD_QUEUE,
    CMD_BUS_REVERB
} cmd_type;

typedef struct cmd {
    cmd_type type;
    uint32_t index, gen;
    nhal_audio_sound sound;
    nhal_audio_play_desc play;
    float v[5]; /* SET: volume, pan, pitch; BUS_VOLUME: v[0]; BUS_FILTER: b0 b1 b2 a1 a2 */
    uint32_t u;  /* BUS_FILTER: Typ; BUS_PARENT: Eltern-Bus; PLAY: 1 = Strom */
} cmd;

typedef struct chunk {
    const float* samples;
    uint32_t frames;
} chunk;

typedef struct voice {
    bool active, stopping;
    uint32_t gen;
    nhal_audio_sound sound;
    double pos, step;
    float volume, pan, pitch;
    bool loop;
    uint32_t bus;
    float gain[NHAL_AUDIO_MAX_CHANNELS]; /* aktuell */
    float target[NHAL_AUDIO_MAX_CHANNELS];
    bool stream;               /* sound ist der aktuelle Puffer (frames 0 = keiner) */
    chunk q[STREAM_QUEUE];     /* weitere Puffer */
    uint32_t qh, qt;
} voice;

typedef struct voice_ctl { /* Steuer-Thread */
    bool stream;
    uint32_t submitted;
} voice_ctl;

enum { COMBS = 8, ALLPASSES = 4 };
static const uint32_t k_comb[COMBS] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 }; /* bei 44,1 kHz */
static const uint32_t k_allpass[ALLPASSES] = { 556, 441, 341, 225 };
#define SPREAD 23u

typedef struct reverb_ch {
    float* comb[COMBS];
    float* ap[ALLPASSES];
    uint32_t cl[COMBS], cpos[COMBS], al[ALLPASSES], apos[ALLPASSES];
    float store[COMBS];
} reverb_ch;

typedef struct reverb {
    size_t bytes, floats;
    float* data;
    reverb_ch ch[NHAL_AUDIO_MAX_CHANNELS];
} reverb;

typedef struct bus {
    float volume, volume_target;
    uint32_t parent;
    nhal_audio_filter filter;
    float b0, b1, b2, a1, a2;
    float z1[NHAL_AUDIO_MAX_CHANNELS], z2[NHAL_AUDIO_MAX_CHANNELS];
    float* buf; /* BLOCK × channels */
    reverb* rev; /* NULL oder aus = kein Hall */
    bool rev_on;
    float feedback, damp, wet;
} bus;

struct nhal_audio_mixer {
    uint32_t rate, channels, max_voices, buses;
    /* gemeinsam */
    nhal_atomic_u32 head, tail; /* Leser: Audio-Thread, Schreiber: Steuer-Thread */
    nhal_atomic_u32* slot;      /* gen << 1 | belegt */
    nhal_atomic_u32* played;    /* Strom: fertig gespielte Puffer */
    nhal_atomic_u32 active;
    cmd queue[QUEUE];
    /* Steuer-Thread */
    uint32_t next_gen;
    uint32_t parent_ctl[NHAL_AUDIO_MAX_BUSES];
    voice_ctl* ctl;
    reverb* rev_ctl[NHAL_AUDIO_MAX_BUSES]; /* gehört dem Steuer-Thread, frei mit destroy */
    /* Audio-Thread */
    voice* voices;
    bus bus[NHAL_AUDIO_MAX_BUSES];
    float* memory;
    size_t memory_bytes;
};

/* ── Steuer-Thread ─────────────────────────────────────────────────────── */

static nhal_status push(nhal_audio_mixer* m, const cmd* c) {
    const uint32_t tail = nhal_atomic_load(&m->tail);
    const uint32_t head = nhal_atomic_load(&m->head);
    if (tail - head >= QUEUE) return nhal_status_error(NHAL_ERR_BUSY, "Befehlsschlange voll – render() läuft nicht oder zu selten");
    m->queue[tail & (QUEUE - 1u)] = *c;
    nhal_atomic_store(&m->tail, tail + 1u);
    return nhal_status_ok();
}

static size_t mixer_bytes(uint32_t voices, uint32_t buses, uint32_t channels) {
    return sizeof(nhal_audio_mixer) + voices * (sizeof(voice) + 2u * sizeof(nhal_atomic_u32) + sizeof(voice_ctl)) + 16u +
           (size_t)buses * BLOCK * channels * sizeof(float) + 64u;
}

static nhal_status mixer_create(const nhal_audio_mixer_desc* d, nhal_audio_mixer** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!d || d->sample_rate < 1000u || d->sample_rate > 384000u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "sample_rate: 1000..384000");
    if (!d->channels || d->channels > NHAL_AUDIO_MAX_CHANNELS)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "channels: 1..NHAL_AUDIO_MAX_CHANNELS");
    const uint32_t voices = d->max_voices ? d->max_voices : 64u;
    const uint32_t buses = d->buses ? d->buses : 1u;
    if (voices > NHAL_AUDIO_MAX_VOICES || buses > NHAL_AUDIO_MAX_BUSES)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Stimmen oder Busse");
    const size_t bytes = mixer_bytes(voices, buses, d->channels);
    uint8_t* mem = (uint8_t*)g_alloc->alloc(g_alloc->user, bytes, 16);
    if (!mem) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Mischer");
    memset(mem, 0, bytes);
    nhal_audio_mixer* m = (nhal_audio_mixer*)mem;
    uint8_t* p = mem + sizeof *m;
    p = (uint8_t*)(((uintptr_t)p + 15u) & ~(uintptr_t)15u);
    m->voices = (voice*)p;
    p += voices * sizeof(voice);
    m->slot = (nhal_atomic_u32*)p;
    p += voices * sizeof(nhal_atomic_u32);
    m->played = (nhal_atomic_u32*)p;
    p += voices * sizeof(nhal_atomic_u32);
    p = (uint8_t*)(((uintptr_t)p + 15u) & ~(uintptr_t)15u);
    m->ctl = (voice_ctl*)p;
    p += voices * sizeof(voice_ctl);
    p = (uint8_t*)(((uintptr_t)p + 15u) & ~(uintptr_t)15u);
    for (uint32_t b = 0; b < buses; ++b) {
        m->bus[b].buf = (float*)p;
        p += (size_t)BLOCK * d->channels * sizeof(float);
        m->bus[b].volume = m->bus[b].volume_target = 1.0f;
        m->bus[b].b0 = 1.0f;
    }
    m->rate = d->sample_rate;
    m->channels = d->channels;
    m->max_voices = voices;
    m->buses = buses;
    m->next_gen = 1;
    m->memory_bytes = bytes;
    for (uint32_t i = 0; i < voices; ++i) {
        nhal_atomic_init(&m->slot[i], 0u);
        nhal_atomic_init(&m->played[i], 0u);
    }
    nhal_atomic_init(&m->head, 0u);
    nhal_atomic_init(&m->tail, 0u);
    nhal_atomic_init(&m->active, 0u);
    *out = m;
    return nhal_status_ok();
}

static void mixer_destroy(nhal_audio_mixer* m) {
    if (!m) return;
    for (uint32_t b = 0; b < NHAL_AUDIO_MAX_BUSES; ++b) {
        reverb* r = m->rev_ctl[b];
        if (r) g_alloc->free(g_alloc->user, r, r->bytes);
    }
    g_alloc->free(g_alloc->user, m, m->memory_bytes);
}

static reverb* reverb_create(const nhal_audio_mixer* m) {
    const double scale = (double)m->rate / 44100.0;
    uint32_t per = 0, cl[COMBS * 2], al[ALLPASSES * 2];
    for (uint32_t odd = 0; odd < 2; ++odd) { /* Längen für gerade und ungerade Kanäle */
        for (uint32_t k = 0; k < COMBS; ++k) {
            cl[odd * COMBS + k] = (uint32_t)((double)(k_comb[k] + odd * SPREAD) * scale) + 1u;
        }
        for (uint32_t k = 0; k < ALLPASSES; ++k) {
            al[odd * ALLPASSES + k] = (uint32_t)((double)(k_allpass[k] + odd * SPREAD) * scale) + 1u;
        }
    }
    size_t floats = 0;
    for (uint32_t c = 0; c < m->channels; ++c) {
        per = 0;
        for (uint32_t k = 0; k < COMBS; ++k) per += cl[(c & 1u) * COMBS + k];
        for (uint32_t k = 0; k < ALLPASSES; ++k) per += al[(c & 1u) * ALLPASSES + k];
        floats += per;
    }
    const size_t bytes = sizeof(reverb) + floats * sizeof(float) + 16u;
    reverb* r = (reverb*)g_alloc->alloc(g_alloc->user, bytes, 16);
    if (!r) return NULL;
    memset(r, 0, bytes);
    r->bytes = bytes;
    r->floats = floats;
    r->data = (float*)(((uintptr_t)(r + 1) + 15u) & ~(uintptr_t)15u);
    float* p = r->data;
    for (uint32_t c = 0; c < m->channels; ++c) {
        reverb_ch* h = &r->ch[c];
        for (uint32_t k = 0; k < COMBS; ++k) {
            h->cl[k] = cl[(c & 1u) * COMBS + k];
            h->comb[k] = p;
            p += h->cl[k];
        }
        for (uint32_t k = 0; k < ALLPASSES; ++k) {
            h->al[k] = al[(c & 1u) * ALLPASSES + k];
            h->ap[k] = p;
            p += h->al[k];
        }
    }
    return r;
}

static bool decode_voice(const nhal_audio_mixer* m, nhal_audio_voice v, uint32_t* index, uint32_t* gen) {
    if (!m || !v) return false;
    *index = v & 0xFFu;
    *gen = v >> 8;
    return *index < m->max_voices;
}

static nhal_status start_voice(nhal_audio_mixer* m, const nhal_audio_sound* s, const nhal_audio_play_desc* d,
                               bool stream, nhal_audio_voice* out) {
    if (d->bus >= m->buses) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bus gibt es nicht");
    if (!finite_f(d->volume) || d->volume < 0.0f || !finite_f(d->pan) || d->pan < -1.0f || d->pan > 1.0f ||
        !finite_f(d->pitch) || d->pitch < 0.0f || d->pitch > 16.0f)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "volume ≥ 0, pan −1..1, pitch 0..16");
    for (uint32_t i = 0; i < m->max_voices; ++i) {
        if (nhal_atomic_load(&m->slot[i]) & 1u) continue;
        const uint32_t gen = m->next_gen;
        m->next_gen = (m->next_gen + 1u) & 0xFFFFFFu;
        if (!m->next_gen) m->next_gen = 1;
        nhal_atomic_store(&m->played[i], 0u); /* Slot frei: der Audio-Thread fasst ihn nicht an */
        m->ctl[i].stream = stream;
        m->ctl[i].submitted = 0;
        nhal_atomic_store(&m->slot[i], gen << 1 | 1u);
        cmd c;
        memset(&c, 0, sizeof c);
        c.type = CMD_PLAY;
        c.index = i;
        c.gen = gen;
        c.sound = *s;
        c.play = *d;
        c.u = stream ? 1u : 0u;
        const nhal_status st = push(m, &c);
        if (st.code) {
            nhal_atomic_store(&m->slot[i], gen << 1);
            return st;
        }
        if (out) *out = gen << 8 | i;
        return nhal_status_ok();
    }
    return nhal_status_error(NHAL_ERR_BUSY, "Alle Stimmen belegt (max_voices)");
}

static nhal_status mixer_play(nhal_audio_mixer* m, const nhal_audio_sound* s, const nhal_audio_play_desc* d,
                              nhal_audio_voice* out) {
    if (out) *out = 0;
    if (!m || !s || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mischer, Sound oder Beschreibung fehlt");
    if (!s->samples || !s->frames || !s->channels || s->channels > NHAL_AUDIO_MAX_CHANNELS || s->sample_rate < 1000u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Sound ohne Samples, Kanäle oder Rate");
    return start_voice(m, s, d, false, out);
}

static nhal_status mixer_stream_play(nhal_audio_mixer* m, uint32_t channels, uint32_t sample_rate,
                                     const nhal_audio_play_desc* d, nhal_audio_voice* out) {
    if (out) *out = 0;
    if (!m || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mischer oder Beschreibung fehlt");
    if (!channels || channels > NHAL_AUDIO_MAX_CHANNELS || sample_rate < 1000u || sample_rate > 384000u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "channels 1..NHAL_AUDIO_MAX_CHANNELS, sample_rate 1000..384000");
    if (d->loop) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Strom-Stimmen haben keine Schleife");
    nhal_audio_sound s;
    memset(&s, 0, sizeof s);
    s.channels = channels;
    s.sample_rate = sample_rate;
    return start_voice(m, &s, d, true, out);
}

static nhal_status voice_cmd(nhal_audio_mixer* m, nhal_audio_voice v, cmd* c) {
    uint32_t index, gen;
    if (!decode_voice(m, v, &index, &gen)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Stimme");
    const uint32_t s = nhal_atomic_load(&m->slot[index]);
    if (!(s & 1u) || (s >> 1) != gen) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Stimme spielt nicht mehr");
    c->index = index;
    c->gen = gen;
    return push(m, c);
}

static nhal_status mixer_voice_stop(nhal_audio_mixer* m, nhal_audio_voice v) {
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_STOP;
    return voice_cmd(m, v, &c);
}

static nhal_status mixer_voice_set(nhal_audio_mixer* m, nhal_audio_voice v, float volume, float pan, float pitch) {
    if (!finite_f(volume) || volume < 0.0f || !finite_f(pan) || pan < -1.0f || pan > 1.0f || !finite_f(pitch) ||
        pitch < 0.0f || pitch > 16.0f)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "volume ≥ 0, pan −1..1, pitch 0..16");
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_SET;
    c.v[0] = volume;
    c.v[1] = pan;
    c.v[2] = pitch;
    return voice_cmd(m, v, &c);
}

static nhal_status mixer_stream_queue(nhal_audio_mixer* m, nhal_audio_voice v, const float* samples, uint32_t frames) {
    if (!samples || !frames) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer ohne Samples");
    uint32_t index, gen;
    if (!decode_voice(m, v, &index, &gen)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Stimme");
    const uint32_t s = nhal_atomic_load(&m->slot[index]);
    if (!(s & 1u) || (s >> 1) != gen) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Stimme spielt nicht mehr");
    voice_ctl* vc = &m->ctl[index];
    if (!vc->stream) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Strom-Stimme (stream_play)");
    /* aktueller Puffer + Schlange: höchstens STREAM_QUEUE ausstehend */
    if (vc->submitted - nhal_atomic_load(&m->played[index]) >= STREAM_QUEUE)
        return nhal_status_error(NHAL_ERR_BUSY, "Schon NHAL_AUDIO_STREAM_QUEUE Puffer ausstehend");
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_QUEUE;
    c.index = index;
    c.gen = gen;
    c.sound.samples = samples;
    c.sound.frames = frames;
    const nhal_status st = push(m, &c);
    if (!st.code) ++vc->submitted;
    return st;
}

static uint32_t mixer_stream_played(const nhal_audio_mixer* m, nhal_audio_voice v) {
    uint32_t index, gen;
    if (!decode_voice(m, v, &index, &gen)) return 0;
    return nhal_atomic_load(&((nhal_audio_mixer*)m)->played[index]);
}

static bool mixer_voice_playing(const nhal_audio_mixer* m, nhal_audio_voice v) {
    uint32_t index, gen;
    if (!decode_voice(m, v, &index, &gen)) return false;
    const uint32_t s = nhal_atomic_load(&((nhal_audio_mixer*)m)->slot[index]);
    return (s & 1u) && (s >> 1) == gen;
}

static nhal_status mixer_bus_set_volume(nhal_audio_mixer* m, uint32_t b, float volume) {
    if (!m || b >= m->buses || !finite_f(volume) || volume < 0.0f)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bus unbekannt oder volume < 0");
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_BUS_VOLUME;
    c.index = b;
    c.v[0] = volume;
    return push(m, &c);
}

static nhal_status mixer_bus_set_filter(nhal_audio_mixer* m, uint32_t b, nhal_audio_filter type, float cutoff, float q) {
    if (!m || b >= m->buses) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bus unbekannt");
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_BUS_FILTER;
    c.index = b;
    c.u = (uint32_t)type;
    c.v[0] = 1.0f; /* NONE: durchlassen */
    if (type == NHAL_AUDIO_FILTER_LOWPASS || type == NHAL_AUDIO_FILTER_HIGHPASS) {
        if (!finite_f(cutoff) || cutoff <= 0.0f || cutoff >= 0.5f * (float)m->rate || !finite_f(q) || q <= 0.0f)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "cutoff 0..Rate/2 und q > 0");
        /* Biquad nach RBJ (Audio EQ Cookbook). */
        const float w0 = 2.0f * PI_F * cutoff / (float)m->rate;
        const float cw = cos_f(w0), alpha = sin_f(w0) / (2.0f * q);
        const float a0 = 1.0f + alpha;
        const float k = type == NHAL_AUDIO_FILTER_LOWPASS ? (1.0f - cw) : (1.0f + cw);
        c.v[0] = k * 0.5f / a0;
        c.v[1] = (type == NHAL_AUDIO_FILTER_LOWPASS ? k : -k) / a0;
        c.v[2] = c.v[0];
        c.v[3] = -2.0f * cw / a0;
        c.v[4] = (1.0f - alpha) / a0;
    } else if (type != NHAL_AUDIO_FILTER_NONE) {
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Filter");
    }
    return push(m, &c);
}

static nhal_status mixer_bus_set_reverb(nhal_audio_mixer* m, uint32_t b, float room, float damping, float wet) {
    if (!m || b >= m->buses) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bus unbekannt");
    if (!finite_f(room) || room < 0.0f || room > 1.0f || !finite_f(damping) || damping < 0.0f || damping > 1.0f ||
        !finite_f(wet) || wet < 0.0f || wet > 1.0f)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "room, damping und wet: 0..1");
    if (wet > 0.0f && !m->rev_ctl[b]) {
        m->rev_ctl[b] = reverb_create(m);
        if (!m->rev_ctl[b]) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Hall");
    }
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_BUS_REVERB;
    c.index = b;
    c.v[0] = room * 0.28f + 0.7f; /* Rückkopplung der Kammfilter */
    c.v[1] = damping * 0.4f;
    c.v[2] = wet;
    return push(m, &c);
}

static nhal_status mixer_bus_set_parent(nhal_audio_mixer* m, uint32_t b, uint32_t parent) {
    if (!m || b == 0 || b >= m->buses || parent >= b)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bus unbekannt, Master oder parent ≥ bus");
    cmd c;
    memset(&c, 0, sizeof c);
    c.type = CMD_BUS_PARENT;
    c.index = b;
    c.u = parent;
    m->parent_ctl[b] = parent;
    return push(m, &c);
}

/* ── Audio-Thread ──────────────────────────────────────────────────────── */

static void compute_targets(const nhal_audio_mixer* m, voice* v) {
    const float vol = v->stopping ? 0.0f : v->volume;
    for (uint32_t c = 0; c < m->channels; ++c) v->target[c] = vol;
    if (m->channels != 2) return;
    if (v->sound.channels == 1) { /* gleiche Leistung */
        const float a = (v->pan + 1.0f) * 0.25f * PI_F;
        v->target[0] = vol * cos_f(a);
        v->target[1] = vol * sin_f(a);
    } else { /* Balance */
        v->target[0] = vol * (v->pan > 0.0f ? 1.0f - v->pan : 1.0f);
        v->target[1] = vol * (v->pan < 0.0f ? 1.0f + v->pan : 1.0f);
    }
}

static void set_step(const nhal_audio_mixer* m, voice* v) {
    const float pitch = v->pitch > 0.0f ? v->pitch : 1.0f;
    v->step = (double)pitch * (double)v->sound.sample_rate / (double)m->rate;
}

static void finish(nhal_audio_mixer* m, uint32_t i) {
    voice* v = &m->voices[i];
    v->active = false;
    nhal_atomic_store(&m->slot[i], v->gen << 1);
}

static void apply_commands(nhal_audio_mixer* m) {
    uint32_t head = nhal_atomic_load(&m->head);
    const uint32_t tail = nhal_atomic_load(&m->tail);
    for (; head != tail; ++head) {
        const cmd* c = &m->queue[head & (QUEUE - 1u)];
        switch (c->type) {
        case CMD_PLAY: {
            voice* v = &m->voices[c->index];
            memset(v, 0, sizeof *v);
            v->active = true;
            v->gen = c->gen;
            v->sound = c->sound;
            v->volume = c->play.volume;
            v->pan = c->play.pan;
            v->pitch = c->play.pitch;
            v->loop = c->play.loop;
            v->bus = c->play.bus;
            v->stream = c->u == 1u;
            set_step(m, v);
            compute_targets(m, v);
            memcpy(v->gain, v->target, sizeof v->gain); /* Start ohne Rampe */
            break;
        }
        case CMD_STOP:
        case CMD_SET: {
            voice* v = &m->voices[c->index];
            if (!v->active || v->gen != c->gen) break;
            if (c->type == CMD_STOP) {
                v->stopping = true; /* über einen Block ausblenden */
            } else {
                v->volume = c->v[0];
                v->pan = c->v[1];
                v->pitch = c->v[2];
                set_step(m, v);
            }
            compute_targets(m, v);
            break;
        }
        case CMD_BUS_VOLUME: m->bus[c->index].volume_target = c->v[0]; break;
        case CMD_BUS_FILTER: {
            bus* b = &m->bus[c->index];
            b->filter = (nhal_audio_filter)c->u;
            b->b0 = c->v[0];
            b->b1 = c->v[1];
            b->b2 = c->v[2];
            b->a1 = c->v[3];
            b->a2 = c->v[4];
            memset(b->z1, 0, sizeof b->z1);
            memset(b->z2, 0, sizeof b->z2);
            break;
        }
        case CMD_BUS_PARENT: m->bus[c->index].parent = c->u; break;
        case CMD_BUS_REVERB: {
            bus* b = &m->bus[c->index];
            reverb* r = m->rev_ctl[c->index]; /* vor dem Befehl geschrieben */
            const bool on = c->v[2] > 0.0f && r;
            if (on && !b->rev_on) { /* neu einschalten: ohne alten Nachhall */
                memset(r->data, 0, r->floats * sizeof(float));
                for (uint32_t ch = 0; ch < m->channels; ++ch) memset(r->ch[ch].store, 0, sizeof r->ch[ch].store);
            }
            b->rev = r;
            b->rev_on = on;
            b->feedback = c->v[0];
            b->damp = c->v[1];
            b->wet = c->v[2];
            break;
        }
        case CMD_QUEUE: {
            voice* v = &m->voices[c->index];
            if (!v->active || v->gen != c->gen || !v->stream) break;
            if (!v->sound.frames && v->qh == v->qt) { /* wartet: sofort spielen */
                v->sound.samples = c->sound.samples;
                v->sound.frames = c->sound.frames;
                v->pos = 0.0;
            } else {
                chunk* q = &v->q[v->qt++ & (STREAM_QUEUE - 1u)];
                q->samples = c->sound.samples;
                q->frames = c->sound.frames;
            }
            break;
        }
        }
    }
    nhal_atomic_store(&m->head, head);
}

/* Strom: aktueller Puffer fertig – zählen und den nächsten nehmen (falls da). */
static void stream_advance(nhal_audio_mixer* m, uint32_t i, voice* v) {
    nhal_atomic_store(&m->played[i], nhal_atomic_load(&m->played[i]) + 1u);
    if (v->qh == v->qt) {
        v->sound.samples = NULL;
        v->sound.frames = 0;
        return;
    }
    const chunk* q = &v->q[v->qh++ & (STREAM_QUEUE - 1u)];
    v->sound.samples = q->samples;
    v->sound.frames = q->frames;
}

static void mix_voice(nhal_audio_mixer* m, uint32_t i, uint32_t n) {
    voice* v = &m->voices[i];
    const uint32_t oc = m->channels, sc = v->sound.channels;
    float* dst = m->bus[v->bus].buf;
    float step_g[NHAL_AUDIO_MAX_CHANNELS];
    for (uint32_t c = 0; c < oc; ++c) step_g[c] = (v->target[c] - v->gain[c]) / (float)n;
    bool done = false;
    for (uint32_t f = 0; f < n; ++f) {
        if (v->stream) {
            while (v->sound.frames && v->pos >= (double)v->sound.frames) {
                v->pos -= (double)v->sound.frames;
                stream_advance(m, i, v);
            }
            if (!v->sound.frames) { /* nichts da: Stille, bis die App nachlegt */
                v->pos = 0.0;
                break;
            }
        } else if (v->pos >= (double)v->sound.frames) {
            if (!v->loop) {
                done = true;
                break;
            }
            while (v->pos >= (double)v->sound.frames) v->pos -= (double)v->sound.frames;
        }
        const float* src = v->sound.samples;
        const uint32_t frames = v->sound.frames;
        const uint32_t i0 = (uint32_t)v->pos;
        const float* a = src + (size_t)i0 * sc;
        const float* b = a + sc;
        if (i0 + 1u >= frames) { /* Nachbar hinter dem Ende */
            if (v->stream) b = v->qh != v->qt ? v->q[v->qh & (STREAM_QUEUE - 1u)].samples : a;
            else b = v->loop ? src : a;
        }
        const float t = (float)(v->pos - (double)i0);
        float s[NHAL_AUDIO_MAX_CHANNELS];
        for (uint32_t c = 0; c < sc; ++c) s[c] = a[c] + (b[c] - a[c]) * t;
        float* o = dst + f * oc;
        if (oc == 1) {
            float sum = 0.0f;
            for (uint32_t c = 0; c < sc; ++c) sum += s[c];
            o[0] += sum / (float)sc * v->gain[0];
        } else if (oc == 2) {
            o[0] += s[0] * v->gain[0];
            o[1] += (sc > 1 ? s[1] : s[0]) * v->gain[1];
        } else {
            for (uint32_t c = 0; c < oc; ++c) o[c] += s[c < sc ? c : sc - 1u] * v->gain[c];
        }
        for (uint32_t c = 0; c < oc; ++c) v->gain[c] += step_g[c];
        v->pos += v->step;
    }
    memcpy(v->gain, v->target, sizeof v->gain);
    if (done || v->stopping) finish(m, i);
}

static void reverb_run(const nhal_audio_mixer* m, bus* b, uint32_t n) {
    const uint32_t oc = m->channels;
    reverb* r = b->rev;
    const float fb = b->feedback, damp = b->damp, wet = b->wet;
    for (uint32_t f = 0; f < n; ++f) {
        float* x = &b->buf[f * oc];
        float in = 0.0f;
        for (uint32_t c = 0; c < oc; ++c) in += x[c];
        in *= 0.015f; /* fester Eingangspegel */
        for (uint32_t c = 0; c < oc; ++c) {
            reverb_ch* h = &r->ch[c];
            float out = 0.0f;
            for (uint32_t k = 0; k < COMBS; ++k) {
                float* cell = &h->comb[k][h->cpos[k]];
                const float y = *cell;
                float st = y * (1.0f - damp) + h->store[k] * damp;
                if (st < 1e-25f && st > -1e-25f) st = 0.0f; /* keine Denormalen */
                h->store[k] = st;
                *cell = in + st * fb;
                if (++h->cpos[k] == h->cl[k]) h->cpos[k] = 0;
                out += y;
            }
            for (uint32_t k = 0; k < ALLPASSES; ++k) {
                float* cell = &h->ap[k][h->apos[k]];
                const float y = *cell;
                *cell = out + y * 0.5f;
                out = y - out;
                if (++h->apos[k] == h->al[k]) h->apos[k] = 0;
            }
            x[c] = x[c] * (1.0f - wet) + out * wet * 3.0f;
        }
    }
}

static void process_bus(nhal_audio_mixer* m, bus* b, uint32_t n, float* into) {
    const uint32_t oc = m->channels;
    if (b->rev_on) reverb_run(m, b, n);
    if (b->filter != NHAL_AUDIO_FILTER_NONE) {
        for (uint32_t c = 0; c < oc; ++c) {
            float z1 = b->z1[c], z2 = b->z2[c];
            for (uint32_t f = 0; f < n; ++f) { /* transponierte Direktform II */
                float* x = &b->buf[f * oc + c];
                const float y = b->b0 * *x + z1;
                z1 = b->b1 * *x - b->a1 * y + z2;
                z2 = b->b2 * *x - b->a2 * y;
                *x = y;
            }
            b->z1[c] = z1;
            b->z2[c] = z2;
        }
    }
    const float step = (b->volume_target - b->volume) / (float)n;
    float g = b->volume;
    for (uint32_t f = 0; f < n; ++f, g += step) {
        for (uint32_t c = 0; c < oc; ++c) into[f * oc + c] += b->buf[f * oc + c] * g;
    }
    b->volume = b->volume_target;
}

static void mixer_render(nhal_audio_mixer* m, float* out, uint32_t frames) {
    if (!m || !out) return;
    apply_commands(m);
    const uint32_t oc = m->channels;
    while (frames) {
        const uint32_t n = frames < BLOCK ? frames : BLOCK;
        for (uint32_t b = 0; b < m->buses; ++b) memset(m->bus[b].buf, 0, (size_t)n * oc * sizeof(float));
        uint32_t active = 0;
        for (uint32_t i = 0; i < m->max_voices; ++i) {
            if (!m->voices[i].active) continue;
            mix_voice(m, i, n);
            active += m->voices[i].active;
        }
        for (uint32_t b = m->buses - 1u; b > 0; --b) process_bus(m, &m->bus[b], n, m->bus[m->bus[b].parent].buf);
        memset(out, 0, (size_t)n * oc * sizeof(float));
        process_bus(m, &m->bus[0], n, out);
        for (uint32_t k = 0; k < n * oc; ++k) out[k] = out[k] > 1.0f ? 1.0f : out[k] < -1.0f ? -1.0f : out[k];
        nhal_atomic_store(&m->active, active);
        out += n * oc;
        frames -= n;
    }
}

static uint32_t mixer_voices_active(const nhal_audio_mixer* m) {
    return m ? nhal_atomic_load(&((nhal_audio_mixer*)m)->active) : 0u;
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_audio_mixer_v1 table = {
    sizeof(nhal_audio_mixer_v1),
    mixer_create, mixer_destroy,
    mixer_play, mixer_voice_stop, mixer_voice_set, mixer_voice_playing,
    mixer_bus_set_volume, mixer_bus_set_filter, mixer_bus_set_parent,
    mixer_render, mixer_voices_active,
    mixer_stream_play, mixer_stream_queue, mixer_stream_played,
    mixer_bus_set_reverb,
};

const nhal_feature_impl nhal_impl_audio_mixer = { 1u, feature_init, feature_shutdown, &table };
