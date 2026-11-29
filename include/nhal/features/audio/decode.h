/*
 * audio.decode, Version 1: Audiodateien im Speicher zu float-PCM.
 *
 * Ohne Allokation: probe() liest den Kopf und sagt, wie viel Platz nötig ist;
 * decode() schreibt in den Puffer der App (verschachtelt, −1..1), passend für
 * nhal_audio_sound von audio.mixer.
 *
 * Formate: WAV (RIFF/WAVE) mit PCM 8/16/24/32 Bit, float 32/64 Bit und
 * WAVE_FORMAT_EXTENSIBLE. Andere Formate (z. B. Ogg Vorbis, MP3) liefern
 * NHAL_ERR_UNSUPPORTED mit dem erkannten Namen – es gibt keinen stillen Ersatz.
 * Kaputte Dateien liefern NHAL_ERR_INVALID_ARGUMENT mit Grund.
 */
#ifndef NHAL_FEATURES_AUDIO_DECODE_H
#define NHAL_FEATURES_AUDIO_DECODE_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nhal_audio_container {
    NHAL_AUDIO_CONTAINER_UNKNOWN = 0,
    NHAL_AUDIO_CONTAINER_WAV,
    NHAL_AUDIO_CONTAINER_OGG, /* erkannt, nicht dekodiert */
    NHAL_AUDIO_CONTAINER_MP3, /* erkannt, nicht dekodiert */
    NHAL_AUDIO_CONTAINER_FLAC /* erkannt, nicht dekodiert */
} nhal_audio_container;

typedef struct nhal_audio_file_info {
    nhal_audio_container container;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits_per_sample; /* in der Datei */
    bool is_float;            /* in der Datei */
    uint64_t frames;
} nhal_audio_file_info;

typedef struct nhal_audio_decode_v1 {
    uint32_t struct_size;
    nhal_status (*probe)(const void* data, size_t size, nhal_audio_file_info* out);
    /* capacity_frames: Platz in out (Frames, nicht Samples); schreibt höchstens so viele. */
    nhal_status (*decode)(const void* data, size_t size, float* out, uint64_t capacity_frames,
                          nhal_audio_file_info* info, uint64_t* frames_written);
} nhal_audio_decode_v1;

static inline const nhal_audio_decode_v1* nhal_get_audio_decode_v1(const nhal_context* ctx) {
    return (const nhal_audio_decode_v1*)nhal_get(ctx, NHAL_FEATURE_AUDIO_DECODE, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_AUDIO_DECODE_H */
