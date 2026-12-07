/*
 * audio.decode – FLAC (nativ, nicht in Ogg).
 *
 * STREAMINFO liefert Rate, Kanäle, Bit-Tiefe und Länge. Jeder Frame wird an
 * seinem Sync-Wort gefunden (nach Fehlern wird weitergesucht) und mit allen
 * Unterrahmen-Arten dekodiert: CONSTANT, VERBATIM, FIXED (Ordnung 0–4), LPC
 * (bis 32) mit Rice-Residuen (beide Methoden, Escape) und Wasted Bits; dazu
 * die Stereo-Dekorrelation links/Seite, Seite/rechts, Mitte/Seite.
 * Prüfsummen (CRC, MD5) werden nicht verglichen.
 */
#include "codecs.h"

#include <string.h>

typedef struct flac_stream {
    nhal_audio_file_info info;
    uint32_t max_block;
    size_t first_frame;
} flac_stream;

static nhal_status bad(const char* why) { return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why); }

static nhal_status parse_stream(const uint8_t* p, size_t n, flac_stream* s) {
    memset(s, 0, sizeof *s);
    s->info.container = NHAL_AUDIO_CONTAINER_FLAC;
    if (n < 8 || memcmp(p, "fLaC", 4)) return bad("Kein FLAC");
    size_t at = 4;
    bool have_info = false, last = false;
    while (!last) {
        if (at + 4 > n) return bad("FLAC-Metadaten abgeschnitten");
        last = (p[at] & 0x80u) != 0;
        const uint32_t type = p[at] & 0x7Fu;
        const size_t len = (size_t)p[at + 1] << 16 | (size_t)p[at + 2] << 8 | p[at + 3];
        at += 4;
        if (len > n - at) return bad("FLAC-Metadaten abgeschnitten");
        if (type == 0) {
            if (len < 34) return bad("STREAMINFO zu kurz");
            nhal_bits b = { p + at, len, 0, false };
            nhal_bits_read(&b, 16); /* kleinste Blockgröße */
            s->max_block = nhal_bits_read(&b, 16);
            nhal_bits_read(&b, 24);
            nhal_bits_read(&b, 24);
            s->info.sample_rate = nhal_bits_read(&b, 20);
            s->info.channels = nhal_bits_read(&b, 3) + 1u;
            s->info.bits_per_sample = nhal_bits_read(&b, 5) + 1u;
            s->info.frames = (uint64_t)nhal_bits_read(&b, 4) << 32;
            s->info.frames |= nhal_bits_read(&b, 32);
            have_info = true;
        } else if (!have_info) {
            return bad("STREAMINFO muss zuerst kommen");
        }
        at += len;
    }
    if (!have_info) return bad("STREAMINFO fehlt");
    if (!s->info.sample_rate || s->info.bits_per_sample < 4) return bad("STREAMINFO ungültig");
    if (s->max_block < 16 || s->max_block > 65535u) s->max_block = 65535u;
    s->first_frame = at;
    return nhal_status_ok();
}

nhal_status nhal_flac_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info) {
    flac_stream s;
    const nhal_status st = parse_stream(p, n, &s);
    *info = s.info;
    if (st.code != NHAL_OK) return st;
    if (!info->frames) { /* Länge unbekannt: zählen */
        void* d = NULL;
        const nhal_status c = nhal_flac_open(p, n, a, &d);
        if (c.code != NHAL_OK) return c;
        const float* pcm = NULL;
        uint64_t frames = 0;
        for (uint32_t k; (k = nhal_flac_next(d, &pcm)) != 0;) frames += k;
        nhal_flac_close(d);
        info->frames = frames;
    }
    return nhal_status_ok();
}

/* ── Unterrahmen ──────────────────────────────────────────────────────── */

static bool residual(nhal_bits* b, int32_t* x, uint32_t block, uint32_t order) {
    const uint32_t method = nhal_bits_read(b, 2);
    if (method > 1) return false;
    const unsigned pbits = method ? 5u : 4u;
    const uint32_t escape = method ? 31u : 15u;
    const uint32_t porder = nhal_bits_read(b, 4);
    const uint32_t parts = 1u << porder;
    if ((block & (parts - 1u)) || (block >> porder) < order) return false;
    uint32_t i = order;
    for (uint32_t part = 0; part < parts; ++part) {
        const uint32_t cnt = (block >> porder) - (part == 0 ? order : 0);
        const uint32_t k = nhal_bits_read(b, pbits);
        if (k == escape) {
            const uint32_t raw = nhal_bits_read(b, 5);
            for (uint32_t j = 0; j < cnt; ++j) x[i++] = nhal_bits_signed(b, raw);
        } else {
            for (uint32_t j = 0; j < cnt; ++j) {
                const uint32_t q = nhal_bits_unary(b, 1u << 24);
                const uint64_t u = ((uint64_t)q << k) | nhal_bits_read(b, k);
                x[i++] = (int32_t)(uint32_t)((u >> 1) ^ (0u - (u & 1u)));
            }
        }
        if (b->over) return false;
    }
    return true;
}

static bool subframe(nhal_bits* b, int32_t* x, uint32_t block, uint32_t bps) {
    if (nhal_bits_read(b, 1)) return false; /* Füllbit muss 0 sein */
    const uint32_t type = nhal_bits_read(b, 6);
    uint32_t wasted = 0;
    if (nhal_bits_read(b, 1)) wasted = nhal_bits_unary(b, 32) + 1u;
    if (wasted >= bps) return false;
    bps -= wasted;
    if (bps > 32) return false;
    if (type == 0) {
        const int32_t v = nhal_bits_signed(b, bps);
        for (uint32_t i = 0; i < block; ++i) x[i] = v;
    } else if (type == 1) {
        for (uint32_t i = 0; i < block; ++i) x[i] = nhal_bits_signed(b, bps);
    } else if (type >= 8 && type <= 12) {
        const uint32_t order = type - 8u;
        if (order > block) return false;
        for (uint32_t i = 0; i < order; ++i) x[i] = nhal_bits_signed(b, bps);
        if (!residual(b, x, block, order)) return false;
        for (uint32_t i = order; i < block; ++i) {
            int64_t v = x[i]; /* int64: kein Überlauf, Kürzen auf 32 Bit unten */
            switch (order) {
            case 1: v += x[i - 1]; break;
            case 2: v += 2 * (int64_t)x[i - 1] - x[i - 2]; break;
            case 3: v += 3 * (int64_t)x[i - 1] - 3 * (int64_t)x[i - 2] + x[i - 3]; break;
            case 4: v += 4 * (int64_t)x[i - 1] - 6 * (int64_t)x[i - 2] + 4 * (int64_t)x[i - 3] - x[i - 4]; break;
            default: break;
            }
            x[i] = (int32_t)(uint32_t)(uint64_t)v;
        }
    } else if (type >= 32) {
        const uint32_t order = type - 31u;
        if (order > block) return false;
        for (uint32_t i = 0; i < order; ++i) x[i] = nhal_bits_signed(b, bps);
        const uint32_t precision = nhal_bits_read(b, 4) + 1u;
        if (precision == 16) return false;
        const int32_t shift = nhal_bits_signed(b, 5);
        if (shift < 0) return false;
        int32_t coef[32];
        for (uint32_t j = 0; j < order; ++j) coef[j] = nhal_bits_signed(b, precision);
        if (!residual(b, x, block, order)) return false;
        for (uint32_t i = order; i < block; ++i) {
            int64_t sum = 0;
            for (uint32_t j = 0; j < order; ++j) sum += (int64_t)coef[j] * x[i - 1u - j];
            x[i] = (int32_t)((uint32_t)x[i] + (uint32_t)(sum >> shift)); /* kaputte Daten: Umlauf statt UB */
        }
    } else {
        return false;
    }
    if (wasted)
        for (uint32_t i = 0; i < block; ++i) x[i] = (int32_t)((uint32_t)x[i] << wasted);
    return !b->over;
}

/* ── Frames ───────────────────────────────────────────────────────────── */

static const uint32_t k_sizes[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };

/* Liest einen Frame ab pos; false = hier kein gültiger Frame. */
static bool frame(const uint8_t* p, size_t n, size_t pos, const flac_stream* s, int32_t* buf, uint32_t* block_out,
                  uint32_t* bps_out, size_t* next) {
    nhal_bits b = { p, n, pos * 8u, false };
    if (nhal_bits_read(&b, 15) != 0x7FFCu) return false;
    nhal_bits_read(&b, 1); /* feste oder variable Blockgröße */
    const uint32_t bs = nhal_bits_read(&b, 4), sr = nhal_bits_read(&b, 4);
    const uint32_t ch = nhal_bits_read(&b, 4), ss = nhal_bits_read(&b, 3);
    if (nhal_bits_read(&b, 1) || bs == 0 || sr == 15 || ch > 10 || ss == 3) return false;
    /* Frame- bzw. Samplenummer, UTF-8-artig */
    const uint32_t first = nhal_bits_read(&b, 8);
    uint32_t extra = 0;
    while (extra < 7 && (first & (0x80u >> extra))) ++extra;
    if (extra == 1 || extra == 7) return false;
    for (uint32_t i = 1; i < extra; ++i)
        if ((nhal_bits_read(&b, 8) & 0xC0u) != 0x80u) return false;
    uint32_t block;
    if (bs == 1) block = 192;
    else if (bs <= 5) block = 576u << (bs - 2u);
    else if (bs == 6) block = nhal_bits_read(&b, 8) + 1u;
    else if (bs == 7) block = nhal_bits_read(&b, 16) + 1u;
    else block = 256u << (bs - 8u);
    if (sr == 12) nhal_bits_read(&b, 8);
    else if (sr == 13 || sr == 14) nhal_bits_read(&b, 16);
    nhal_bits_read(&b, 8); /* CRC-8 */
    const uint32_t channels = ch < 8 ? ch + 1u : 2u;
    const uint32_t bps = ss ? k_sizes[ss] : s->info.bits_per_sample;
    if (channels != s->info.channels || block > s->max_block || bps < 4 || b.over) return false;
    for (uint32_t c = 0; c < channels; ++c) {
        const bool side = (ch == 8 && c == 1) || (ch == 9 && c == 0) || (ch == 10 && c == 1);
        if (!subframe(&b, buf + (size_t)c * s->max_block, block, bps + (side ? 1u : 0u))) return false;
    }
    int32_t* l = buf;
    int32_t* r = buf + s->max_block;
    for (uint32_t i = 0; i < block && ch >= 8; ++i) {
        if (ch == 8) r[i] = (int32_t)((uint32_t)l[i] - (uint32_t)r[i]); /* links, Seite */
        else if (ch == 9) l[i] = (int32_t)((uint32_t)l[i] + (uint32_t)r[i]); /* Seite, rechts */
        else {                                /* Mitte, Seite */
            const int64_t mid = (int64_t)l[i] * 2 + (r[i] & 1);
            l[i] = (int32_t)((mid + r[i]) >> 1);
            r[i] = (int32_t)((mid - r[i]) >> 1);
        }
    }
    b.pos = (b.pos + 7u) & ~(size_t)7u;
    nhal_bits_read(&b, 16); /* CRC-16 */
    if (b.over) return false;
    *block_out = block;
    *bps_out = bps;
    *next = b.pos / 8u;
    return true;
}

typedef struct flac_dec {
    const uint8_t* p;
    size_t n, pos;
    const nhal_allocator* a;
    flac_stream s;
    int32_t* buf;
    float* f;
    size_t buf_bytes, f_bytes;
    uint64_t done;
} flac_dec;

void nhal_flac_close(void* state) {
    flac_dec* d = (flac_dec*)state;
    if (!d) return;
    if (d->buf) d->a->free(d->a->user, d->buf, d->buf_bytes);
    if (d->f) d->a->free(d->a->user, d->f, d->f_bytes);
    d->a->free(d->a->user, d, sizeof *d);
}

nhal_status nhal_flac_open(const uint8_t* p, size_t n, const nhal_allocator* a, void** state) {
    *state = NULL;
    flac_stream s;
    const nhal_status st = parse_stream(p, n, &s);
    if (st.code != NHAL_OK) return st;
    flac_dec* d = (flac_dec*)a->alloc(a->user, sizeof *d, _Alignof(flac_dec));
    if (!d) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für FLAC");
    memset(d, 0, sizeof *d);
    d->p = p;
    d->n = n;
    d->a = a;
    d->s = s;
    d->pos = s.first_frame;
    d->buf_bytes = (size_t)s.max_block * s.info.channels * sizeof(int32_t);
    d->f_bytes = (size_t)s.max_block * s.info.channels * sizeof(float);
    d->buf = (int32_t*)a->alloc(a->user, d->buf_bytes, _Alignof(int32_t));
    d->f = (float*)a->alloc(a->user, d->f_bytes, _Alignof(float));
    if (!d->buf || !d->f) {
        nhal_flac_close(d);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für FLAC");
    }
    *state = d;
    return nhal_status_ok();
}

uint32_t nhal_flac_next(void* state, const float** pcm) {
    flac_dec* d = (flac_dec*)state;
    const uint64_t total = d->s.info.frames;
    const uint32_t nch = d->s.info.channels;
    while (d->pos + 2 <= d->n && (!total || d->done < total)) {
        const uint8_t* p = d->p;
        if (p[d->pos] != 0xFF || (p[d->pos + 1] & 0xFEu) != 0xF8u) {
            ++d->pos;
            continue;
        }
        uint32_t block = 0, bps = 0;
        size_t next = 0;
        if (!frame(p, d->n, d->pos, &d->s, d->buf, &block, &bps, &next)) {
            ++d->pos; /* falsches Sync-Wort oder kaputter Frame: weitersuchen */
            continue;
        }
        uint64_t take = block;
        if (total && d->done + take > total) take = total - d->done;
        const float scale = 1.0f / (float)((uint64_t)1 << (bps - 1u));
        float* o = d->f;
        for (uint64_t i = 0; i < take; ++i)
            for (uint32_t c = 0; c < nch; ++c) *o++ = (float)d->buf[(size_t)c * d->s.max_block + i] * scale;
        d->done += take;
        d->pos = next;
        if (take) {
            *pcm = d->f;
            return (uint32_t)take;
        }
    }
    return 0;
}
