/*
 * audio.decode – MP3 (MPEG-1, MPEG-2 und MPEG-2.5 Layer III).
 *
 * Ablauf je Frame nach ISO/IEC 11172-3 bzw. 13818-3: Kopf, Seiteninformation,
 * Bit-Reservoir, Skalenfaktoren (inkl. scfsi und der MPEG-2-Partitionen),
 * Huffman (Paare mit linbits, Vierer-Gruppen), Requantisierung, Stereo
 * (Mitte/Seite, Intensität), Umsortieren kurzer Blöcke, Alias-Reduktion,
 * IMDCT (36 bzw. 3 × 12) mit Überlappung, Frequenzumkehr und die
 * Synthese-Filterbank mit 32 Teilbändern.
 *
 * Gapless: Ein Xing/Info-Frame wird nicht ausgegeben; mit LAME-Kennung werden
 * Encoder-Verzögerung (+ 529 Samples Decoder-Verzögerung) und Auffüllung
 * abgeschnitten. Layer I/II und freies Bitraten-Format: NHAL_ERR_UNSUPPORTED.
 * Kein libm: Tabellen (cos, x^(4/3), …) werden pro Aufruf berechnet.
 */
#include "codecs.h"
#include "mp3_tables.h"

#include <string.h>

#define MP3_PI 3.14159265358979323846

/* ── Mathematik ohne libm ─────────────────────────────────────────────── */

static double m_cos(double x) {
    const double two_pi = 2.0 * MP3_PI;
    x -= two_pi * (double)(long long)(x / two_pi);
    if (x > MP3_PI) x -= two_pi;
    if (x < -MP3_PI) x += two_pi;
    const double x2 = x * x;
    double term = 1.0, sum = 1.0;
    for (int n = 1; n < 22; ++n) {
        term *= -x2 / (double)((2 * n - 1) * (2 * n));
        sum += term;
    }
    return sum;
}
static double m_sin(double x) { return m_cos(x - MP3_PI / 2.0); }
static double m_sqrt(double x) {
    if (x <= 0.0) return 0.0;
    double r = x > 1.0 ? x : 1.0;
    for (int i = 0; i < 60; ++i) r = 0.5 * (r + x / r);
    return r;
}
/* Kubikwurzel von x > 0 per Newton ab dem Startwert guess (≥ dem Ergebnis nicht nötig). */
static double m_cbrt(double x, double guess) {
    double r = guess > 0.0 ? guess : 1.0;
    for (int i = 0; i < 100; ++i) {
        const double next = r - (r * r * r - x) / (3.0 * r * r);
        const double d = next - r;
        r = next;
        if (d < 1e-15 * r && d > -1e-15 * r) break;
    }
    return r;
}
/* 2^(g/4) als float; sehr kleine Werte werden 0. */
static float pow2q(int g) {
    static const float root[4] = { 1.0f, 1.18920711500272f, 1.41421356237310f, 1.68179283050743f };
    int q = g >= 0 ? g / 4 : -((-g + 3) / 4);
    const int r = g - 4 * q;
    if (q < -126) return 0.0f;
    if (q > 127) q = 127;
    const uint32_t bits = (uint32_t)(q + 127) << 23;
    float p;
    memcpy(&p, &bits, sizeof p);
    return p * root[r];
}

/* ── Tabellen ─────────────────────────────────────────────────────────── */

static const uint16_t k_bitrate[2][15] = {
    { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 }, /* MPEG-1 */
    { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },     /* MPEG-2/2.5 */
};
static const uint16_t k_rate[3] = { 44100, 48000, 32000 };

/* Bandgrenzen; Index: Version (0 = MPEG-1, 1 = MPEG-2, 2 = MPEG-2.5) · 3 + Raten-Index */
static const uint16_t k_long[9][23] = {
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576 },
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576 },
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194, 240, 296, 364, 448, 550, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 114, 136, 162, 194, 232, 278, 332, 394, 464, 540, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 12, 24, 36, 48, 60, 72, 88, 108, 132, 160, 192, 232, 280, 336, 400, 476, 566, 568, 570, 572, 574, 576 },
};
static const uint16_t k_short[9][14] = {
    { 0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192 },
    { 0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192 },
    { 0, 4, 8, 12, 16, 22, 30, 42, 58, 78, 104, 138, 180, 192 },
    { 0, 4, 8, 12, 18, 24, 32, 42, 56, 74, 100, 132, 174, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 136, 180, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
    { 0, 8, 16, 24, 36, 52, 72, 96, 124, 160, 162, 164, 166, 192 },
};
static const uint8_t k_pretab[22] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0 };
static const uint8_t k_slen[16][2] = { { 0, 0 }, { 0, 1 }, { 0, 2 }, { 0, 3 }, { 3, 0 }, { 1, 1 }, { 1, 2 }, { 1, 3 },
                                       { 2, 1 }, { 2, 2 }, { 2, 3 }, { 3, 1 }, { 3, 2 }, { 3, 3 }, { 4, 2 }, { 4, 3 } };
/* MPEG-2: Anzahl Skalenfaktoren je Partition [Tabelle][lang/kurz/gemischt][4] */
static const uint8_t k_nr_sfb[6][3][4] = {
    { { 6, 5, 5, 5 }, { 9, 9, 9, 9 }, { 6, 9, 9, 9 } },     { { 6, 5, 7, 3 }, { 9, 9, 12, 6 }, { 6, 9, 12, 6 } },
    { { 11, 10, 0, 0 }, { 18, 18, 0, 0 }, { 15, 18, 0, 0 } }, { { 7, 7, 7, 0 }, { 12, 12, 12, 0 }, { 6, 15, 12, 0 } },
    { { 6, 6, 6, 3 }, { 12, 9, 9, 6 }, { 6, 12, 9, 6 } },   { { 8, 8, 5, 0 }, { 15, 12, 9, 0 }, { 6, 18, 9, 0 } },
};

/* ── Zustand ──────────────────────────────────────────────────────────── */

#define MAX_NODES 1600
#define RES_SIZE 4096

typedef struct mp3_header {
    int version, sr_index, rate, channels, mode, mode_ext, protection;
    int frame_bytes, samples, side_bytes;
} mp3_header;

typedef struct granule {
    uint32_t part23, big_values, global_gain, sfc, block_type, mixed, switched;
    uint32_t table[3], subgain[3], region0, region1, preflag, sf_scale, count1_table;
} granule;

typedef struct mp3_state {
    float pow43[8207];
    float c36[36][18], c12[12][6], win[4][36], win12[12];
    float nmat[64][32], dwin[512];
    float cs[8], ca[8], is_ratio[7][2];
    int16_t node[MAX_NODES][2];
    int nodes;
    int root[34]; /* 0–31 Paare, 32/33 count1 A/B */
    float overlap[2][32][18];
    float v[2][1024];
    float xr[2][576];
    int nonzero[2];
    uint8_t sf[2][40];       /* Skalenfaktoren des aktuellen Granulats je Kanal */
    uint8_t sf_prev[2][40];  /* MPEG-1: Granulat 0 für scfsi */
    uint8_t sf_max[40];      /* MPEG-2 Intensität: unzulässiger Wert je Eintrag (rechter Kanal) */
    uint8_t res[RES_SIZE];
    size_t res_len;
} mp3_state;

/* Breiten in Bitstrom-Reihenfolge: zuerst lange Bänder, dann je kurzes Band drei Fenster. */
typedef struct band_list {
    uint16_t width[40];
    uint8_t is_short[40], window[40], band[40];
    int count, n_long, first_short;
} band_list;

static bool parse_header(const uint8_t* h, mp3_header* o) {
    if (h[0] != 0xFF || (h[1] & 0xE0u) != 0xE0u) return false;
    const int ver = (h[1] >> 3) & 3, layer = (h[1] >> 1) & 3;
    const int br = h[2] >> 4, sr = (h[2] >> 2) & 3;
    if (ver == 1 || layer != 1 || br == 0 || br == 15 || sr == 3) return false;
    o->version = ver == 3 ? 0 : ver == 2 ? 1 : 2;
    o->sr_index = sr;
    o->rate = k_rate[sr] >> o->version;
    o->protection = !(h[1] & 1u);
    o->mode = h[3] >> 6;
    o->mode_ext = (h[3] >> 4) & 3;
    o->channels = o->mode == 3 ? 1 : 2;
    const int kbps = k_bitrate[o->version ? 1 : 0][br];
    o->samples = o->version ? 576 : 1152;
    o->frame_bytes = (o->version ? 72 : 144) * kbps * 1000 / o->rate + ((h[2] >> 1) & 1);
    o->side_bytes = o->version ? (o->channels == 1 ? 9 : 17) : (o->channels == 1 ? 17 : 32);
    return o->frame_bytes > 4 + o->side_bytes;
}

/* Andere Layer erkennen, um sie mit Grund abzulehnen. */
static bool other_layer(const uint8_t* h) {
    return h[0] == 0xFF && (h[1] & 0xE0u) == 0xE0u && ((h[1] >> 1) & 3) > 1 && ((h[1] >> 3) & 3) != 1;
}

static size_t skip_id3(const uint8_t* p, size_t n) {
    if (n >= 10 && !memcmp(p, "ID3", 3)) {
        const size_t len = ((size_t)(p[6] & 0x7F) << 21) | ((size_t)(p[7] & 0x7F) << 14) | ((size_t)(p[8] & 0x7F) << 7) |
                           (p[9] & 0x7F);
        return 10u + len + ((p[5] & 0x10u) ? 10u : 0u);
    }
    return 0;
}

/* Nächster gültiger Frame ab at (mit Prüfung des Folge-Frames gegen Fehltreffer). */
static size_t find_frame(const uint8_t* p, size_t n, size_t at, mp3_header* h) {
    for (; at + 4 <= n; ++at) {
        if (!parse_header(p + at, h)) continue;
        const size_t next = at + (size_t)h->frame_bytes;
        mp3_header h2;
        if (next + 4 <= n) {
            if (!parse_header(p + next, &h2) || h2.version != h->version || h2.sr_index != h->sr_index) continue;
        } else if (next > n) {
            continue; /* abgeschnittener letzter Frame */
        }
        return at;
    }
    return (size_t)-1;
}

typedef struct mp3_info {
    mp3_header first;
    size_t start;       /* erster Audio-Frame */
    uint64_t frames;    /* Samples je Kanal nach Abschneiden */
    uint32_t skip;      /* am Anfang zu verwerfen */
} mp3_info;

static nhal_status scan(const uint8_t* p, size_t n, mp3_info* in) {
    memset(in, 0, sizeof *in);
    size_t at = find_frame(p, n, skip_id3(p, n), &in->first);
    if (at == (size_t)-1) {
        for (size_t i = 0; i + 4 <= n && i < 65536; ++i)
            if (other_layer(p + i)) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "MPEG Layer I/II – nur Layer III wird dekodiert");
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kein MP3-Frame gefunden");
    }
    in->start = at;
    /* Xing/Info mit LAME-Kennung? */
    const mp3_header* h = &in->first;
    const size_t x = at + 4u + (h->protection ? 2u : 0u) + (size_t)h->side_bytes;
    uint64_t xing_frames = 0;
    bool xing = false;
    uint32_t delay = 0, padding = 0;
    if (x + 8 <= n && (!memcmp(p + x, "Xing", 4) || !memcmp(p + x, "Info", 4))) {
        xing = true;
        const uint32_t flags = (uint32_t)p[x + 4] << 24 | (uint32_t)p[x + 5] << 16 | (uint32_t)p[x + 6] << 8 | p[x + 7];
        size_t q = x + 8;
        if ((flags & 1u) && q + 4 <= n) {
            xing_frames = (uint32_t)p[q] << 24 | (uint32_t)p[q + 1] << 16 | (uint32_t)p[q + 2] << 8 | p[q + 3];
            q += 4;
        }
        if (flags & 2u) q += 4;
        if (flags & 4u) q += 100;
        if (flags & 8u) q += 4;
        /* LAME-Kennung; ffmpeg schreibt sie mit eigenem Kürzel (Lavc/Lavf) */
        if (q + 24 <= n && (!memcmp(p + q, "LAME", 4) || !memcmp(p + q, "Lavc", 4) || !memcmp(p + q, "Lavf", 4) ||
                            !memcmp(p + q, "L3.9", 4))) {
            delay = ((uint32_t)p[q + 21] << 4) | (p[q + 22] >> 4);
            padding = ((uint32_t)(p[q + 22] & 0x0F) << 8) | p[q + 23];
        }
        in->start = at + (size_t)h->frame_bytes;
    }
    uint64_t count = 0;
    if (xing && xing_frames) {
        count = xing_frames;
    } else {
        mp3_header f;
        for (size_t pos = in->start; (pos = find_frame(p, n, pos, &f)) != (size_t)-1; pos += (size_t)f.frame_bytes) ++count;
    }
    uint64_t total = count * (uint64_t)h->samples;
    if (delay || padding) {
        in->skip = delay + 529u;
        const uint64_t cut = (uint64_t)delay + padding;
        total = total > cut ? total - cut : 0;
    }
    in->frames = total;
    return nhal_status_ok();
}

nhal_status nhal_mp3_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info) {
    (void)a;
    memset(info, 0, sizeof *info);
    info->container = NHAL_AUDIO_CONTAINER_MP3;
    mp3_info in;
    const nhal_status s = scan(p, n, &in);
    if (s.code != NHAL_OK) return s;
    info->sample_rate = (uint32_t)in.first.rate;
    info->channels = (uint32_t)in.first.channels;
    info->bits_per_sample = 16;
    info->frames = in.frames;
    return nhal_status_ok();
}

/* ── Aufbau der Tabellen ──────────────────────────────────────────────── */

static int new_node(mp3_state* s) {
    if (s->nodes >= MAX_NODES) return 0;
    s->node[s->nodes][0] = s->node[s->nodes][1] = 0;
    return s->nodes++;
}

static int build_tree(mp3_state* s, const mp3_code* codes, int count) {
    const int root = new_node(s);
    for (int i = 0; i < count && root; ++i) {
        int n = root;
        for (int b = codes[i].len - 1; b >= 0; --b) {
            const int bit = (int)((codes[i].code >> b) & 1u);
            if (b == 0) {
                s->node[n][bit] = (int16_t)(-1 - (int)codes[i].value);
            } else {
                if (s->node[n][bit] <= 0) {
                    const int c = new_node(s);
                    if (!c) return 0;
                    s->node[n][bit] = (int16_t)c;
                }
                n = s->node[n][bit];
            }
        }
    }
    return root;
}

static void init_state(mp3_state* s) {
    memset(s, 0, sizeof *s);
    double root = 1.0; /* cbrt(i) liegt nahe cbrt(i − 1): wenige Newton-Schritte */
    for (int i = 1; i < 8207; ++i) {
        root = m_cbrt((double)i, root);
        s->pow43[i] = (float)((double)i * root);
    }
    for (int i = 0; i < 36; ++i)
        for (int k = 0; k < 18; ++k) s->c36[i][k] = (float)m_cos(MP3_PI / 72.0 * (2 * i + 1 + 18) * (2 * k + 1));
    for (int i = 0; i < 12; ++i)
        for (int k = 0; k < 6; ++k) s->c12[i][k] = (float)m_cos(MP3_PI / 24.0 * (2 * i + 1 + 6) * (2 * k + 1));
    for (int i = 0; i < 36; ++i) {
        const float l = (float)m_sin(MP3_PI / 36.0 * (i + 0.5));
        s->win[0][i] = l;
        s->win[1][i] = i < 18 ? l : i < 24 ? 1.0f : i < 30 ? (float)m_sin(MP3_PI / 12.0 * (i - 18 + 0.5)) : 0.0f;
        s->win[3][i] = i < 6 ? 0.0f : i < 12 ? (float)m_sin(MP3_PI / 12.0 * (i - 6 + 0.5)) : i < 18 ? 1.0f : l;
    }
    for (int i = 0; i < 12; ++i) s->win12[i] = (float)m_sin(MP3_PI / 12.0 * (i + 0.5));
    for (int i = 0; i < 64; ++i)
        for (int k = 0; k < 32; ++k) s->nmat[i][k] = (float)m_cos((16.0 + i) * (2.0 * k + 1.0) * MP3_PI / 64.0);
    for (int i = 0; i < 512; ++i) s->dwin[i] = (float)mp3_window[i] / 65536.0f;
    static const double ci[8] = { -0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037 };
    for (int i = 0; i < 8; ++i) {
        const double d = m_sqrt(1.0 + ci[i] * ci[i]);
        s->cs[i] = (float)(1.0 / d);
        s->ca[i] = (float)(ci[i] / d);
    }
    for (int i = 0; i < 7; ++i) { /* MPEG-1 Intensität: tan(i·π/12) */
        const double t = m_sin(i * MP3_PI / 12.0) / m_cos(i * MP3_PI / 12.0);
        s->is_ratio[i][0] = i == 6 ? 1.0f : (float)(t / (1.0 + t));
        s->is_ratio[i][1] = i == 6 ? 0.0f : (float)(1.0 / (1.0 + t));
    }
    s->nodes = 1; /* 0 = kein Kind */
    for (int t = 0; t < 32; ++t) {
        s->root[t] = 0;
        if (!mp3_pair_tables[t].count) continue;
        for (int u = 0; u < t; ++u) /* Tabellen 16–23 und 24–31 teilen sich die Codes */
            if (mp3_pair_tables[u].count && mp3_pair_tables[u].first == mp3_pair_tables[t].first) s->root[t] = s->root[u];
        if (!s->root[t])
            s->root[t] = build_tree(s, mp3_pairs + mp3_pair_tables[t].first, mp3_pair_tables[t].count);
    }
    s->root[32] = build_tree(s, mp3_count1_a, 16);
    s->root[33] = build_tree(s, mp3_count1_b, 16);
}

static int huff(const mp3_state* s, nhal_bits* b, int root) {
    int n = root;
    for (int i = 0; i < 24 && n > 0; ++i) {
        const int c = s->node[n][nhal_bits_read(b, 1)];
        if (c < 0) return -1 - c;
        n = c;
    }
    return 0; /* ungültig: als 0 werten */
}

/* ── Granulat ─────────────────────────────────────────────────────────── */

static void make_bands(const mp3_header* h, const granule* g, band_list* bl) {
    const int t = h->version * 3 + h->sr_index;
    memset(bl, 0, sizeof *bl);
    const bool short_blocks = g->switched && g->block_type == 2;
    int n_long = 22, first_short = 13;
    if (short_blocks) {
        n_long = g->mixed ? (h->version ? 6 : 8) : 0;
        first_short = g->mixed ? 3 : 0;
    }
    for (int b = 0; b < n_long; ++b) {
        bl->width[bl->count] = (uint16_t)(k_long[t][b + 1] - k_long[t][b]);
        bl->band[bl->count] = (uint8_t)b;
        bl->window[bl->count] = 0;
        ++bl->count;
    }
    bl->n_long = bl->count;
    bl->first_short = first_short;
    if (short_blocks) {
        for (int b = first_short; b < 13; ++b)
            for (int w = 0; w < 3; ++w) {
                bl->width[bl->count] = (uint16_t)(k_short[t][b + 1] - k_short[t][b]);
                bl->is_short[bl->count] = 1;
                bl->window[bl->count] = (uint8_t)w;
                bl->band[bl->count] = (uint8_t)b;
                ++bl->count;
            }
    }
}

static void read_scalefactors(mp3_state* s, nhal_bits* b, const mp3_header* h, const granule* g, const band_list* bl,
                              int gr, int ch, const uint8_t* scfsi) {
    uint8_t* sf = s->sf[ch];
    memset(sf, 0, 40);
    if (h->version == 0) {
        const int s1 = k_slen[g->sfc][0], s2 = k_slen[g->sfc][1];
        if (g->switched && g->block_type == 2) {
            /* bis Band 5 (bzw. gemischt: 8 lange + kurze 3–5) mit slen1, danach slen2 */
            for (int e = 0; e < bl->count; ++e) {
                const bool last = bl->is_short[e] && bl->band[e] == 12;
                if (last) continue;
                const bool first = !bl->is_short[e] || bl->band[e] < 6;
                sf[e] = (uint8_t)nhal_bits_read(b, (unsigned)(first ? s1 : s2));
            }
        } else {
            static const int groups[5] = { 0, 6, 11, 16, 21 };
            for (int grp = 0; grp < 4; ++grp) {
                const int len = grp < 2 ? s1 : s2;
                for (int e = groups[grp]; e < groups[grp + 1]; ++e)
                    sf[e] = (gr == 1 && scfsi[grp]) ? s->sf_prev[ch][e] : (uint8_t)nhal_bits_read(b, (unsigned)len);
            }
        }
        if (gr == 0) memcpy(s->sf_prev[ch], sf, 40);
        return;
    }
    /* MPEG-2: Partitionen */
    unsigned slen[4] = { 0, 0, 0, 0 };
    int tbl;
    uint32_t sfc = g->sfc;
    const bool intensity_right = ch == 1 && (h->mode_ext & 1);
    if (!intensity_right) {
        if (sfc < 400) {
            slen[0] = (sfc >> 4) / 5, slen[1] = (sfc >> 4) % 5, slen[2] = (sfc & 15) >> 2, slen[3] = sfc & 3;
            tbl = 0;
        } else if (sfc < 500) {
            sfc -= 400;
            slen[0] = (sfc >> 2) / 5, slen[1] = (sfc >> 2) % 5, slen[2] = sfc & 3;
            tbl = 1;
        } else {
            sfc -= 500;
            slen[0] = sfc / 3, slen[1] = sfc % 3;
            tbl = 2;
        }
    } else {
        sfc >>= 1;
        if (sfc < 180) {
            slen[0] = sfc / 36, slen[1] = (sfc % 36) / 6, slen[2] = (sfc % 36) % 6;
            tbl = 3;
        } else if (sfc < 244) {
            sfc -= 180;
            slen[0] = (sfc & 63) >> 4, slen[1] = (sfc & 15) >> 2, slen[2] = sfc & 3;
            tbl = 4;
        } else {
            sfc -= 244;
            slen[0] = sfc / 3, slen[1] = sfc % 3;
            tbl = 5;
        }
    }
    const int kind = (g->switched && g->block_type == 2) ? (g->mixed ? 2 : 1) : 0;
    int e = 0;
    for (int part = 0; part < 4; ++part)
        for (int i = 0; i < k_nr_sfb[tbl][kind][part] && e < 40; ++i, ++e) {
            sf[e] = (uint8_t)nhal_bits_read(b, slen[part]);
            if (intensity_right) s->sf_max[e] = (uint8_t)((1u << slen[part]) - 1u);
        }
    for (; e < 40 && intensity_right; ++e) s->sf_max[e] = 0;
}

static void read_huffman(mp3_state* s, nhal_bits* b, const granule* g, const band_list* bl, size_t end, int ch) {
    float* xr = s->xr[ch];
    memset(xr, 0, sizeof s->xr[ch]);
    int big = (int)g->big_values * 2;
    if (big > 576) big = 576;
    /* Bereichsgrenzen aus den Bandbreiten */
    int r1 = 0, r2 = 0;
    {
        const int c0 = g->switched ? (g->block_type == 2 && !g->mixed ? 8 : 7) : (int)g->region0;
        const int c1 = g->switched ? 255 : (int)g->region1;
        int sum = 0;
        for (int e = 0; e < bl->count && e <= c0; ++e) sum += bl->width[e];
        r1 = sum;
        if (!g->switched)
            for (int e = c0 + 1; e < bl->count && e <= c0 + c1 + 1; ++e) sum += bl->width[e];
        r2 = g->switched ? 576 : sum;
    }
    int i = 0, last_nz = 0;
    for (; i < big; i += 2) {
        const int region = i < r1 ? 0 : i < r2 ? 1 : 2;
        const int t = (int)g->table[region];
        int x = 0, y = 0;
        if (s->root[t]) {
            const int v = huff(s, b, s->root[t]);
            x = v >> 4;
            y = v & 15;
            const unsigned lin = mp3_pair_tables[t].linbits;
            if (x == 15 && lin) x += (int)nhal_bits_read(b, lin);
            if (x && nhal_bits_read(b, 1)) x = -x;
            if (y == 15 && lin) y += (int)nhal_bits_read(b, lin);
            if (y && nhal_bits_read(b, 1)) y = -y;
        }
        xr[i] = (float)x;
        xr[i + 1] = (float)y;
        if (x || y) last_nz = i + 2;
        if (b->over) break;
    }
    /* Vierer-Gruppen bis zum Ende von part2_3 */
    const int root = s->root[g->count1_table ? 33 : 32];
    while (i + 4 <= 576 && b->pos < end) {
        const int v = huff(s, b, root);
        int q[4];
        for (int k = 0; k < 4; ++k) {
            q[k] = (v >> (3 - k)) & 1;
            if (q[k] && nhal_bits_read(b, 1)) q[k] = -1;
        }
        if (b->pos > end) break; /* letzte Gruppe ragt hinaus: verwerfen */
        for (int k = 0; k < 4; ++k) {
            xr[i + k] = (float)q[k];
            if (q[k]) last_nz = i + k + 1;
        }
        i += 4;
    }
    s->nonzero[ch] = last_nz;
}

/* Requantisierung: Betrag^(4/3) · 2^(Verstärkung/4) je Eintrag. */
static void requantize(mp3_state* s, const granule* g, const band_list* bl, int ch) {
    float* xr = s->xr[ch];
    const uint8_t* sf = s->sf[ch];
    const int shift = 1 + (int)g->sf_scale;
    int i = 0;
    for (int e = 0; e < bl->count && i < 576; ++e) {
        int gain = (int)g->global_gain - 210;
        if (bl->is_short[e]) gain -= 8 * (int)g->subgain[bl->window[e]] + (sf[e] << shift);
        else gain -= (sf[e] + (g->preflag ? k_pretab[bl->band[e] < 22 ? bl->band[e] : 21] : 0)) << shift;
        const float scale = pow2q(gain);
        for (int k = 0; k < bl->width[e] && i < 576; ++k, ++i) {
            const float v = xr[i];
            if (v == 0.0f) continue;
            int q = (int)(v < 0 ? -v : v);
            if (q > 8206) q = 8206;
            const float m = s->pow43[q] * scale;
            xr[i] = v < 0 ? -m : m;
        }
    }
}

/* Stereo: Intensität (falls an) über dem letzten Nicht-Null-Band des rechten Kanals, sonst Mitte/Seite. */
static void stereo(mp3_state* s, const mp3_header* h, const granule* gr, const band_list* bl) {
    float* l = s->xr[0];
    float* r = s->xr[1];
    const bool ms = h->mode == 1 && (h->mode_ext & 2);
    const bool is = h->mode == 1 && (h->mode_ext & 1);
    uint8_t is_line[576];
    memset(is_line, 0, sizeof is_line);
    if (is) {
        /* je Fenster (lang = Fenster 0) das höchste Band mit Werten im rechten Kanal */
        int start = 0;
        int last_band[3] = { -1, -1, -1 };
        for (int e = 0; e < bl->count; ++e) {
            for (int k = 0; k < bl->width[e]; ++k)
                if (start + k < 576 && r[start + k] != 0.0f) last_band[bl->is_short[e] ? bl->window[e] : 0] = e;
            start += bl->width[e];
        }
        start = 0;
        const float io = (gr->sfc & 1u) ? 0.70710678f : 0.84089642f;
        for (int e = 0; e < bl->count; ++e) {
            const int w = bl->is_short[e] ? bl->window[e] : 0;
            bool above = e > last_band[w];
            if (bl->is_short[e] && last_band[0] >= 0 && !bl->is_short[last_band[0]]) above = false; /* gemischt: langer Teil belegt */
            if (above) {
                /* letztes Band ohne eigenen Skalenfaktor nimmt den des vorigen Bands */
                int src = e;
                const bool last_long = !bl->is_short[e] && bl->band[e] == 21;
                const bool last_short = bl->is_short[e] && bl->band[e] == 12;
                if (last_long) src = e - 1;
                if (last_short) src = e - 3;
                const int pos = src >= 0 ? s->sf[1][src] : 0;
                float kl = 1.0f, kr = 1.0f;
                bool legal;
                if (h->version == 0) {
                    legal = pos < 7;
                    if (legal) {
                        kl = s->is_ratio[pos][0];
                        kr = s->is_ratio[pos][1];
                    }
                } else {
                    legal = src < 0 || pos != s->sf_max[src];
                    if (legal && pos) {
                        float f = 1.0f;
                        for (int k = 0; k < (pos + 1) / 2; ++k) f *= io;
                        if (pos & 1) kl = f;
                        else kr = f;
                    }
                }
                if (legal)
                    for (int k = 0; k < bl->width[e] && start + k < 576; ++k) {
                        const float m = l[start + k];
                        l[start + k] = m * kl;
                        r[start + k] = m * kr;
                        is_line[start + k] = 1;
                    }
            }
            start += bl->width[e];
        }
    }
    if (ms) {
        const float inv = 0.70710678118654752f;
        for (int i = 0; i < 576; ++i) {
            if (is_line[i]) continue;
            const float m = l[i], sd = r[i];
            l[i] = (m + sd) * inv;
            r[i] = (m - sd) * inv;
        }
    }
}

/* Kurze Blöcke: je Fenster eine Spektrumzeile pro Frequenz, Teilband = Frequenz / 6. */
static void hybrid(mp3_state* s, const granule* g, const band_list* bl, int ch, float out[18][32]) {
    float* xr = s->xr[ch];
    const bool short_blocks = g->switched && g->block_type == 2;
    float win_x[3][192];
    if (short_blocks) {
        memset(win_x, 0, sizeof win_x);
        int pos = 0, freq = 0;
        for (int e = 0; e < bl->n_long; ++e) pos += bl->width[e];
        freq = pos / 3;
        for (int e = bl->n_long; e + 2 < bl->count; e += 3) {
            const int w = bl->width[e];
            for (int win = 0; win < 3; ++win)
                for (int k = 0; k < w && freq + k < 192 && pos + win * w + k < 576; ++k)
                    win_x[win][freq + k] = xr[pos + win * w + k];
            pos += 3 * w;
            freq += w;
        }
    }
    /* Alias-Reduktion zwischen langen Teilbändern */
    const int limit = !short_blocks ? 32 : g->mixed ? 2 : 0;
    for (int sb = 1; sb < limit; ++sb)
        for (int i = 0; i < 8; ++i) {
            const float a = xr[18 * sb - 1 - i], b = xr[18 * sb + i];
            xr[18 * sb - 1 - i] = a * s->cs[i] - b * s->ca[i];
            xr[18 * sb + i] = b * s->cs[i] + a * s->ca[i];
        }
    for (int sb = 0; sb < 32; ++sb) {
        float raw[36];
        const bool is_short = short_blocks && (!g->mixed || sb >= 2);
        bool zero = true;
        for (int k = 0; k < 18 && zero; ++k) zero = xr[18 * sb + k] == 0.0f;
        if (zero && is_short)
            for (int win = 0; win < 3 && zero; ++win)
                for (int k = 0; k < 6 && zero; ++k) zero = win_x[win][sb * 6 + k] == 0.0f;
        if (zero) {
            memset(raw, 0, sizeof raw);
        } else if (!is_short) {
            const int bt = (g->switched && !(g->block_type == 2)) ? (int)g->block_type : 0;
            const float* in = xr + 18 * sb;
            for (int i = 0; i < 36; ++i) {
                float acc = 0.0f;
                for (int k = 0; k < 18; ++k) acc += in[k] * s->c36[i][k];
                raw[i] = acc * s->win[bt][i];
            }
        } else {
            memset(raw, 0, sizeof raw);
            for (int win = 0; win < 3; ++win) {
                const float* in = &win_x[win][sb * 6];
                for (int i = 0; i < 12; ++i) {
                    float acc = 0.0f;
                    for (int k = 0; k < 6; ++k) acc += in[k] * s->c12[i][k];
                    raw[6 + 6 * win + i] += acc * s->win12[i];
                }
            }
        }
        for (int t = 0; t < 18; ++t) {
            float v = raw[t] + s->overlap[ch][sb][t];
            s->overlap[ch][sb][t] = raw[18 + t];
            if ((sb & 1) && (t & 1)) v = -v; /* Frequenzumkehr */
            out[t][sb] = v;
        }
    }
}

/* Synthese-Filterbank: 32 Teilbänder → 32 Samples. */
static void synth(mp3_state* s, int ch, const float* in, float* pcm) {
    float* v = s->v[ch];
    memmove(v + 64, v, sizeof(float) * 960);
    /* Symmetrien der Matrix: V[32 − i] = −V[i], V[96 − i] = V[i], V[16] = 0 → 32 Zeilen statt 64 */
    for (int i = 0; i < 16; ++i) {
        float acc = 0.0f;
        for (int k = 0; k < 32; ++k) acc += s->nmat[i][k] * in[k];
        v[i] = acc;
        v[32 - i] = -acc;
    }
    v[16] = 0.0f;
    for (int i = 33; i <= 48; ++i) {
        float acc = 0.0f;
        for (int k = 0; k < 32; ++k) acc += s->nmat[i][k] * in[k];
        v[i] = acc;
        if (i != 48) v[96 - i] = acc;
    }
    for (int j = 0; j < 32; ++j) {
        float o = 0.0f;
        for (int i = 0; i < 8; ++i) {
            o += v[i * 128 + j] * s->dwin[i * 64 + j];
            o += v[i * 128 + 96 + j] * s->dwin[i * 64 + 32 + j];
        }
        pcm[j] = o;
    }
}

/* Ein Frame → samples × Kanäle in pcm (verschachtelt). false = übersprungen (Stille). */
static bool decode_frame(mp3_state* s, const uint8_t* f, const mp3_header* h, float* pcm) {
    const int nch = h->channels;
    const size_t side_at = 4u + (h->protection ? 2u : 0u);
    nhal_bits b = { f + side_at, (size_t)h->side_bytes, 0, false };
    const bool v1 = h->version == 0;
    const uint32_t main_begin = nhal_bits_read(&b, v1 ? 9 : 8);
    nhal_bits_read(&b, v1 ? (nch == 1 ? 5 : 3) : (nch == 1 ? 1 : 2));
    uint8_t scfsi[2][4] = { { 0 } };
    if (v1)
        for (int ch = 0; ch < nch; ++ch)
            for (int k = 0; k < 4; ++k) scfsi[ch][k] = (uint8_t)nhal_bits_read(&b, 1);
    const int ngr = v1 ? 2 : 1;
    granule gr[2][2];
    memset(gr, 0, sizeof gr);
    for (int g = 0; g < ngr; ++g)
        for (int ch = 0; ch < nch; ++ch) {
            granule* x = &gr[g][ch];
            x->part23 = nhal_bits_read(&b, 12);
            x->big_values = nhal_bits_read(&b, 9);
            x->global_gain = nhal_bits_read(&b, 8);
            x->sfc = nhal_bits_read(&b, v1 ? 4 : 9);
            x->switched = nhal_bits_read(&b, 1);
            if (x->switched) {
                x->block_type = nhal_bits_read(&b, 2);
                x->mixed = nhal_bits_read(&b, 1);
                x->table[0] = nhal_bits_read(&b, 5);
                x->table[1] = nhal_bits_read(&b, 5);
                for (int k = 0; k < 3; ++k) x->subgain[k] = nhal_bits_read(&b, 3);
                if (x->block_type == 0) x->switched = 0; /* unzulässig: wie lang behandeln */
            } else {
                for (int k = 0; k < 3; ++k) x->table[k] = nhal_bits_read(&b, 5);
                x->region0 = nhal_bits_read(&b, 4);
                x->region1 = nhal_bits_read(&b, 3);
            }
            x->preflag = v1 ? nhal_bits_read(&b, 1) : (x->sfc >= 500 && !(ch == 1 && (h->mode_ext & 1)));
            x->sf_scale = nhal_bits_read(&b, 1);
            x->count1_table = nhal_bits_read(&b, 1);
        }
    /* Hauptdaten: Reservoir + dieser Frame */
    const size_t main_at = side_at + (size_t)h->side_bytes;
    const size_t main_len = (size_t)h->frame_bytes > main_at ? (size_t)h->frame_bytes - main_at : 0;
    uint8_t main[RES_SIZE + 2048];
    bool ok = main_begin <= s->res_len && main_len <= 2048;
    size_t have = 0;
    if (ok) {
        memcpy(main, s->res + s->res_len - main_begin, main_begin);
        memcpy(main + main_begin, f + main_at, main_len);
        have = main_begin + main_len;
    }
    /* Reservoir fortschreiben (höchstens die letzten RES_SIZE Bytes) */
    if (main_len >= RES_SIZE) {
        memcpy(s->res, f + main_at + main_len - RES_SIZE, RES_SIZE);
        s->res_len = RES_SIZE;
    } else {
        if (s->res_len + main_len > RES_SIZE) {
            const size_t drop = s->res_len + main_len - RES_SIZE;
            memmove(s->res, s->res + drop, s->res_len - drop);
            s->res_len -= drop;
        }
        memcpy(s->res + s->res_len, f + main_at, main_len);
        s->res_len += main_len;
    }
    if (!ok) {
        memset(pcm, 0, sizeof(float) * (size_t)h->samples * (size_t)nch);
        return false;
    }
    nhal_bits m = { main, have, 0, false };
    for (int g = 0; g < ngr; ++g) {
        band_list bl[2];
        for (int ch = 0; ch < nch; ++ch) {
            const granule* x = &gr[g][ch];
            make_bands(h, x, &bl[ch]);
            const size_t start = m.pos;
            read_scalefactors(s, &m, h, x, &bl[ch], g, ch, scfsi[ch]);
            const size_t end = start + x->part23;
            read_huffman(s, &m, x, &bl[ch], end, ch);
            requantize(s, x, &bl[ch], ch);
            m.pos = end;
        }
        if (nch == 2) stereo(s, h, &gr[g][1], &bl[1]);
        for (int ch = 0; ch < nch; ++ch) {
            float sub[18][32];
            hybrid(s, &gr[g][ch], &bl[ch], ch, sub);
            for (int t = 0; t < 18; ++t) {
                float o[32];
                synth(s, ch, sub[t], o);
                float* dst = pcm + ((size_t)g * 576 + (size_t)t * 32) * (size_t)nch + (size_t)ch;
                for (int j = 0; j < 32; ++j) dst[(size_t)j * (size_t)nch] = o[j];
            }
        }
    }
    return true;
}

typedef struct mp3_stream {
    const uint8_t* p;
    size_t n, pos;
    const nhal_allocator* a;
    mp3_info in;
    uint64_t skip, done;
    mp3_state s;
    float pcm[1152 * 2];
} mp3_stream;

nhal_status nhal_mp3_open(const uint8_t* p, size_t n, const nhal_allocator* a, void** state) {
    *state = NULL;
    mp3_info in;
    const nhal_status st = scan(p, n, &in);
    if (st.code != NHAL_OK) return st;
    mp3_stream* m = (mp3_stream*)a->alloc(a->user, sizeof *m, _Alignof(mp3_stream));
    if (!m) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für MP3");
    memset(m, 0, sizeof *m);
    m->p = p;
    m->n = n;
    m->a = a;
    m->in = in;
    m->pos = in.start;
    m->skip = in.skip;
    init_state(&m->s);
    *state = m;
    return nhal_status_ok();
}

uint32_t nhal_mp3_next(void* state, const float** pcm) {
    mp3_stream* m = (mp3_stream*)state;
    const int nch = m->in.first.channels;
    mp3_header h;
    while (m->done < m->in.frames && m->pos != (size_t)-1 && (m->pos = find_frame(m->p, m->n, m->pos, &h)) != (size_t)-1) {
        if (h.channels != nch || h.version != m->in.first.version || h.sr_index != m->in.first.sr_index) {
            m->pos += (size_t)h.frame_bytes; /* Wechsel mitten im Strom: auslassen */
            continue;
        }
        decode_frame(&m->s, m->p + m->pos, &h, m->pcm);
        m->pos += (size_t)h.frame_bytes;
        uint64_t from = 0;
        if (m->skip) {
            from = m->skip < (uint64_t)h.samples ? m->skip : (uint64_t)h.samples;
            m->skip -= from;
        }
        uint64_t count = (uint64_t)h.samples - from;
        if (count > m->in.frames - m->done) count = m->in.frames - m->done;
        if (!count) continue;
        float* v = m->pcm + from * (uint64_t)nch;
        for (uint64_t i = 0; i < count * (uint64_t)nch; ++i) v[i] = v[i] > 1.0f ? 1.0f : v[i] < -1.0f ? -1.0f : v[i];
        m->done += count;
        *pcm = v;
        return (uint32_t)count;
    }
    return 0;
}

void nhal_mp3_close(void* state) {
    mp3_stream* m = (mp3_stream*)state;
    if (m) m->a->free(m->a->user, m, sizeof *m);
}
