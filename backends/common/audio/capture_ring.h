/*
 * Ringpuffer für audio.input (intern): ein Schreiber (Audio-Thread), ein Leser
 * (App), ohne Sperren. head und tail zählen Frames und laufen frei über;
 * die Größe ist eine Zweierpotenz. Voll: neue Frames gehen verloren und
 * werden gezählt.
 */
#ifndef NHAL_COMMON_AUDIO_CAPTURE_RING_H
#define NHAL_COMMON_AUDIO_CAPTURE_RING_H

#include "common/atomic.h"
#include "nhal/features/audio/input.h"
#include "nhal/nhal_backend.h"

#include <string.h>

typedef struct nhal_capture_ring {
    float* data;
    uint32_t frames, channels; /* frames: Zweierpotenz */
    nhal_atomic_u32 head;      /* schreibt nur der Audio-Thread */
    nhal_atomic_u32 tail;      /* schreibt nur der Leser */
    nhal_atomic_u32 dropped;   /* bleibt am Höchstwert stehen */
} nhal_capture_ring;

/* Prüft die Beschreibung und setzt die Standardwerte ein. */
static inline nhal_status nhal_capture_config(const nhal_audio_input_config* c, nhal_audio_input_format* f) {
    if (!c || c->struct_size < sizeof *c) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "config fehlt oder struct_size ist zu klein");
    f->sample_rate = c->sample_rate ? c->sample_rate : 48000u;
    f->channels = c->channels ? c->channels : 1u;
    if (f->sample_rate < 8000u || f->sample_rate > 192000u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "sample_rate: 8000 bis 192000");
    if (f->channels > 8u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Höchstens 8 Kanäle");
    const uint32_t want = c->buffer_frames ? c->buffer_frames : f->sample_rate;
    if (want > (1u << 23)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "buffer_frames: höchstens 8388608");
    f->buffer_frames = 1024u;
    while (f->buffer_frames < want) f->buffer_frames *= 2u;
    return nhal_status_ok();
}

static inline size_t nhal_capture_ring_bytes(const nhal_capture_ring* r) {
    return (size_t)r->frames * r->channels * sizeof(float);
}

static inline bool nhal_capture_ring_init(nhal_capture_ring* r, const nhal_allocator* a, const nhal_audio_input_format* f) {
    r->frames = f->buffer_frames;
    r->channels = f->channels;
    nhal_atomic_init(&r->head, 0);
    nhal_atomic_init(&r->tail, 0);
    nhal_atomic_init(&r->dropped, 0);
    r->data = (float*)a->alloc(a->user, nhal_capture_ring_bytes(r), 16);
    return r->data != NULL;
}

static inline void nhal_capture_ring_free(nhal_capture_ring* r, const nhal_allocator* a) {
    if (r->data) a->free(a->user, r->data, nhal_capture_ring_bytes(r));
    r->data = NULL;
}

/* Nur, solange niemand schreibt oder liest. */
static inline void nhal_capture_ring_clear(nhal_capture_ring* r) {
    nhal_atomic_store(&r->tail, nhal_atomic_load(&r->head));
    nhal_atomic_store(&r->dropped, 0);
}

/* Audio-Thread: samples = NULL schreibt Stille. */
static inline void nhal_capture_ring_push(nhal_capture_ring* r, const float* samples, uint32_t frames) {
    const uint32_t head = nhal_atomic_load(&r->head);
    const uint32_t room = r->frames - (head - nhal_atomic_load(&r->tail));
    const uint32_t n = frames < room ? frames : room;
    const uint32_t at = head & (r->frames - 1u);
    const uint32_t first = n < r->frames - at ? n : r->frames - at;
    const size_t ch = r->channels;
    if (samples) {
        memcpy(r->data + at * ch, samples, first * ch * sizeof(float));
        memcpy(r->data, samples + first * ch, (n - first) * ch * sizeof(float));
    } else {
        memset(r->data + at * ch, 0, first * ch * sizeof(float));
        memset(r->data, 0, (n - first) * ch * sizeof(float));
    }
    nhal_atomic_store(&r->head, head + n);
    if (n < frames) {
        const uint32_t d = nhal_atomic_load(&r->dropped), more = frames - n;
        nhal_atomic_store(&r->dropped, more > UINT32_MAX - d ? UINT32_MAX : d + more);
    }
}

static inline uint32_t nhal_capture_ring_available(const nhal_capture_ring* r) {
    nhal_capture_ring* m = (nhal_capture_ring*)r; /* laden ändert nichts */
    return nhal_atomic_load(&m->head) - nhal_atomic_load(&m->tail);
}

static inline uint32_t nhal_capture_ring_read(nhal_capture_ring* r, float* out, uint32_t frames) {
    if (!out) return 0;
    const uint32_t have = nhal_capture_ring_available(r);
    const uint32_t tail = nhal_atomic_load(&r->tail);
    const uint32_t n = frames < have ? frames : have;
    const uint32_t at = tail & (r->frames - 1u);
    const uint32_t first = n < r->frames - at ? n : r->frames - at;
    const size_t ch = r->channels;
    memcpy(out, r->data + at * ch, first * ch * sizeof(float));
    memcpy(out + first * ch, r->data, (n - first) * ch * sizeof(float));
    nhal_atomic_store(&r->tail, tail + n);
    return n;
}

static inline uint64_t nhal_capture_ring_dropped(const nhal_capture_ring* r) {
    return nhal_atomic_load(&((nhal_capture_ring*)r)->dropped);
}

/* Text nach out, gekürzt an einer Zeichengrenze. */
static inline void nhal_capture_text(char out[NHAL_AUDIO_DEVICE_TEXT], const char* s) {
    size_t n = s ? strlen(s) : 0;
    if (n >= NHAL_AUDIO_DEVICE_TEXT) {
        n = NHAL_AUDIO_DEVICE_TEXT - 1;
        while (n && ((unsigned char)s[n] & 0xC0u) == 0x80u) --n;
    }
    if (n) memcpy(out, s, n);
    out[n] = '\0';
}

#endif /* NHAL_COMMON_AUDIO_CAPTURE_RING_H */
