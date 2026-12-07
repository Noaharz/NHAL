/*
 * audio.decode – plattformunabhängig, reines C.
 * WAV (RIFF/WAVE): PCM 8/16/24/32 Bit, float 32/64 Bit, WAVE_FORMAT_EXTENSIBLE,
 * ohne Allokation. FLAC, MP3 und Ogg Vorbis in eigenen Dateien (codecs.h);
 * sie holen Arbeitsspeicher über den NHAL-Allokator. Ströme dekodieren
 * blockweise; decode() der komprimierten Formate läuft über denselben Weg.
 */
#include "codecs.h"

#include <string.h>

typedef struct wav {
    nhal_audio_file_info info;
    const uint8_t* data; /* Beginn der Samples */
    uint64_t bytes;      /* Länge des data-Chunks (ggf. gekürzt) */
    uint32_t block;      /* Bytes je Frame */
} wav;

static uint32_t u16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t u32(const uint8_t* p) { return u16(p) | u16(p + 2) << 16; }

static nhal_status bad(const char* why) { return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why); }

static nhal_audio_container sniff(const uint8_t* p, size_t n) {
    if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WAVE", 4)) return NHAL_AUDIO_CONTAINER_WAV;
    if (n >= 4 && !memcmp(p, "OggS", 4)) return NHAL_AUDIO_CONTAINER_OGG;
    if (n >= 4 && !memcmp(p, "fLaC", 4)) return NHAL_AUDIO_CONTAINER_FLAC;
    if (n >= 3 && !memcmp(p, "ID3", 3)) return NHAL_AUDIO_CONTAINER_MP3;
    if (n >= 2 && p[0] == 0xFF && (p[1] & 0xE0) == 0xE0) return NHAL_AUDIO_CONTAINER_MP3;
    return NHAL_AUDIO_CONTAINER_UNKNOWN;
}

static nhal_status parse(const void* data, size_t size, wav* w) {
    memset(w, 0, sizeof *w);
    if (!data || !size) return bad("Keine Daten");
    const uint8_t* p = (const uint8_t*)data;
    w->info.container = sniff(p, size);
    switch (w->info.container) {
    case NHAL_AUDIO_CONTAINER_WAV: break;
    default: return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Unbekanntes Audioformat");
    }
    bool have_fmt = false;
    uint32_t format = 0;
    size_t at = 12;
    while (at + 8 <= size) {
        const uint8_t* ch = p + at;
        const uint64_t len = u32(ch + 4);
        const uint8_t* body = ch + 8;
        const uint64_t avail = size - at - 8;
        if (!memcmp(ch, "fmt ", 4)) {
            if (len < 16 || len > avail) return bad("fmt-Chunk zu kurz");
            format = u16(body);
            w->info.channels = u16(body + 2);
            w->info.sample_rate = u32(body + 4);
            w->block = u16(body + 12);
            w->info.bits_per_sample = u16(body + 14);
            if (format == 0xFFFEu) {
                if (len < 40) return bad("WAVE_FORMAT_EXTENSIBLE ohne Unterformat");
                format = u16(body + 24); /* erste zwei Bytes der Unterformat-GUID */
            }
            have_fmt = true;
        } else if (!memcmp(ch, "data", 4)) {
            if (!have_fmt) return bad("data-Chunk vor dem fmt-Chunk");
            w->data = body;
            w->bytes = len < avail ? len : avail; /* abgeschnittene Dateien: so viel wie da ist */
            break;
        }
        at += 8u + (size_t)len + (size_t)(len & 1u); /* Chunks sind auf 2 Bytes aufgefüllt */
    }
    if (!have_fmt) return bad("fmt-Chunk fehlt");
    if (!w->data) return bad("data-Chunk fehlt");
    const uint32_t bits = w->info.bits_per_sample;
    if (format == 1u) {
        if (bits != 8 && bits != 16 && bits != 24 && bits != 32) return bad("PCM mit nicht unterstützter Bit-Tiefe");
    } else if (format == 3u) {
        if (bits != 32 && bits != 64) return bad("Float-WAV braucht 32 oder 64 Bit");
        w->info.is_float = true;
    } else {
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "WAV mit komprimiertem Format (z. B. ADPCM) – noch kein Decoder");
    }
    if (!w->info.channels || w->info.channels > 32) return bad("Kanalzahl 0 oder über 32");
    if (w->info.sample_rate < 1000u || w->info.sample_rate > 768000u) return bad("Abtastrate außerhalb 1000..768000");
    if (w->block != w->info.channels * (bits / 8u)) return bad("Blockgröße passt nicht zu Kanälen und Bit-Tiefe");
    w->info.frames = w->bytes / w->block;
    return nhal_status_ok();
}

static const nhal_allocator* g_alloc;

static nhal_status decode_probe(const void* data, size_t size, nhal_audio_file_info* out) {
    nhal_audio_file_info tmp;
    if (!out) out = &tmp;
    memset(out, 0, sizeof *out);
    if (data && size) {
        const uint8_t* p = (const uint8_t*)data;
        switch (sniff(p, size)) {
        case NHAL_AUDIO_CONTAINER_FLAC: return nhal_flac_probe(p, size, g_alloc, out);
        case NHAL_AUDIO_CONTAINER_MP3: return nhal_mp3_probe(p, size, g_alloc, out);
        case NHAL_AUDIO_CONTAINER_OGG: return nhal_vorbis_probe(p, size, g_alloc, out);
        default: break;
        }
    }
    wav w;
    const nhal_status s = parse(data, size, &w);
    if (out) *out = w.info;
    return s;
}

static float sample(const uint8_t* p, uint32_t bits, bool is_float) {
    if (is_float) {
        if (bits == 32) {
            const uint32_t v = u32(p);
            float f;
            memcpy(&f, &v, sizeof f);
            return f;
        }
        const uint64_t v = (uint64_t)u32(p) | (uint64_t)u32(p + 4) << 32;
        double d;
        memcpy(&d, &v, sizeof d);
        return (float)d;
    }
    switch (bits) {
    case 8: return ((float)p[0] - 128.0f) / 128.0f;
    case 16: return (float)(int16_t)u16(p) / 32768.0f;
    case 24: {
        int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8;
        return (float)v / 8388608.0f;
    }
    default: return (float)((double)(int32_t)u32(p) / 2147483648.0);
    }
}

/* ── Ströme ────────────────────────────────────────────────────────────── */

enum { WAV_CHUNK = 4096 }; /* Samples je WAV-Block */

struct nhal_audio_stream {
    nhal_audio_container c;
    const uint8_t* p;
    size_t n;
    nhal_audio_file_info info;
    void* codec;           /* FLAC, MP3, Vorbis */
    wav w;                 /* WAV */
    uint64_t wav_at;       /* nächster WAV-Frame */
    float wbuf[WAV_CHUNK];
    const float* blk;      /* aktueller Block */
    uint32_t blk_frames, blk_off;
    uint64_t pos;          /* nächster Frame für die App */
};

static nhal_status codec_open(nhal_audio_stream* s) {
    switch (s->c) {
    case NHAL_AUDIO_CONTAINER_FLAC: return nhal_flac_open(s->p, s->n, g_alloc, &s->codec);
    case NHAL_AUDIO_CONTAINER_MP3: return nhal_mp3_open(s->p, s->n, g_alloc, &s->codec);
    case NHAL_AUDIO_CONTAINER_OGG: return nhal_vorbis_open(s->p, s->n, g_alloc, &s->codec);
    default: s->wav_at = 0; return nhal_status_ok();
    }
}

static void codec_close(nhal_audio_stream* s) {
    switch (s->c) {
    case NHAL_AUDIO_CONTAINER_FLAC: nhal_flac_close(s->codec); break;
    case NHAL_AUDIO_CONTAINER_MP3: nhal_mp3_close(s->codec); break;
    case NHAL_AUDIO_CONTAINER_OGG: nhal_vorbis_close(s->codec); break;
    default: break;
    }
    s->codec = NULL;
}

static uint32_t codec_next(nhal_audio_stream* s, const float** pcm) {
    switch (s->c) {
    case NHAL_AUDIO_CONTAINER_FLAC: return nhal_flac_next(s->codec, pcm);
    case NHAL_AUDIO_CONTAINER_MP3: return nhal_mp3_next(s->codec, pcm);
    case NHAL_AUDIO_CONTAINER_OGG: return nhal_vorbis_next(s->codec, pcm);
    default: break;
    }
    const uint32_t ch = s->w.info.channels, bytes = s->w.info.bits_per_sample / 8u;
    uint64_t k = s->w.info.frames - s->wav_at;
    if (k > WAV_CHUNK / ch) k = WAV_CHUNK / ch;
    const uint8_t* p = s->w.data + s->wav_at * s->w.block;
    for (uint64_t i = 0; i < k * ch; ++i, p += bytes) s->wbuf[i] = sample(p, s->w.info.bits_per_sample, s->w.info.is_float);
    s->wav_at += k;
    *pcm = s->wbuf;
    return (uint32_t)k;
}

static nhal_status stream_read(nhal_audio_stream* s, float* out, uint64_t capacity, uint64_t* written) {
    if (written) *written = 0;
    if (!s || !written || (capacity && !out)) return bad("stream, out oder frames_written fehlt");
    const uint32_t ch = s->info.channels;
    uint64_t done = 0;
    while (done < capacity) {
        if (s->blk_off == s->blk_frames) {
            s->blk_off = 0;
            s->blk_frames = codec_next(s, &s->blk);
            if (!s->blk_frames) break;
        }
        uint64_t k = s->blk_frames - s->blk_off;
        if (k > capacity - done) k = capacity - done;
        memcpy(out + done * ch, s->blk + (uint64_t)s->blk_off * ch, (size_t)(k * ch) * sizeof(float));
        s->blk_off += (uint32_t)k;
        done += k;
    }
    s->pos += done;
    *written = done;
    return nhal_status_ok();
}

static nhal_status stream_seek(nhal_audio_stream* s, uint64_t frame) {
    if (!s) return bad("stream ist NULL");
    if (s->c == NHAL_AUDIO_CONTAINER_WAV) {
        s->wav_at = frame < s->w.info.frames ? frame : s->w.info.frames;
        s->pos = s->wav_at;
        s->blk_off = s->blk_frames = 0;
        return nhal_status_ok();
    }
    if (frame < s->pos) { /* zurück: neu anfangen (Arbeitsspeicher wie beim ersten Mal) */
        codec_close(s);
        const nhal_status st = codec_open(s);
        if (st.code) return st;
        s->pos = 0;
        s->blk_off = s->blk_frames = 0;
    }
    while (s->pos < frame) {
        if (s->blk_off == s->blk_frames) {
            s->blk_off = 0;
            s->blk_frames = codec_next(s, &s->blk);
            if (!s->blk_frames) break;
        }
        uint64_t k = s->blk_frames - s->blk_off;
        if (k > frame - s->pos) k = frame - s->pos;
        s->blk_off += (uint32_t)k;
        s->pos += k;
    }
    return nhal_status_ok();
}

static uint64_t stream_tell(const nhal_audio_stream* s) { return s ? s->pos : 0; }

static void stream_close(nhal_audio_stream* s) {
    if (!s) return;
    codec_close(s);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status stream_open(const void* data, size_t size, nhal_audio_file_info* info, nhal_audio_stream** out) {
    nhal_audio_file_info tmp;
    if (!info) info = &tmp;
    if (out) *out = NULL;
    if (!out) return bad("out ist NULL");
    nhal_status st = decode_probe(data, size, info);
    if (st.code) return st;
    if (!info->channels || info->channels > 32) return bad("Kanalzahl 0 oder über 32");
    nhal_audio_stream* s = (nhal_audio_stream*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_audio_stream));
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Audio-Strom");
    memset(s, 0, sizeof *s);
    s->p = (const uint8_t*)data;
    s->n = size;
    s->info = *info;
    s->c = sniff(s->p, size);
    if (s->c == NHAL_AUDIO_CONTAINER_WAV) st = parse(data, size, &s->w);
    if (!st.code) st = codec_open(s);
    if (st.code) {
        g_alloc->free(g_alloc->user, s, sizeof *s);
        return st;
    }
    *out = s;
    return nhal_status_ok();
}

static nhal_status decode_decode(const void* data, size_t size, float* out, uint64_t capacity, nhal_audio_file_info* info,
                                 uint64_t* written) {
    if (written) *written = 0;
    if (data && size) {
        const nhal_audio_container c = sniff((const uint8_t*)data, size);
        if (c == NHAL_AUDIO_CONTAINER_FLAC || c == NHAL_AUDIO_CONTAINER_MP3 || c == NHAL_AUDIO_CONTAINER_OGG) {
            nhal_audio_file_info tmp;
            if (!info) info = &tmp;
            nhal_status s = decode_probe(data, size, info);
            if (s.code != NHAL_OK) return s;
            if (!out && capacity) return bad("out ist NULL");
            if (!capacity) return s;
            nhal_audio_stream* st = NULL;
            s = stream_open(data, size, NULL, &st);
            if (s.code != NHAL_OK) return s;
            uint64_t n = 0;
            s = stream_read(st, out, capacity, &n);
            stream_close(st);
            if (written) *written = n;
            return s;
        }
    }
    wav w;
    const nhal_status s = parse(data, size, &w);
    if (info) *info = w.info;
    if (s.code) return s;
    if (!out && capacity) return bad("out ist NULL");
    const uint64_t frames = w.info.frames < capacity ? w.info.frames : capacity;
    const uint32_t bytes = w.info.bits_per_sample / 8u;
    const uint8_t* p = w.data;
    const uint64_t total = frames * w.info.channels;
    for (uint64_t i = 0; i < total; ++i, p += bytes) out[i] = sample(p, w.info.bits_per_sample, w.info.is_float);
    if (written) *written = frames;
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_audio_decode_v1 table = {
    sizeof(nhal_audio_decode_v1), decode_probe, decode_decode, stream_open, stream_read, stream_seek, stream_tell, stream_close,
};

const nhal_feature_impl nhal_impl_audio_decode = { 1u, feature_init, feature_shutdown, &table };
