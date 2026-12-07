/*
 * audio.decode, Version 1: Audiodateien im Speicher zu float-PCM.
 *
 * probe() liest den Kopf und sagt, wie viel Platz nötig ist; decode() schreibt
 * in den Puffer der App (verschachtelt, −1..1), passend für nhal_audio_sound
 * von audio.mixer. WAV braucht keinen eigenen Speicher; FLAC, MP3 und Vorbis
 * holen sich Arbeitsspeicher über den Allokator des Kontexts und geben ihn
 * vor der Rückkehr wieder frei.
 *
 * Formate:
 *  - WAV (RIFF/WAVE) mit PCM 8/16/24/32 Bit, float 32/64 Bit und
 *    WAVE_FORMAT_EXTENSIBLE.
 *  - FLAC (bitgenau, 4–32 Bit, bis 8 Kanäle).
 *  - MP3: MPEG-1/2/2.5 Layer III, CBR und VBR. Mit Xing/LAME-Kopf werden
 *    Encoder-Verzögerung und Auffüllung entfernt (Gapless).
 *  - Ogg Vorbis (Vorbis I, Floor 1, bis 8 Kanäle in Vorbis-Reihenfolge). Die
 *    Länge kommt aus der Granule-Position der letzten Seite.
 * Nicht unterstützt (NHAL_ERR_UNSUPPORTED mit Grund, kein stiller Ersatz):
 * MPEG Layer I/II, Vorbis mit Floor 0, mehr als 8 Kanäle. Kaputte Dateien
 * liefern NHAL_ERR_INVALID_ARGUMENT mit Grund oder weniger Frames.
 *
 * Ströme (neu, hinten an die Tabelle gehängt; vorher struct_size prüfen):
 * Lange Dateien müssen nicht ganz als PCM im Speicher liegen. stream_open()
 * hält nur die (komprimierten) Bytes der App fest – sie müssen leben, bis
 * stream_close() – und stream_read() dekodiert Block für Block genau so viel,
 * wie in den Puffer passt; die Folge der Samples ist dieselbe wie bei
 * decode(). frames_written 0 heißt Ende. stream_seek() springt auf einen
 * Frame: bei WAV direkt, bei FLAC, MP3 und Vorbis vom Anfang aus dekodierend
 * (Kosten linear zur Position; für Schleifen genügt seek(0)). Den
 * Arbeitsspeicher holt stream_open(); seek() zurück holt ihn neu, und Vorbis
 * vergrößert beim Lesen den Paketpuffer, wenn ein Paket größer ist als alle
 * vorigen. Darum nicht auf dem Audio-Thread lesen, sondern vorauslesen und
 * über audio.mixer (queue_*) einspeisen. Ein Strom gehört einem Thread zur
 * Zeit.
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
    NHAL_AUDIO_CONTAINER_OGG, /* Ogg Vorbis */
    NHAL_AUDIO_CONTAINER_MP3,
    NHAL_AUDIO_CONTAINER_FLAC
} nhal_audio_container;

typedef struct nhal_audio_file_info {
    nhal_audio_container container;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits_per_sample; /* in der Datei */
    bool is_float;            /* in der Datei */
    uint64_t frames;
} nhal_audio_file_info;

typedef struct nhal_audio_stream nhal_audio_stream;

typedef struct nhal_audio_decode_v1 {
    uint32_t struct_size;
    nhal_status (*probe)(const void* data, size_t size, nhal_audio_file_info* out);
    /* capacity_frames: Platz in out (Frames, nicht Samples); schreibt höchstens so viele. */
    nhal_status (*decode)(const void* data, size_t size, float* out, uint64_t capacity_frames,
                          nhal_audio_file_info* info, uint64_t* frames_written);
    /* Ströme (neu): info darf NULL sein. */
    nhal_status (*stream_open)(const void* data, size_t size, nhal_audio_file_info* info, nhal_audio_stream** out);
    nhal_status (*stream_read)(nhal_audio_stream* stream, float* out, uint64_t capacity_frames, uint64_t* frames_written);
    nhal_status (*stream_seek)(nhal_audio_stream* stream, uint64_t frame); /* hinter dem Ende: Ende */
    uint64_t (*stream_tell)(const nhal_audio_stream* stream);             /* nächster Frame */
    void (*stream_close)(nhal_audio_stream* stream);
} nhal_audio_decode_v1;

static inline const nhal_audio_decode_v1* nhal_get_audio_decode_v1(const nhal_context* ctx) {
    return (const nhal_audio_decode_v1*)nhal_get(ctx, NHAL_FEATURE_AUDIO_DECODE, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_AUDIO_DECODE_H */
