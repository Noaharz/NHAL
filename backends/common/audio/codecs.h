/*
 * Interne Schnittstelle der Decoder von audio.decode (FLAC, MP3, Vorbis).
 *
 * probe: Kopf lesen, info füllen (frames = Länge in Frames, soweit bekannt).
 * decode: höchstens capacity Frames verschachtelt nach out (−1..1); out darf
 * NULL sein, dann wird nur gezählt (written = alle Frames der Datei).
 * Eingaben gelten als nicht vertrauenswürdig: Jeder Zugriff ist begrenzt.
 */
#ifndef NHAL_AUDIO_CODECS_H
#define NHAL_AUDIO_CODECS_H

#include "nhal/features/audio/decode.h"
#include "nhal/nhal_backend.h"

/* MSB-first-Bitleser; liest hinter dem Ende Nullen und setzt over. */
typedef struct nhal_bits {
    const uint8_t* p;
    size_t size, pos; /* pos in Bits */
    bool over;
} nhal_bits;

static inline uint32_t nhal_bits_read(nhal_bits* b, unsigned n) { /* n ≤ 32 */
    if (!n) return 0;
    const size_t byte = b->pos >> 3;
    const unsigned off = (unsigned)(b->pos & 7u);
    uint64_t acc = 0;
    for (size_t i = 0; i < 5; ++i) acc = (acc << 8) | (byte + i < b->size ? b->p[byte + i] : 0u);
    if (((b->pos + n + 7u) >> 3) > b->size) b->over = true;
    b->pos += n;
    return (uint32_t)((acc >> (40u - off - n)) & (n == 32 ? 0xFFFFFFFFu : ((1u << n) - 1u)));
}

static inline int32_t nhal_bits_signed(nhal_bits* b, unsigned n) {
    if (!n) return 0;
    const uint32_t v = nhal_bits_read(b, n);
    return n == 32 ? (int32_t)v : (int32_t)(v << (32u - n)) >> (32u - n);
}

/* Anzahl Nullen bis zur nächsten Eins (die Eins wird verbraucht); höchstens limit. */
static inline uint32_t nhal_bits_unary(nhal_bits* b, uint32_t limit) {
    uint32_t n = 0;
    while (n < limit && !nhal_bits_read(b, 1)) {
        if (b->over) return n;
        ++n;
    }
    return n;
}

nhal_status nhal_flac_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info);
nhal_status nhal_flac_decode(const uint8_t* p, size_t n, const nhal_allocator* a, float* out, uint64_t capacity,
                             uint64_t* written);

nhal_status nhal_mp3_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info);
nhal_status nhal_mp3_decode(const uint8_t* p, size_t n, const nhal_allocator* a, float* out, uint64_t capacity,
                            uint64_t* written);

nhal_status nhal_vorbis_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info);
nhal_status nhal_vorbis_decode(const uint8_t* p, size_t n, const nhal_allocator* a, float* out, uint64_t capacity,
                               uint64_t* written);

#endif /* NHAL_AUDIO_CODECS_H */
