/*
 * text.truetype – plattformunabhängig, ohne libm.
 *
 * Lesen: Jeder Zugriff auf die Datei läuft über rd8/rd16/rd32 mit Grenzprüfung
 * (außerhalb = 0), dadurch bleiben kaputte Schriften harmlos.
 *
 * Umrisse: 'glyf' (TrueType, quadratisch) oder 'CFF ' (OpenType mit 'OTTO',
 * Type-2-Charstrings, kubisch; auch CID-Schriften mit FDSelect/FDArray) oder
 * 'CFF2' (32-Bit-INDEX, blend/vsindex über den ItemVariationStore; Achsen aus
 * 'fvar', normalisiert mit 'avar', Breiten mit 'HVAR').
 * Kerning: 'GPOS' (Feature 'kern', PairPos Format 1 und 2, auch über
 * Extension-Lookups) hat Vorrang vor der alten 'kern'-Tabelle.
 * Shaping: 'GSUB' (Lookup-Typen 1–7, Lookup-Flags über 'GDEF'), siehe
 * tt_shape() am Ende.
 *
 * Rastern: Umrisse werden in Pixelkoordinaten umgerechnet, Kurven in Strecken
 * zerlegt. Jede Strecke trägt ihre vorzeichenbehaftete Fläche in
 * einen float-Puffer ein (je Zeile: Anteil links und rechts vom Schnittpunkt);
 * die laufende Summe über eine Zeile ergibt die Abdeckung je Pixel. Weil jeder
 * Umriss geschlossen ist, summiert sich jede Zeile zu 0.
 */
#include "nhal/features/text/truetype.h"
#include "nhal/nhal_backend.h"
#include "unicode_data.h"

#include <string.h>

#define MAX_COMPOSITE_DEPTH 8
#define MAX_GPOS_LOOKUPS 16
#define CFF_STACK 48
#define CS_STACK 513          /* Charstring-Stapel (CFF2: 513, CFF: 48 reichen darin) */
#define MAX_AXES 16
#define MAX_REGIONS 64        /* Regionen je ItemVariationData, die blend auswertet */
#define CFF_MAX_DEPTH 10      /* Subroutinen-Verschachtelung */
#define CFF_MAX_OPS 200000u   /* Schutz vor Endlosschleifen in kaputten Schriften */

struct nhal_ttf_font {
    uint8_t* data;
    size_t size;
    uint32_t glyf, loca, hmtx, kern; /* Tabellenanfänge, 0 = fehlt */
    uint32_t glyf_len, hmtx_len, kern_len;
    uint32_t cmap_sub; /* gewählte Untertabelle */
    uint16_t cmap_format;
    bool cmap_symbol;  /* (3,0): U+0000..00FF auch unter U+F000..F0FF suchen */
    uint16_t units_per_em, num_glyphs, num_hmetrics;
    bool loca_long;
    int16_t ascent, descent, line_gap;
    /* CFF (absolute Anfänge; 0 = fehlt) */
    bool is_cff;
    uint32_t cff_start;
    uint32_t cs_index, gsubr_index, lsubr_index, fdarray_index, fdselect;
    /* CFF2 und Variationen */
    bool cff2;
    uint32_t vstore;          /* ItemVariationStore der CFF2-Tabelle, 0 = fehlt */
    uint32_t fvar, avar, hvar, gvar;
    uint16_t axis_count;      /* aus fvar, höchstens MAX_AXES */
    int16_t coords[MAX_AXES]; /* normalisiert, F2DOT14; 0 = Standard */
    bool varied;              /* irgendeine Koordinate ≠ 0 */
    /* GPOS: Lookups des Features 'kern' (absolute Anfänge) */
    uint32_t gpos_lookup[MAX_GPOS_LOOKUPS];
    int gpos_lookups;
    uint32_t gsub, gdef; /* 0 = fehlt */
};

static const nhal_allocator* g_alloc;

/* ── Lesen mit Grenzprüfung ───────────────────────────────────────────── */

static uint8_t rd8(const nhal_ttf_font* f, size_t o) { return o < f->size ? f->data[o] : 0; }
static uint16_t rd16(const nhal_ttf_font* f, size_t o) {
    return o + 2u <= f->size && o + 2u > o ? (uint16_t)((f->data[o] << 8) | f->data[o + 1u]) : 0;
}
static int16_t rds16(const nhal_ttf_font* f, size_t o) { return (int16_t)rd16(f, o); }
static uint32_t rd32(const nhal_ttf_font* f, size_t o) {
    return o + 4u <= f->size && o + 4u > o
               ? ((uint32_t)f->data[o] << 24) | ((uint32_t)f->data[o + 1u] << 16) | ((uint32_t)f->data[o + 2u] << 8) |
                     f->data[o + 3u]
               : 0;
}

static float floorf_(float v) {
    const float t = (float)(int32_t)v;
    return t > v ? t - 1.0f : t;
}
static float ceilf_(float v) {
    const float t = (float)(int32_t)v;
    return t < v ? t + 1.0f : t;
}
static float absf_(float v) { return v < 0.0f ? -v : v; }

#define TAG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/* Tabelle im Verzeichnis ab dir suchen; prüft, dass sie ganz in der Datei liegt. */
static uint32_t find_table(const nhal_ttf_font* f, uint32_t dir, uint32_t tag, uint32_t* len) {
    const uint16_t n = rd16(f, dir + 4u);
    for (uint32_t i = 0; i < n; ++i) {
        const size_t rec = (size_t)dir + 12u + 16u * i;
        if (rd32(f, rec) != tag) continue;
        const uint32_t off = rd32(f, rec + 8u), l = rd32(f, rec + 12u);
        if ((size_t)off + l > f->size || off == 0) return 0;
        if (len) *len = l;
        return off;
    }
    return 0;
}

/* ── Zeichentabelle ───────────────────────────────────────────────────── */

static void choose_cmap(nhal_ttf_font* f, uint32_t cmap) {
    const uint16_t n = rd16(f, cmap + 2u);
    int best = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const size_t rec = (size_t)cmap + 4u + 8u * i;
        const uint16_t pid = rd16(f, rec), eid = rd16(f, rec + 2u);
        const uint32_t sub = cmap + rd32(f, rec + 4u);
        const uint16_t fmt = rd16(f, sub);
        /* Reihenfolge wie HarfBuzz: Symbol zuerst, dann 32 Bit, dann 16 Bit */
        int score = 0;
        if (pid == 3) score = eid == 0 ? 9 : eid == 10 ? 8 : eid == 1 ? 5 : 0;
        else if (pid == 0) score = eid == 6 ? 7 : eid == 4 ? 6 : eid <= 3 ? 1 + eid : 0; /* (0,3) … (0,0): 4 … 1 */
        if (fmt != 4 && fmt != 12) score = 0;
        if (score > best) {
            best = score;
            f->cmap_sub = sub;
            f->cmap_format = fmt;
            f->cmap_symbol = pid == 3 && eid == 0;
        }
    }
}

static uint32_t cmap4(const nhal_ttf_font* f, uint32_t cp) {
    if (cp > 0xFFFFu) return 0;
    const uint32_t s = f->cmap_sub;
    const uint32_t seg2 = rd16(f, s + 6u);
    const uint32_t ends = s + 14u, starts = ends + seg2 + 2u, deltas = starts + seg2, ranges = deltas + seg2;
    /* Binärsuche nach dem ersten Segment mit endCode ≥ cp */
    uint32_t lo = 0, hi = seg2 / 2u;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (rd16(f, ends + 2u * mid) < cp) lo = mid + 1u;
        else hi = mid;
    }
    if (lo >= seg2 / 2u) return 0;
    const uint16_t start = rd16(f, starts + 2u * lo);
    if (cp < start) return 0;
    const uint16_t delta = rd16(f, deltas + 2u * lo);
    const uint16_t ro = rd16(f, ranges + 2u * lo);
    if (!ro) return (cp + delta) & 0xFFFFu;
    const uint16_t g = rd16(f, (size_t)ranges + 2u * lo + ro + 2u * (cp - start));
    return g ? (uint32_t)((g + delta) & 0xFFFFu) : 0;
}

static uint32_t cmap12(const nhal_ttf_font* f, uint32_t cp) {
    const uint32_t s = f->cmap_sub;
    uint32_t lo = 0, hi = rd32(f, s + 12u);
    if (hi > (f->size - s) / 12u) hi = (uint32_t)((f->size - s) / 12u);
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const size_t g = (size_t)s + 16u + 12u * mid;
        const uint32_t a = rd32(f, g), b = rd32(f, g + 4u);
        if (cp < a) hi = mid;
        else if (cp > b) lo = mid + 1u;
        else return rd32(f, g + 8u) + (cp - a);
    }
    return 0;
}

static uint32_t tt_glyph_index(const nhal_ttf_font* f, uint32_t cp) {
    if (!f || !f->cmap_sub) return 0;
    uint32_t g = f->cmap_format == 12 ? cmap12(f, cp) : cmap4(f, cp);
    if (!g && f->cmap_symbol && cp <= 0xFFu) g = f->cmap_format == 12 ? cmap12(f, 0xF000u + cp) : cmap4(f, 0xF000u + cp);
    return g < f->num_glyphs ? g : 0;
}

/* ── Laden ────────────────────────────────────────────────────────────── */

/* ── CFF: INDEX und DICT ──────────────────────────────────────────────── */

/* INDEX: Zähler 16 Bit (CFF) bzw. 32 Bit (CFF2), dann offSize, Offsets, Daten. */
static uint32_t idx_hdr(const nhal_ttf_font* f) { return f->cff2 ? 4u : 2u; }
static uint32_t idx_count(const nhal_ttf_font* f, uint32_t at) { return f->cff2 ? rd32(f, at) : rd16(f, at); }

/* Offset k (0..count) eines INDEX mit offSize 1–4 Bytes; 0 = ungültig. */
static uint32_t idx_offset(const nhal_ttf_font* f, uint32_t at, uint32_t k) {
    const uint32_t size = rd8(f, (size_t)at + idx_hdr(f));
    if (size < 1u || size > 4u) return 0;
    uint32_t v = 0;
    const uint64_t p = (uint64_t)at + idx_hdr(f) + 1u + (uint64_t)k * size;
    if (p + size > f->size) return 0;
    for (uint32_t i = 0; i < size; ++i) v = (v << 8) | rd8(f, (size_t)p + i);
    return v;
}

/* Anfang der Daten minus 1 (Offsets zählen ab 1). */
static uint64_t idx_base(const nhal_ttf_font* f, uint32_t at) {
    return (uint64_t)at + idx_hdr(f) + ((uint64_t)idx_count(f, at) + 1u) * rd8(f, (size_t)at + idx_hdr(f));
}

/* Erstes Byte nach dem INDEX; 0 = ungültig. */
static uint32_t idx_end(const nhal_ttf_font* f, uint32_t at) {
    const uint32_t n = idx_count(f, at);
    if (n == 0) return at + idx_hdr(f);
    const uint32_t last = idx_offset(f, at, n);
    const uint64_t end = idx_base(f, at) + last;
    return last && end <= f->size ? (uint32_t)end : 0;
}

/* Element i: absoluter Anfang und Länge; false = fehlt oder ungültig. */
static bool idx_item(const nhal_ttf_font* f, uint32_t at, uint32_t i, uint32_t* start, uint32_t* len) {
    if (!at || i >= idx_count(f, at)) return false;
    const uint32_t a = idx_offset(f, at, i), b = idx_offset(f, at, i + 1u);
    const uint64_t base = idx_base(f, at);
    if (a == 0 || b < a || base + b > f->size) return false;
    *start = (uint32_t)(base + a);
    *len = b - a;
    return true;
}

/* Operanden zum Operator op (0–21, Escape als 1200 + x) im DICT; Anzahl oder −1. */
static int dict_get(const nhal_ttf_font* f, uint32_t at, uint32_t len, int op, double* out, int max) {
    double st[CFF_STACK];
    int n = 0;
    size_t p = at;
    const size_t end = (size_t)at + len;
    while (p < end) {
        const uint8_t b = rd8(f, p);
        double v;
        if (b <= 21 || (f->cff2 && b >= 22 && b <= 24)) { /* CFF2: vsindex, blend, vstore */
            int o = b;
            ++p;
            if (b == 12) o = 1200 + rd8(f, p++);
            if (o == op) {
                for (int i = 0; i < n && i < max; ++i) out[i] = st[i];
                return n;
            }
            n = 0;
            continue;
        } else if (b == 28) {
            v = (double)(int16_t)rd16(f, p + 1u);
            p += 3;
        } else if (b == 29) {
            v = (double)(int32_t)rd32(f, p + 1u);
            p += 5;
        } else if (b == 30) { /* Dezimalzahl in Halbbytes */
            double mant = 0.0, frac = 1.0;
            int expo = 0, esign = 1;
            bool neg = false, dot = false, in_exp = false, done = false;
            ++p;
            while (!done && p < end) {
                const uint8_t by = rd8(f, p++);
                for (int h = 0; h < 2 && !done; ++h) {
                    const int nib = h == 0 ? by >> 4 : by & 15;
                    if (nib <= 9) {
                        if (in_exp) expo = expo < 1000 ? expo * 10 + nib : expo; /* begrenzt, wird ohnehin bei 40 gekappt */
                        else if (dot) mant += nib * (frac *= 0.1);
                        else mant = mant * 10.0 + nib;
                    } else if (nib == 0xA) dot = true;
                    else if (nib == 0xB || nib == 0xC) in_exp = true, esign = nib == 0xB ? 1 : -1;
                    else if (nib == 0xE) neg = true;
                    else if (nib == 0xF) done = true;
                }
            }
            for (int i = 0; i < expo && i < 40; ++i) mant = esign > 0 ? mant * 10.0 : mant / 10.0;
            v = neg ? -mant : mant;
        } else if (b >= 32 && b <= 246) {
            v = (double)b - 139.0;
            ++p;
        } else if (b >= 247 && b <= 250) {
            v = (double)((b - 247) * 256 + rd8(f, p + 1u) + 108);
            p += 2;
        } else if (b >= 251 && b <= 254) {
            v = (double)(-(b - 251) * 256 - rd8(f, p + 1u) - 108);
            p += 2;
        } else {
            ++p; /* reserviert */
            continue;
        }
        if (n < CFF_STACK) st[n++] = v;
    }
    return -1;
}

/* Offset aus einem DICT als uint32 (0 = fehlt oder ungültig). */
static uint32_t dict_offset(const nhal_ttf_font* f, uint32_t at, uint32_t len, int op) {
    double v[2];
    if (dict_get(f, at, len, op, v, 2) < 1 || v[0] < 1.0 || v[0] > 2147483647.0) return 0;
    return (uint32_t)v[0];
}

/* Lokale Subroutinen über das Private-DICT (Operator 18: Größe, Offset). */
static uint32_t private_subrs(const nhal_ttf_font* f, uint32_t cff, uint32_t dict, uint32_t dict_len) {
    double v[2];
    if (dict_get(f, dict, dict_len, 18, v, 2) != 2 || v[0] < 0.0 || v[1] < 1.0 || v[0] > 1e8 || v[1] > 2e9) return 0;
    const uint32_t priv = cff + (uint32_t)v[1], plen = (uint32_t)v[0];
    if ((size_t)priv + plen > f->size) return 0;
    const uint32_t subrs = dict_offset(f, priv, plen, 19);
    return subrs && (size_t)priv + subrs < f->size ? priv + subrs : 0;
}

/* CFF-Tabelle auswerten; Grund bei Fehler. */
static const char* load_cff(nhal_ttf_font* f, uint32_t cff, uint32_t cff_len) {
    if (cff_len < 4u || rd8(f, cff) != 1u) return "CFF-Version unbekannt";
    const uint32_t name = cff + rd8(f, cff + 2u);
    const uint32_t top = idx_end(f, name);
    const uint32_t strings = top ? idx_end(f, top) : 0;
    const uint32_t gsubr = strings ? idx_end(f, strings) : 0;
    uint32_t td, td_len;
    if (!gsubr || !idx_item(f, top, 0, &td, &td_len)) return "CFF-Kopf ungültig";
    double v[2];
    if (dict_get(f, td, td_len, 1206, v, 1) >= 1 && v[0] != 2.0) return "Nur Type-2-Charstrings werden unterstützt";
    const uint32_t cs = dict_offset(f, td, td_len, 17);
    if (!cs || (size_t)cff + cs >= f->size) return "CFF ohne CharStrings";
    f->cs_index = cff + cs;
    f->gsubr_index = gsubr;
    if (dict_get(f, td, td_len, 1230, v, 2) >= 0) { /* CID-Schrift */
        const uint32_t fda = dict_offset(f, td, td_len, 1236), fds = dict_offset(f, td, td_len, 1237);
        if (!fda || !fds) return "CID-Schrift ohne FDArray/FDSelect";
        f->fdarray_index = cff + fda;
        f->fdselect = cff + fds;
    } else {
        f->lsubr_index = private_subrs(f, cff, td, td_len);
    }
    const uint16_t count = rd16(f, f->cs_index);
    if (count == 0 || !idx_end(f, f->cs_index)) return "CFF-CharStrings ungültig";
    if (count < f->num_glyphs) f->num_glyphs = count;
    return NULL;
}

/* CFF2: Kopf mit Top-DICT, danach Global Subrs; FDArray ist Pflicht. */
static const char* load_cff2(nhal_ttf_font* f, uint32_t cff, uint32_t cff_len) {
    f->cff2 = true;
    if (cff_len < 5u || rd8(f, cff) != 2u) return "CFF2-Version unbekannt";
    const uint32_t td = cff + rd8(f, cff + 2u), td_len = rd16(f, cff + 3u);
    const uint32_t gsubr = td + td_len;
    if ((size_t)gsubr + 4u > f->size || (size_t)cff + cff_len > f->size || gsubr > cff + cff_len ||
        !idx_end(f, gsubr))
        return "CFF2-Kopf ungültig";
    f->gsubr_index = gsubr;
    const uint32_t cs = dict_offset(f, td, td_len, 17), fda = dict_offset(f, td, td_len, 1236);
    if (!cs || !fda || cs >= cff_len || fda >= cff_len) return "CFF2 ohne CharStrings oder FDArray";
    f->cs_index = cff + cs;
    f->fdarray_index = cff + fda;
    const uint32_t fds = dict_offset(f, td, td_len, 1237);
    f->fdselect = fds && fds < cff_len ? cff + fds : 0;
    const uint32_t vs = dict_offset(f, td, td_len, 24);
    if (vs && vs + 2u < cff_len) f->vstore = cff + vs + 2u; /* uint16 Länge überspringen */
    const uint32_t count = idx_count(f, f->cs_index);
    if (count == 0 || !idx_end(f, f->cs_index) || !idx_count(f, f->fdarray_index)) return "CFF2-CharStrings ungültig";
    if (count < f->num_glyphs) f->num_glyphs = (uint16_t)count;
    return NULL;
}

/* Lokale Subroutinen für Glyphe g (CID und CFF2: über FDSelect); vsindex = Standard aus dem Private-DICT. */
static uint32_t local_subrs(const nhal_ttf_font* f, uint32_t g, uint32_t* vsindex) {
    *vsindex = 0;
    if (!f->fdarray_index) return f->lsubr_index;
    const uint8_t fmt = f->fdselect ? rd8(f, f->fdselect) : 0xFFu;
    uint32_t fd = f->fdselect ? 0xFFFFFFFFu : 0u; /* CFF2 ohne FDSelect: FD 0 */
    if (fmt == 4) {
        const uint32_t n = rd32(f, f->fdselect + 1u);
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (rd32(f, (size_t)f->fdselect + 5u + 6u * (size_t)mid) <= g) lo = mid + 1u;
            else hi = mid;
        }
        if (lo > 0) fd = rd16(f, (size_t)f->fdselect + 5u + 6u * (size_t)(lo - 1u) + 4u);
    } else if (!f->fdselect) {
    } else if (fmt == 0) {
        fd = rd8(f, f->fdselect + 1u + g);
    } else if (fmt == 3) {
        const uint16_t n = rd16(f, f->fdselect + 1u);
        uint32_t lo = 0, hi = n;
        while (lo < hi) { /* Bereiche aufsteigend: letzter mit first ≤ g */
            const uint32_t mid = (lo + hi) / 2u;
            if (rd16(f, f->fdselect + 3u + 3u * mid) <= g) lo = mid + 1u;
            else hi = mid;
        }
        if (lo > 0) fd = rd8(f, f->fdselect + 3u + 3u * (lo - 1u) + 2u);
    }
    uint32_t d, dl;
    if (fd == 0xFFFFFFFFu || !idx_item(f, f->fdarray_index, fd, &d, &dl)) return 0;
    if (f->cff2) { /* vsindex (22) im Private-DICT */
        double v[2];
        if (dict_get(f, d, dl, 18, v, 2) == 2 && v[0] >= 0.0 && v[1] >= 1.0 && v[0] < 1e8 && v[1] < 2e9) {
            const uint32_t priv = f->cff_start + (uint32_t)v[1];
            double vi[1];
            if ((size_t)priv + (uint32_t)v[0] <= f->size && dict_get(f, priv, (uint32_t)v[0], 22, vi, 1) == 1 &&
                vi[0] >= 0.0 && vi[0] < 65536.0)
                *vsindex = (uint32_t)vi[0];
        }
    }
    /* Offsets im FD-Private zählen ab dem CFF-Anfang: der liegt vor dem Name-INDEX */
    return private_subrs(f, f->cff_start, d, dl);
}

/* ── Variationen: Regionen, ItemVariationStore, fvar/avar ─────────────── */

/* Faktor der Region r (0..1) für die aktuellen Koordinaten. */
static float region_scalar(const nhal_ttf_font* f, uint32_t store, uint32_t r) {
    const uint32_t rl = store + rd32(f, store + 2u);
    const uint32_t axes = rd16(f, rl), regions = rd16(f, (size_t)rl + 2u);
    if (r >= regions) return 0.0f;
    float scalar = 1.0f;
    for (uint32_t a = 0; a < axes; ++a) {
        const size_t o = (size_t)rl + 4u + ((size_t)r * axes + a) * 6u;
        const int start = rds16(f, o), peak = rds16(f, o + 2u), end = rds16(f, o + 4u);
        if (start > peak || peak > end || peak == 0 || (start < 0 && end > 0)) continue;
        const int v = a < f->axis_count ? f->coords[a] : 0;
        if (v < start || v > end) return 0.0f;
        if (v == peak) continue;
        scalar *= v < peak ? (float)(v - start) / (float)(peak - start) : (float)(end - v) / (float)(end - peak);
    }
    return scalar;
}

/* ItemVariationData outer des Stores; 0 = fehlt. */
static uint32_t var_data(const nhal_ttf_font* f, uint32_t store, uint32_t outer) {
    if (!store || rd16(f, store) != 1u || outer >= rd16(f, store + 6u)) return 0;
    const uint32_t off = rd32(f, (size_t)store + 8u + 4u * outer);
    return off && (size_t)store + off + 6u <= f->size ? store + off : 0;
}

/* Summe der Deltas der Zeile inner von ItemVariationData outer. */
static float var_delta(const nhal_ttf_font* f, uint32_t store, uint32_t outer, uint32_t inner) {
    const uint32_t d = var_data(f, store, outer);
    if (!d || inner >= rd16(f, d)) return 0.0f;
    const uint32_t wdc = rd16(f, d + 2u), rc = rd16(f, d + 4u);
    const bool longw = (wdc & 0x8000u) != 0;
    const uint32_t words = wdc & 0x7FFFu;
    if (words > rc) return 0.0f;
    const uint32_t row = longw ? words * 4u + (rc - words) * 2u : words * 2u + (rc - words);
    const size_t at = (size_t)d + 6u + 2u * rc + (size_t)inner * row;
    if (at + row > f->size) return 0.0f;
    float sum = 0.0f;
    size_t p = at;
    for (uint32_t j = 0; j < rc; ++j) {
        int32_t v;
        if (j < words) {
            v = longw ? (int32_t)rd32(f, p) : rds16(f, p);
            p += longw ? 4u : 2u;
        } else {
            v = longw ? rds16(f, p) : (int8_t)rd8(f, p);
            p += longw ? 2u : 1u;
        }
        if (v) sum += (float)v * region_scalar(f, store, rd16(f, (size_t)d + 6u + 2u * j));
    }
    return sum;
}

/* HVAR: Änderung der Breite von Glyphe g in Schrifteinheiten. */
static float gvar_advance(const nhal_ttf_font* f, uint32_t g);

static float hvar_advance(const nhal_ttf_font* f, uint32_t g) {
    if (!f->varied) return 0.0f;
    if (!f->hvar) return f->gvar && !f->is_cff ? gvar_advance(f, g) : 0.0f; /* Phantompunkte */
    const uint32_t store = f->hvar + rd32(f, f->hvar + 4u), map_off = rd32(f, f->hvar + 8u);
    uint32_t outer = 0, inner = g;
    if (map_off) { /* DeltaSetIndexMap */
        const uint32_t m = f->hvar + map_off;
        const uint8_t fmt = rd8(f, m), ef = rd8(f, m + 1u);
        const uint32_t count = fmt == 1 ? rd32(f, m + 2u) : rd16(f, m + 2u);
        if (!count) return 0.0f;
        const uint32_t size = ((ef >> 4) & 3u) + 1u, bits = (ef & 15u) + 1u;
        const uint32_t i = g < count ? g : count - 1u;
        const size_t at = (size_t)m + (fmt == 1 ? 6u : 4u) + (size_t)i * size;
        uint32_t e = 0;
        for (uint32_t k = 0; k < size; ++k) e = (e << 8) | rd8(f, at + k);
        outer = e >> bits;
        inner = e & ((1u << bits) - 1u);
    }
    return var_delta(f, store, outer, inner);
}

/* Achse a aus fvar: tag, min, default, max (Fixed 16.16). */
static bool fvar_axis(const nhal_ttf_font* f, uint32_t a, uint32_t* tag, float* lo, float* def, float* hi) {
    if (!f->fvar || a >= f->axis_count) return false;
    const size_t o = (size_t)f->fvar + rd16(f, f->fvar + 4u) + (size_t)a * rd16(f, f->fvar + 10u);
    *tag = rd32(f, o);
    *lo = (float)(int32_t)rd32(f, o + 4u) / 65536.0f;
    *def = (float)(int32_t)rd32(f, o + 8u) / 65536.0f;
    *hi = (float)(int32_t)rd32(f, o + 12u) / 65536.0f;
    return *lo <= *def && *def <= *hi;
}

/* avar-Abbildung für Achse a (Eingabe und Ausgabe in −1..1). */
static float avar_map(const nhal_ttf_font* f, uint32_t a, float v) {
    if (!f->avar || rd16(f, f->avar) != 1u || a >= rd16(f, f->avar + 6u)) return v;
    size_t p = (size_t)f->avar + 8u;
    for (uint32_t k = 0; k < a; ++k) p += 2u + 4u * (size_t)rd16(f, p);
    const uint32_t n = rd16(f, p);
    if (n < 2u || p + 2u + 4u * n > f->size) return v;
    const float x0 = (float)rds16(f, p + 2u) / 16384.0f;
    if (v <= x0) return (float)rds16(f, p + 4u) / 16384.0f;
    for (uint32_t k = 1; k < n; ++k) {
        const float x1 = (float)rds16(f, p + 2u + 4u * k) / 16384.0f;
        const float y1 = (float)rds16(f, p + 4u + 4u * k) / 16384.0f;
        if (v <= x1) {
            const float xa = (float)rds16(f, p + 2u + 4u * (k - 1u)) / 16384.0f;
            const float ya = (float)rds16(f, p + 4u + 4u * (k - 1u)) / 16384.0f;
            return x1 > xa ? ya + (v - xa) * (y1 - ya) / (x1 - xa) : y1;
        }
    }
    return (float)rds16(f, p + 4u * n) / 16384.0f;
}

/* ── GPOS: Lookups des Features 'kern' sammeln ────────────────────────── */

static void load_gpos(nhal_ttf_font* f, uint32_t gpos) {
    if (rd16(f, gpos) != 1u) return;
    const uint32_t fl = gpos + rd16(f, gpos + 6u), ll = gpos + rd16(f, gpos + 8u);
    if (fl == gpos || ll == gpos) return;
    const uint16_t nf = rd16(f, fl), nl = rd16(f, ll);
    for (uint32_t i = 0; i < nf; ++i) {
        if (rd32(f, fl + 2u + 6u * i) != TAG('k', 'e', 'r', 'n')) continue;
        const uint32_t ft = fl + rd16(f, fl + 2u + 6u * i + 4u);
        const uint16_t n = rd16(f, ft + 2u);
        for (uint32_t k = 0; k < n; ++k) {
            const uint16_t li = rd16(f, ft + 4u + 2u * k);
            if (li >= nl) continue;
            const uint32_t lookup = ll + rd16(f, ll + 2u + 2u * li);
            bool seen = false;
            for (int j = 0; j < f->gpos_lookups; ++j) seen |= f->gpos_lookup[j] == lookup;
            if (!seen && f->gpos_lookups < MAX_GPOS_LOOKUPS) f->gpos_lookup[f->gpos_lookups++] = lookup;
        }
    }
}

static void tt_destroy(nhal_ttf_font* f) {
    if (!f) return;
    if (f->data) g_alloc->free(g_alloc->user, f->data, f->size);
    g_alloc->free(g_alloc->user, f, sizeof *f);
}

static nhal_status tt_load(const void* data, size_t size, nhal_ttf_font** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!data || size < 12u || size > 0x7FFFFFFFu) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Schriftdaten");
    nhal_ttf_font* f = (nhal_ttf_font*)g_alloc->alloc(g_alloc->user, sizeof *f, _Alignof(nhal_ttf_font));
    if (!f) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Schrift");
    memset(f, 0, sizeof *f);
    f->data = (uint8_t*)g_alloc->alloc(g_alloc->user, size, 4u);
    if (!f->data) {
        g_alloc->free(g_alloc->user, f, sizeof *f);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Schrift");
    }
    memcpy(f->data, data, size);
    f->size = size;

    uint32_t dir = 0;
    uint32_t tag = rd32(f, 0);
    if (tag == TAG('t', 't', 'c', 'f')) { /* Sammlung: erste Schrift */
        dir = rd32(f, 12u);
        tag = rd32(f, dir);
    }
    const char* why = NULL;
    nhal_code code = NHAL_ERR_INVALID_ARGUMENT;
    if (tag == TAG('O', 'T', 'T', 'O')) {
        f->is_cff = true;
    } else if (tag != 0x00010000u && tag != TAG('t', 'r', 'u', 'e')) {
        why = "Keine TrueType-Datei";
    }
    uint32_t len = 0;
    const uint32_t head = why ? 0 : find_table(f, dir, TAG('h', 'e', 'a', 'd'), &len);
    const uint32_t hhea = head ? find_table(f, dir, TAG('h', 'h', 'e', 'a'), NULL) : 0;
    const uint32_t maxp = hhea ? find_table(f, dir, TAG('m', 'a', 'x', 'p'), NULL) : 0;
    const uint32_t cmap = maxp ? find_table(f, dir, TAG('c', 'm', 'a', 'p'), NULL) : 0;
    uint32_t loca_len = 0;
    uint32_t cff = 0, cff_len = 0;
    if (cmap) {
        if (f->is_cff) {
            cff = find_table(f, dir, TAG('C', 'F', 'F', ' '), &cff_len);
            if (!cff) {
                cff = find_table(f, dir, TAG('C', 'F', 'F', '2'), &cff_len);
                f->cff2 = cff != 0;
            }
        } else {
            f->loca = find_table(f, dir, TAG('l', 'o', 'c', 'a'), &loca_len);
            f->glyf = find_table(f, dir, TAG('g', 'l', 'y', 'f'), &f->glyf_len);
        }
        f->hmtx = find_table(f, dir, TAG('h', 'm', 't', 'x'), &f->hmtx_len);
        f->kern = find_table(f, dir, TAG('k', 'e', 'r', 'n'), &f->kern_len);
        uint32_t fvar_len = 0;
        f->fvar = find_table(f, dir, TAG('f', 'v', 'a', 'r'), &fvar_len);
        if (f->fvar && (rd16(f, f->fvar) != 1u || rd16(f, f->fvar + 10u) < 16u || fvar_len < 16u)) f->fvar = 0;
        if (f->fvar) {
            const uint32_t n = rd16(f, f->fvar + 8u);
            f->axis_count = (uint16_t)(n < MAX_AXES ? n : MAX_AXES);
        }
        f->avar = find_table(f, dir, TAG('a', 'v', 'a', 'r'), NULL);
        f->hvar = find_table(f, dir, TAG('H', 'V', 'A', 'R'), NULL);
        if (f->hvar && rd16(f, f->hvar) != 1u) f->hvar = 0;
        f->gvar = find_table(f, dir, TAG('g', 'v', 'a', 'r'), NULL);
    }
    const bool outlines = f->is_cff ? cff != 0 : (f->loca && f->glyf);
    if (!why && (!head || !hhea || !maxp || !cmap || !outlines || !f->hmtx)) why = "Pflichttabelle fehlt";
    if (!why) {
        f->units_per_em = rd16(f, head + 18u);
        f->loca_long = rds16(f, head + 50u) != 0;
        f->ascent = rds16(f, hhea + 4u);
        f->descent = rds16(f, hhea + 6u);
        f->line_gap = rds16(f, hhea + 8u);
        f->num_hmetrics = rd16(f, hhea + 34u);
        f->num_glyphs = rd16(f, maxp + 4u);
        const uint32_t need = f->is_cff ? 0u : ((uint32_t)f->num_glyphs + 1u) * (f->loca_long ? 4u : 2u);
        if (f->units_per_em < 16u || f->num_glyphs == 0 || f->num_hmetrics == 0 || loca_len < need ||
            f->hmtx_len < 4u * (uint32_t)f->num_hmetrics || f->ascent <= f->descent)
            why = "Kopfdaten ungültig";
    }
    if (!why && f->is_cff) {
        f->cff_start = cff;
        why = f->cff2 ? load_cff2(f, cff, cff_len) : load_cff(f, cff, cff_len);
    }
    if (!why) {
        const uint32_t gpos = find_table(f, dir, TAG('G', 'P', 'O', 'S'), NULL);
        if (gpos) load_gpos(f, gpos);
        f->gsub = find_table(f, dir, TAG('G', 'S', 'U', 'B'), NULL);
        if (f->gsub && rd16(f, f->gsub) != 1u) f->gsub = 0;
        f->gdef = find_table(f, dir, TAG('G', 'D', 'E', 'F'), NULL);
        if (f->gdef && rd16(f, f->gdef) != 1u) f->gdef = 0;
    }
    if (!why) {
        choose_cmap(f, cmap);
        if (!f->cmap_sub) {
            why = "Keine Unicode-Zeichentabelle (cmap 4 oder 12)";
            code = NHAL_ERR_UNSUPPORTED;
        }
    }
    if (why) {
        tt_destroy(f);
        return nhal_status_error(code, why);
    }
    *out = f;
    return nhal_status_ok();
}

/* ── Maße ─────────────────────────────────────────────────────────────── */

static float tt_scale_for_pixel_height(const nhal_ttf_font* f, float px) {
    if (!f || px <= 0.0f) return 0.0f;
    return px / (float)(f->ascent - f->descent);
}

static void tt_metrics(const nhal_ttf_font* f, float scale, nhal_ttf_metrics* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!f) return;
    out->ascent = (float)f->ascent * scale;
    out->descent = (float)f->descent * scale;
    out->line_gap = (float)f->line_gap * scale;
}

/* Anfang und Länge der Glyphe in 'glyf'; false = leer oder ungültig. */
static bool glyph_range(const nhal_ttf_font* f, uint32_t g, uint32_t* at, uint32_t* len) {
    if (g >= f->num_glyphs || f->is_cff) return false;
    uint32_t a, b;
    if (f->loca_long) {
        a = rd32(f, f->loca + 4u * g);
        b = rd32(f, f->loca + 4u * g + 4u);
    } else {
        a = 2u * rd16(f, f->loca + 2u * g);
        b = 2u * rd16(f, f->loca + 2u * g + 2u);
    }
    if (b <= a || b > f->glyf_len || b - a < 10u) return false;
    *at = f->glyf + a;
    *len = b - a;
    return true;
}

static float hvar_advance(const nhal_ttf_font* f, uint32_t g);

static void hmetrics(const nhal_ttf_font* f, uint32_t g, int* advance, int* lsb) {
    const uint32_t n = f->num_hmetrics;
    if (g < n) {
        *advance = rd16(f, f->hmtx + 4u * g);
        *lsb = rds16(f, f->hmtx + 4u * g + 2u);
    } else {
        *advance = rd16(f, f->hmtx + 4u * (n - 1u));
        const uint32_t o = 4u * n + 2u * (g - n);
        *lsb = o + 2u <= f->hmtx_len ? rds16(f, f->hmtx + o) : 0;
    }
    if (f->varied) { /* HVAR, gerundet wie üblich */
        const float d = hvar_advance(f, g);
        *advance += (int)(d < 0.0f ? d - 0.5f : d + 0.5f);
        if (*advance < 0) *advance = 0;
    }
}

static bool cff_bounds(const nhal_ttf_font* f, uint32_t g, float* x0, float* y0, float* x1, float* y1);
static bool glyf_points_bounds(const nhal_ttf_font* f, uint32_t g, float* x0, float* y0, float* x1, float* y1);

static nhal_status tt_glyph_info(const nhal_ttf_font* f, uint32_t g, float scale, nhal_ttf_glyph_info* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    memset(out, 0, sizeof *out);
    if (!f || scale <= 0.0f) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schrift fehlt oder scale ≤ 0");
    if (g >= f->num_glyphs) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Glyphe gibt es nicht");
    int adv = 0, lsb = 0;
    hmetrics(f, g, &adv, &lsb);
    out->advance = (float)adv * scale;
    out->left_bearing = (float)lsb * scale;
    uint32_t at, len;
    float bx0 = 0.0f, by0 = 0.0f, bx1 = 0.0f, by1 = 0.0f;
    bool have = false;
    if (f->is_cff) {
        have = cff_bounds(f, g, &bx0, &by0, &bx1, &by1);
    } else if (f->varied && f->gvar) {
        have = glyf_points_bounds(f, g, &bx0, &by0, &bx1, &by1);
    } else if (glyph_range(f, g, &at, &len) && rds16(f, at) != 0) {
        bx0 = (float)rds16(f, at + 2u), by0 = (float)rds16(f, at + 4u);
        bx1 = (float)rds16(f, at + 6u), by1 = (float)rds16(f, at + 8u);
        have = true;
    }
    if (have) {
        const float x0 = bx0 * scale, y0 = by0 * scale, x1 = bx1 * scale, y1 = by1 * scale;
        if (x1 > x0 && y1 > y0 && x1 - x0 < 8192.0f && y1 - y0 < 8192.0f) {
            out->x0 = (int32_t)floorf_(x0);
            out->x1 = (int32_t)ceilf_(x1);
            out->y0 = (int32_t)floorf_(-y1);
            out->y1 = (int32_t)ceilf_(-y0);
        }
    }
    return nhal_status_ok();
}

/* Index in einer Coverage-Tabelle; −1 = nicht enthalten. */
static int32_t coverage_index(const nhal_ttf_font* f, uint32_t cov, uint32_t g) {
    const uint16_t fmt = rd16(f, cov), n = rd16(f, cov + 2u);
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (fmt == 1) {
            const uint16_t v = rd16(f, cov + 4u + 2u * mid);
            if (v < g) lo = mid + 1u;
            else if (v > g) hi = mid;
            else return (int32_t)mid;
        } else if (fmt == 2) {
            const size_t r = (size_t)cov + 4u + 6u * mid;
            if (rd16(f, r + 2u) < g) lo = mid + 1u;
            else if (rd16(f, r) > g) hi = mid;
            else return (int32_t)(rd16(f, r + 4u) + (g - rd16(f, r)));
        } else {
            return -1;
        }
    }
    return -1;
}

static uint32_t class_of(const nhal_ttf_font* f, uint32_t cd, uint32_t g) {
    const uint16_t fmt = rd16(f, cd);
    if (fmt == 1) {
        const uint16_t start = rd16(f, cd + 2u), n = rd16(f, cd + 4u);
        return g >= start && g - start < n ? rd16(f, cd + 6u + 2u * (g - start)) : 0u;
    }
    if (fmt != 2) return 0;
    uint32_t lo = 0, hi = rd16(f, cd + 2u);
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        const size_t r = (size_t)cd + 4u + 6u * mid;
        if (rd16(f, r + 2u) < g) lo = mid + 1u;
        else if (rd16(f, r) > g) hi = mid;
        else return rd16(f, r + 4u);
    }
    return 0;
}

static uint32_t popcount8(uint32_t v) {
    uint32_t n = 0;
    for (v &= 0xFFu; v; v &= v - 1u) ++n;
    return n;
}

/* PairPos-Untertabelle: true = sie gilt für das Paar (Wert in *out, XAdvance der ersten Glyphe). */
static bool pair_pos(const nhal_ttf_font* f, uint32_t st, uint32_t left, uint32_t right, int* out) {
    const uint16_t fmt = rd16(f, st), vf1 = rd16(f, st + 4u), vf2 = rd16(f, st + 6u);
    const int32_t ci = coverage_index(f, st + rd16(f, st + 2u), left); /* gilt nur für abgedeckte erste Glyphen */
    if (ci < 0) return false;
    const uint32_t size1 = 2u * popcount8(vf1), size2 = 2u * popcount8(vf2);
    const uint32_t xadv = 2u * popcount8(vf1 & 3u); /* XPlacement, YPlacement stehen davor */
    if (fmt == 1) {
        if ((uint32_t)ci >= rd16(f, st + 8u)) return false;
        const uint32_t ps = st + rd16(f, st + 10u + 2u * (uint32_t)ci);
        const uint32_t rec = 2u + size1 + size2;
        uint32_t lo = 0, hi = rd16(f, ps);
        while (lo < hi) {
            const uint32_t mid = (lo + hi) / 2u;
            const size_t r = (size_t)ps + 2u + (size_t)rec * mid;
            const uint16_t second = rd16(f, r);
            if (second < right) lo = mid + 1u;
            else if (second > right) hi = mid;
            else {
                *out = (vf1 & 4u) ? rds16(f, r + 2u + xadv) : 0;
                return true;
            }
        }
        return false;
    }
    if (fmt == 2) {
        const uint32_t c1 = class_of(f, st + rd16(f, st + 8u), left), c2 = class_of(f, st + rd16(f, st + 10u), right);
        const uint16_t n1 = rd16(f, st + 12u), n2 = rd16(f, st + 14u);
        if (c1 >= n1 || c2 >= n2) return false;
        const size_t r = (size_t)st + 16u + ((size_t)c1 * n2 + c2) * (size1 + size2);
        *out = (vf1 & 4u) ? rds16(f, r + xadv) : 0;
        return true;
    }
    return false;
}

static int gpos_kerning(const nhal_ttf_font* f, uint32_t left, uint32_t right) {
    int sum = 0;
    for (int i = 0; i < f->gpos_lookups; ++i) {
        const uint32_t lk = f->gpos_lookup[i];
        const uint16_t type = rd16(f, lk), n = rd16(f, lk + 4u);
        for (uint32_t k = 0; k < n; ++k) { /* erste zutreffende Untertabelle gilt */
            uint32_t st = lk + rd16(f, lk + 6u + 2u * k);
            if (type == 9) { /* Extension */
                if (rd16(f, st) != 1u || rd16(f, st + 2u) != 2u) continue;
                st += rd32(f, st + 4u);
            } else if (type != 2) {
                break;
            }
            int v = 0;
            if (pair_pos(f, st, left, right, &v)) {
                sum += v;
                break;
            }
        }
    }
    return sum;
}

static float tt_kerning(const nhal_ttf_font* f, uint32_t left, uint32_t right, float scale) {
    if (f && f->gpos_lookups) return left < f->num_glyphs && right < f->num_glyphs ? (float)gpos_kerning(f, left, right) * scale : 0.0f;
    if (!f || !f->kern || f->kern_len < 18u || rd16(f, f->kern) != 0 || rd16(f, f->kern + 2u) == 0) return 0.0f;
    const uint32_t st = f->kern + 4u;
    const uint16_t coverage = rd16(f, st + 4u);
    if ((coverage >> 8) != 0 || !(coverage & 1u)) return 0.0f; /* nur Format 0, horizontal */
    uint32_t lo = 0, hi = rd16(f, st + 6u);
    const uint32_t key = (left << 16) | (right & 0xFFFFu);
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        const size_t p = (size_t)st + 14u + 6u * mid;
        const uint32_t k = ((uint32_t)rd16(f, p) << 16) | rd16(f, p + 2u);
        if (k < key) lo = mid + 1u;
        else if (k > key) hi = mid;
        else return (float)rds16(f, p + 4u) * scale;
    }
    return 0.0f;
}

/* ── Rasterung ────────────────────────────────────────────────────────── */

typedef struct raster {
    float* acc; /* w × h + 4 */
    int w, h;
} raster;

typedef struct xform {
    float a, b, c, d, e, f; /* x' = a·x + c·y + e, y' = b·x + d·y + f */
} xform;

static void line_in(raster* r, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;
    float dir = 1.0f;
    if (y0 > y1) {
        float t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
        dir = -1.0f;
    }
    /* NaN oder außerhalb des Puffers (kaputte Schriften): nichts beizutragen */
    const float w = (float)r->w, hh = (float)r->h;
    if (!(y0 < hh) || !(y1 > 0.0f) || !(x0 == x0) || !(x1 == x1)) return;
    x0 = x0 < 0.0f ? 0.0f : x0 > w ? w : x0;
    x1 = x1 < 0.0f ? 0.0f : x1 > w ? w : x1;
    const float dxdy = (x1 - x0) / (y1 - y0);
    if (y0 < 0.0f) { /* oben abschneiden */
        x0 -= y0 * dxdy;
        y0 = 0.0f;
    }
    if (y1 > hh) y1 = hh;
    float x = x0;
    const int ys = (int)floorf_(y0);
    const int ye = (int)ceilf_(y1);
    for (int y = ys; y < ye; ++y) {
        float* row = r->acc + (size_t)y * (size_t)r->w;
        const float top = (float)y > y0 ? (float)y : y0;
        const float bot = (float)(y + 1) < y1 ? (float)(y + 1) : y1;
        const float dy = bot - top;
        float xn = x + dxdy * dy;
        x = x < 0.0f ? 0.0f : x > w ? w : x; /* Rundung darf den Puffer nicht verlassen */
        xn = xn < 0.0f ? 0.0f : xn > w ? w : xn;
        const float d = dy * dir;
        const float xa = x < xn ? x : xn, xb = x < xn ? xn : x;
        const float xa_floor = floorf_(xa);
        const int xai = (int)xa_floor;
        const int xbi = (int)ceilf_(xb);
        if (xbi <= xai + 1) { /* bleibt in einer Pixelspalte */
            const float xm = 0.5f * (x + xn) - xa_floor;
            row[xai] += d - d * xm;
            row[xai + 1] += d * xm;
        } else {
            const float s = 1.0f / (xb - xa);
            const float xaf = xa - xa_floor;
            const float a0 = 0.5f * s * (1.0f - xaf) * (1.0f - xaf);
            const float xbf = xb - (float)xbi + 1.0f;
            const float am = 0.5f * s * xbf * xbf;
            row[xai] += d * a0;
            if (xbi == xai + 2) {
                row[xai + 1] += d * (1.0f - a0 - am);
            } else {
                const float a1 = s * (1.5f - xaf);
                row[xai + 1] += d * (a1 - a0);
                for (int xi = xai + 2; xi < xbi - 1; ++xi) row[xi] += d * s;
                const float a2 = a1 + (float)(xbi - xai - 3) * s;
                row[xbi - 1] += d * (1.0f - a2 - am);
            }
            row[xbi] += d * am;
        }
        x = xn;
    }
}

/* Linie an x = 0 und x = Breite teilen: Teile außerhalb werden zur senkrechten
 * Kante am Rand (für die Pixel im Puffer exakt dieselbe Abdeckung). */
static void line(raster* r, float x0, float y0, float x1, float y1) {
    const float b[2] = { 0.0f, (float)r->w };
    for (int k = 0; k < 2; ++k)
        if ((x0 < b[k] && x1 > b[k]) || (x0 > b[k] && x1 < b[k])) {
            const float ym = y0 + (y1 - y0) * ((b[k] - x0) / (x1 - x0));
            line(r, x0, y0, b[k], ym);
            line(r, b[k], ym, x1, y1);
            return;
        }
    line_in(r, x0, y0, x1, y1);
}

static void quad(raster* r, float x0, float y0, float cx, float cy, float x1, float y1) {
    /* Abweichung ~ |p0 − 2c + p1| / 8 / n²; Ziel ≤ 0,025 Pixel */
    const float dev = absf_(x0 - 2.0f * cx + x1) + absf_(y0 - 2.0f * cy + y1);
    int n = 1;
    while (n < 64 && (float)(n * n) * 0.2f < dev) ++n;
    float px = x0, py = y0;
    for (int i = 1; i <= n; ++i) {
        const float t = (float)i / (float)n, u = 1.0f - t;
        const float qx = u * u * x0 + 2.0f * u * t * cx + t * t * x1;
        const float qy = u * u * y0 + 2.0f * u * t * cy + t * t * y1;
        line(r, px, py, qx, qy);
        px = qx;
        py = qy;
    }
}

static void cubic(raster* r, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3) {
    /* Abweichung ≤ 3/4 · max|zweite Differenz| / n²; Ziel ≤ 0,025 Pixel wie bei quad */
    const float d1 = absf_(x0 - 2.0f * x1 + x2) + absf_(y0 - 2.0f * y1 + y2);
    const float d2 = absf_(x1 - 2.0f * x2 + x3) + absf_(y1 - 2.0f * y2 + y3);
    const float dev = 30.0f * (d1 > d2 ? d1 : d2); /* n² ≥ 30 · max|Δ²| ⇒ ≤ 0,025 px */
    int n = 1;
    while (n < 128 && (float)(n * n) < dev) ++n;
    float px = x0, py = y0;
    for (int i = 1; i <= n; ++i) {
        const float t = (float)i / (float)n, u = 1.0f - t;
        const float a = u * u * u, b = 3.0f * u * u * t, c = 3.0f * u * t * t, d = t * t * t;
        const float qx = a * x0 + b * x1 + c * x2 + d * x3, qy = a * y0 + b * y1 + c * y2 + d * y3;
        line(r, px, py, qx, qy);
        px = qx;
        py = qy;
    }
}

static float f2dot14(const nhal_ttf_font* f, size_t o) { return (float)rds16(f, o) / 16384.0f; }

/* ── glyf: Punkte sammeln (gvar, Punkt-Anbindung) ─────────────────────── */

#define MAX_POINTS (1u << 18)

typedef struct gpts {
    float *x, *y;
    uint8_t* on;
    uint32_t n, cap;
    uint32_t* ends;
    uint32_t nc, ccap;
} gpts;

static void* galloc(size_t bytes) { return bytes ? g_alloc->alloc(g_alloc->user, bytes, 16) : NULL; }
static void gfree(void* p, size_t bytes) {
    if (p) g_alloc->free(g_alloc->user, p, bytes);
}

static void gp_free(gpts* p) {
    gfree(p->x, (size_t)p->cap * sizeof(float));
    gfree(p->y, (size_t)p->cap * sizeof(float));
    gfree(p->on, p->cap);
    gfree(p->ends, (size_t)p->ccap * sizeof(uint32_t));
    memset(p, 0, sizeof *p);
}

/* Platz für weitere pts Punkte und cont Konturen; false = zu viel oder kein Speicher. */
static bool gp_reserve(gpts* p, uint32_t pts, uint32_t cont) {
    if (pts > MAX_POINTS - p->n || cont > MAX_POINTS - p->nc) return false;
    if (p->n + pts > p->cap) {
        uint32_t c = p->cap ? p->cap : 64u;
        while (c < p->n + pts) c *= 2u;
        float* x = (float*)galloc((size_t)c * sizeof(float));
        float* y = (float*)galloc((size_t)c * sizeof(float));
        uint8_t* on = (uint8_t*)galloc(c);
        if (!x || !y || !on) {
            gfree(x, (size_t)c * sizeof(float)), gfree(y, (size_t)c * sizeof(float)), gfree(on, c);
            return false;
        }
        if (p->n) {
            memcpy(x, p->x, p->n * sizeof(float)), memcpy(y, p->y, p->n * sizeof(float)), memcpy(on, p->on, p->n);
        }
        gfree(p->x, (size_t)p->cap * sizeof(float)), gfree(p->y, (size_t)p->cap * sizeof(float)), gfree(p->on, p->cap);
        p->x = x, p->y = y, p->on = on, p->cap = c;
    }
    if (p->nc + cont > p->ccap) {
        uint32_t c = p->ccap ? p->ccap : 16u;
        while (c < p->nc + cont) c *= 2u;
        uint32_t* e = (uint32_t*)galloc((size_t)c * sizeof(uint32_t));
        if (!e) return false;
        if (p->nc) memcpy(e, p->ends, p->nc * sizeof(uint32_t));
        gfree(p->ends, (size_t)p->ccap * sizeof(uint32_t));
        p->ends = e, p->ccap = c;
    }
    return true;
}

/* Gepackte Punktnummern ab *q; count = 0 heißt alle. false = ungültig. */
static bool packed_points(const nhal_ttf_font* f, size_t* q, size_t end, uint16_t* out, uint32_t max, uint32_t* count) {
    uint32_t n = rd8(f, (*q)++);
    if (n & 0x80u) n = ((n & 0x7Fu) << 8) | rd8(f, (*q)++);
    *count = n;
    uint32_t idx = 0, k = 0;
    while (k < n) {
        if (*q >= end) return false;
        const uint8_t c = rd8(f, (*q)++);
        const uint32_t run = (c & 0x7Fu) + 1u;
        for (uint32_t r = 0; r < run && k < n; ++r, ++k) {
            if (c & 0x80u) {
                idx += rd16(f, *q);
                *q += 2u;
            } else {
                idx += rd8(f, (*q)++);
            }
            out[k < max ? k : max - 1u] = (uint16_t)(idx > 0xFFFFu ? 0xFFFFu : idx);
        }
    }
    return n <= max;
}

/* Gepackte Deltas: genau n Werte nach out. */
static bool packed_deltas(const nhal_ttf_font* f, size_t* q, size_t end, float* out, uint32_t n) {
    uint32_t k = 0;
    while (k < n) {
        if (*q >= end) return false;
        const uint8_t c = rd8(f, (*q)++);
        const uint32_t run = (c & 0x3Fu) + 1u;
        for (uint32_t r = 0; r < run && k < n; ++r) {
            if (c & 0x80u) {
                out[k++] = 0.0f;
            } else if (c & 0x40u) {
                out[k++] = (float)rds16(f, *q);
                *q += 2u;
            } else {
                out[k++] = (float)(int8_t)rd8(f, (*q)++);
            }
        }
    }
    return *q <= end;
}

/* Faktor eines Tupels (peak, optional start/end) für die aktuellen Koordinaten. */
static float tuple_scalar(const nhal_ttf_font* f, size_t peak, size_t inter, uint32_t axes) {
    float scalar = 1.0f;
    for (uint32_t a = 0; a < axes; ++a) {
        const int p = rds16(f, peak + 2u * a);
        if (p == 0) continue;
        const int v = a < f->axis_count ? f->coords[a] : 0;
        int lo = p < 0 ? p : 0, hi = p > 0 ? p : 0;
        if (inter) {
            lo = rds16(f, inter + 2u * a);
            hi = rds16(f, inter + 2u * (axes + a));
            if (lo > p || p > hi || (lo < 0 && hi > 0)) continue;
        }
        if (v < lo || v > hi || v == 0) return 0.0f;
        if (v == p) continue;
        scalar *= v < p ? (float)(v - lo) / (float)(p - lo) : (float)(hi - v) / (float)(hi - p);
    }
    return scalar;
}

/* Fehlende Deltas einer Kontur interpolieren (eine Achse): wie in der Spezifikation. */
static void iup_axis(const float* o, float* d, const uint8_t* touched, uint32_t s, uint32_t e) {
    uint32_t first = 0xFFFFFFFFu, cnt = 0;
    for (uint32_t i = s; i <= e; ++i)
        if (touched[i]) {
            if (first == 0xFFFFFFFFu) first = i;
            ++cnt;
        }
    if (!cnt) return;
    if (cnt == 1) {
        for (uint32_t i = s; i <= e; ++i) d[i] = d[first];
        return;
    }
    uint32_t a = first;
    do {
        uint32_t b = a == e ? s : a + 1u;
        while (!touched[b]) b = b == e ? s : b + 1u;
        float c1 = o[a], c2 = o[b], d1 = d[a], d2 = d[b];
        for (uint32_t j = a == e ? s : a + 1u; j != b; j = j == e ? s : j + 1u) {
            if (c1 == c2) {
                d[j] = d1 == d2 ? d1 : 0.0f;
                continue;
            }
            float x1 = c1, x2 = c2, e1 = d1, e2 = d2;
            if (x1 > x2) {
                float t = x1;
                x1 = x2, x2 = t;
                t = e1, e1 = e2, e2 = t;
            }
            const float x = o[j];
            d[j] = x <= x1 ? e1 : x >= x2 ? e2 : e1 + (x - x1) * (e2 - e1) / (x2 - x1);
        }
        a = b;
    } while (a != first);
}

/* gvar-Deltas der Glyphe g für N Punkte (einfach: Punkte + 4 Phantome; zusammengesetzt:
 * Teile + 4). ox/oy/ends: Originalpunkte für die Interpolation (NULL bei Teilen). */
static nhal_status gvar_deltas(const nhal_ttf_font* f, uint32_t g, uint32_t N, const float* ox, const float* oy,
                               const uint32_t* ends, uint32_t ncont, float* dx, float* dy) {
    for (uint32_t i = 0; i < N; ++i) dx[i] = dy[i] = 0.0f;
    const uint32_t gv = f->gvar;
    if (!gv || !f->varied || rd16(f, gv) != 1u || g >= rd16(f, gv + 12u)) return nhal_status_ok();
    const uint32_t axes = rd16(f, gv + 4u), shared = rd16(f, gv + 6u);
    const bool longo = (rd16(f, gv + 14u) & 1u) != 0;
    const size_t arr = (size_t)gv + rd32(f, gv + 16u);
    const size_t o0 = longo ? rd32(f, gv + 20u + 4u * g) : 2u * (size_t)rd16(f, gv + 20u + 2u * g);
    const size_t o1 = longo ? rd32(f, gv + 24u + 4u * g) : 2u * (size_t)rd16(f, gv + 22u + 2u * g);
    if (o1 <= o0 || arr + o1 > f->size || axes > 64u) return nhal_status_ok();
    const size_t data = arr + o0, dend = arr + o1;
    const uint16_t tvc = rd16(f, data);
    size_t hdr = data + 4u, ser = data + rd16(f, data + 2u);
    const size_t bytes = (size_t)N * (4u * sizeof(float) + 2u * sizeof(uint16_t)) + 2u * N;
    uint8_t* mem = (uint8_t*)galloc(bytes);
    if (!mem) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für gvar");
    float* tx = (float*)mem; /* Deltas in der Reihenfolge der Punktliste */
    float* ty = tx + N;
    float* ux = ty + N; /* Deltas je Punktnummer */
    float* uy = ux + N;
    uint16_t* sp = (uint16_t*)(uy + N);
    uint16_t* pp = sp + N;
    uint8_t* touched = (uint8_t*)(pp + N);
    uint32_t sp_count = 0;
    bool ok = true;
    if (tvc & 0x8000u) ok = packed_points(f, &ser, dend, sp, N, &sp_count);
    for (uint32_t t = 0; ok && t < (tvc & 0xFFFu); ++t) {
        const uint16_t size = rd16(f, hdr), ti = rd16(f, hdr + 2u);
        hdr += 4u;
        size_t peak = 0, inter = 0;
        if (ti & 0x8000u) {
            peak = hdr;
            hdr += 2u * axes;
        } else if ((ti & 0xFFFu) < shared) {
            peak = (size_t)gv + rd32(f, gv + 8u) + 2u * axes * (ti & 0xFFFu);
        } else {
            ok = false;
            break;
        }
        if (ti & 0x4000u) {
            inter = hdr;
            hdr += 4u * axes;
        }
        const size_t q0 = ser, next = ser + size;
        ser = next;
        if (next > dend) break;
        const float scalar = tuple_scalar(f, peak, inter, axes);
        if (scalar == 0.0f) continue;
        size_t q = q0;
        const uint16_t* pts = sp;
        uint32_t count = sp_count;
        if (ti & 0x2000u) {
            if (!packed_points(f, &q, next, pp, N, &count)) continue;
            pts = pp;
        } else if (!(tvc & 0x8000u)) {
            count = 0;
        }
        const uint32_t m = count ? count : N;
        if (!packed_deltas(f, &q, next, tx, m) || !packed_deltas(f, &q, next, ty, m)) continue;
        if (!count) {
            for (uint32_t i = 0; i < N; ++i) dx[i] += tx[i] * scalar, dy[i] += ty[i] * scalar;
            continue;
        }
        /* Einzelne Punkte: auf die Punktnummern verteilen, dann den Rest interpolieren */
        memset(touched, 0, N);
        for (uint32_t i = 0; i < N; ++i) ux[i] = uy[i] = 0.0f;
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t i = pts[k];
            if (i >= N) continue;
            ux[i] = tx[k], uy[i] = ty[k];
            touched[i] = 1;
        }
        if (ox && ends) {
            uint32_t s0 = 0;
            for (uint32_t c = 0; c < ncont; ++c) {
                const uint32_t e = ends[c];
                if (e < s0 || e >= N - 4u) break;
                iup_axis(ox, ux, touched, s0, e);
                iup_axis(oy, uy, touched, s0, e);
                s0 = e + 1u;
            }
        }
        for (uint32_t i = 0; i < N; ++i) dx[i] += ux[i] * scalar, dy[i] += uy[i] * scalar;
    }
    gfree(mem, bytes);
    (void)ok; /* kaputte Daten: bis dahin angewandte Tupel bleiben */
    return nhal_status_ok();
}

/* Punkte der Glyphe g (rekursiv) an p anhängen. phantom (optional): Breiten-Änderung aus gvar. */
static nhal_status collect(const nhal_ttf_font* f, uint32_t g, gpts* p, int depth, float* phantom_adv) {
    uint32_t at, len;
    if (phantom_adv) *phantom_adv = 0.0f;
    if (depth > MAX_COMPOSITE_DEPTH || !glyph_range(f, g, &at, &len)) return nhal_status_ok();
    const int contours = rds16(f, at);
    const uint32_t end = at + len;
    if (contours > 0) {
        const uint32_t ends = at + 10u;
        const uint32_t n = (uint32_t)rd16(f, ends + 2u * (uint32_t)(contours - 1)) + 1u;
        if (!gp_reserve(p, n, (uint32_t)contours)) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Glyphe zu groß");
        const uint32_t base = p->n;
        float* xs = p->x + base;
        float* ys = p->y + base;
        uint8_t* fl = p->on + base;
        uint32_t q = ends + 2u * (uint32_t)contours;
        q += 2u + rd16(f, q); /* Hinting-Programm überspringen */
        for (uint32_t i = 0; i < n;) { /* Flags mit Wiederholung */
            const uint8_t flag = rd8(f, q++);
            fl[i++] = flag;
            if (flag & 8u) {
                uint32_t rep = rd8(f, q++);
                while (rep-- && i < n) fl[i++] = flag;
            }
        }
        int32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (fl[i] & 2u) {
                const int32_t dv = rd8(f, q++);
                v += (fl[i] & 16u) ? dv : -dv;
            } else if (!(fl[i] & 16u)) {
                v += rds16(f, q);
                q += 2u;
            }
            xs[i] = (float)v;
        }
        v = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (fl[i] & 4u) {
                const int32_t dv = rd8(f, q++);
                v += (fl[i] & 32u) ? dv : -dv;
            } else if (!(fl[i] & 32u)) {
                v += rds16(f, q);
                q += 2u;
            }
            ys[i] = (float)v;
            fl[i] &= 1u;
        }
        uint32_t nc = 0;
        for (int c = 0; c < contours; ++c) {
            const uint32_t e = rd16(f, ends + 2u * (uint32_t)c);
            if (e >= n || (nc && e < p->ends[p->nc + nc - 1u] - base + 1u)) break;
            p->ends[p->nc + nc++] = base + e;
        }
        if (f->varied && f->gvar) {
            const uint32_t N = n + 4u;
            const size_t bytes = (size_t)N * 2u * sizeof(float) + (size_t)nc * sizeof(uint32_t);
            float* d = (float*)galloc(bytes);
            if (!d) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für gvar");
            uint32_t* le = (uint32_t*)(d + 2u * N);
            for (uint32_t c = 0; c < nc; ++c) le[c] = p->ends[p->nc + c] - base;
            const nhal_status s = gvar_deltas(f, g, N, xs, ys, le, nc, d, d + N);
            if (!s.code) {
                for (uint32_t i = 0; i < n; ++i) xs[i] += d[i], ys[i] += d[N + i];
                if (phantom_adv) *phantom_adv = d[n + 1u] - d[n];
            }
            gfree(d, bytes);
            if (s.code) return s;
        }
        p->n += n;
        p->nc += nc;
        return nhal_status_ok();
    }
    if (contours == 0) return nhal_status_ok();
    /* Zusammengesetzt: erst die Teile zählen (gvar-Deltas verschieben die Teile) */
    uint32_t ncomp = 0;
    {
        uint32_t q = at + 10u;
        uint16_t flags;
        do {
            if (q + 4u > end || ncomp >= 4096u) break;
            flags = rd16(f, q);
            q += 4u + ((flags & 1u) ? 4u : 2u) + ((flags & 8u) ? 2u : (flags & 0x40u) ? 4u : (flags & 0x80u) ? 8u : 0u);
            ++ncomp;
        } while (flags & 0x20u);
    }
    float* cd = NULL;
    const size_t cd_bytes = (size_t)(ncomp + 4u) * 2u * sizeof(float);
    if (f->varied && f->gvar) {
        cd = (float*)galloc(cd_bytes);
        if (!cd) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für gvar");
        const nhal_status s = gvar_deltas(f, g, ncomp + 4u, NULL, NULL, NULL, 0, cd, cd + ncomp + 4u);
        if (s.code) {
            gfree(cd, cd_bytes);
            return s;
        }
        if (phantom_adv) *phantom_adv = cd[ncomp + 1u] - cd[ncomp];
    }
    const uint32_t first = p->n;
    uint32_t q = at + 10u;
    nhal_status st = nhal_status_ok();
    for (uint32_t k = 0; k < ncomp && !st.code; ++k) {
        const uint16_t flags = rd16(f, q), part = rd16(f, q + 2u);
        q += 4u;
        int32_t a1, a2;
        if (flags & 1u) {
            a1 = (flags & 2u) ? rds16(f, q) : rd16(f, q);
            a2 = (flags & 2u) ? rds16(f, q + 2u) : rd16(f, q + 2u);
            q += 4u;
        } else {
            a1 = (flags & 2u) ? (int8_t)rd8(f, q) : rd8(f, q);
            a2 = (flags & 2u) ? (int8_t)rd8(f, q + 1u) : rd8(f, q + 1u);
            q += 2u;
        }
        float ma = 1.0f, mb = 0.0f, mc = 0.0f, md = 1.0f;
        if (flags & 8u) {
            ma = md = f2dot14(f, q);
            q += 2u;
        } else if (flags & 0x40u) {
            ma = f2dot14(f, q);
            md = f2dot14(f, q + 2u);
            q += 4u;
        } else if (flags & 0x80u) {
            ma = f2dot14(f, q);
            mb = f2dot14(f, q + 2u);
            mc = f2dot14(f, q + 4u);
            md = f2dot14(f, q + 6u);
            q += 8u;
        }
        const uint32_t start = p->n;
        st = collect(f, part, p, depth + 1, NULL);
        if (st.code) break;
        for (uint32_t i = start; i < p->n; ++i) {
            const float x = p->x[i], y = p->y[i];
            p->x[i] = ma * x + mc * y;
            p->y[i] = mb * x + md * y;
        }
        float ox = 0.0f, oy = 0.0f;
        if (flags & 2u) {
            ox = (float)a1 + (cd ? cd[k] : 0.0f);
            oy = (float)a2 + (cd ? cd[ncomp + 4u + k] : 0.0f);
        } else if ((uint32_t)a1 < start - first && (uint32_t)a2 < p->n - start) { /* Punkt-Anbindung */
            ox = p->x[first + (uint32_t)a1] - p->x[start + (uint32_t)a2];
            oy = p->y[first + (uint32_t)a1] - p->y[start + (uint32_t)a2];
        }
        for (uint32_t i = start; i < p->n; ++i) p->x[i] += ox, p->y[i] += oy;
    }
    gfree(cd, cd_bytes);
    return st;
}

/* Konturen der gesammelten Punkte (in Schrifteinheiten) mit m rastern. */
static void emit_points(const gpts* p, const xform* m, raster* r) {
    uint32_t s = 0;
    for (uint32_t c = 0; c < p->nc; ++c) {
        const uint32_t e = p->ends[c];
        if (e >= p->n || e < s) break;
        const uint32_t cnt = e - s + 1u;
#define PX(i) (m->a * p->x[i] + m->c * p->y[i] + m->e)
#define PY(i) (m->b * p->x[i] + m->d * p->y[i] + m->f)
        /* Startpunkt: erster Punkt auf der Kurve, sonst Mitte zwischen erstem und letztem */
        float sx, sy;
        uint32_t first, todo;
        if (p->on[s]) {
            sx = PX(s), sy = PY(s);
            first = s + 1u;
            todo = cnt - 1u;
        } else if (p->on[e]) {
            sx = PX(e), sy = PY(e);
            first = s;
            todo = cnt - 1u;
        } else {
            sx = 0.5f * (PX(s) + PX(e));
            sy = 0.5f * (PY(s) + PY(e));
            first = s;
            todo = cnt;
        }
        float px = sx, py = sy, cx = 0.0f, cy = 0.0f;
        bool ctrl = false;
        for (uint32_t k = 0; k < todo; ++k) {
            const uint32_t i = first + k;
            const float x = PX(i), y = PY(i);
            if (p->on[i]) {
                if (ctrl) quad(r, px, py, cx, cy, x, y);
                else line(r, px, py, x, y);
                px = x;
                py = y;
                ctrl = false;
            } else {
                if (ctrl) {
                    const float mx = 0.5f * (cx + x), my = 0.5f * (cy + y);
                    quad(r, px, py, cx, cy, mx, my);
                    px = mx;
                    py = my;
                }
                cx = x;
                cy = y;
                ctrl = true;
            }
        }
#undef PX
#undef PY
        if (ctrl) quad(r, px, py, cx, cy, sx, sy);
        else line(r, px, py, sx, sy);
        s = e + 1u;
    }
}

static nhal_status outline(const nhal_ttf_font* f, uint32_t g, const xform* m, raster* r, int depth) {
    gpts p;
    memset(&p, 0, sizeof p);
    const nhal_status s = collect(f, g, &p, depth, NULL);
    if (!s.code) emit_points(&p, m, r);
    gp_free(&p);
    return s;
}

/* Kontrollpunkt-Grenzen der (variierten) glyf-Glyphe; false = leer. */
static bool glyf_points_bounds(const nhal_ttf_font* f, uint32_t g, float* x0, float* y0, float* x1, float* y1) {
    gpts p;
    memset(&p, 0, sizeof p);
    bool any = false;
    if (!collect(f, g, &p, 0, NULL).code && p.n) {
        *x0 = *x1 = p.x[0], *y0 = *y1 = p.y[0];
        for (uint32_t i = 1; i < p.n; ++i) {
            *x0 = p.x[i] < *x0 ? p.x[i] : *x0, *x1 = p.x[i] > *x1 ? p.x[i] : *x1;
            *y0 = p.y[i] < *y0 ? p.y[i] : *y0, *y1 = p.y[i] > *y1 ? p.y[i] : *y1;
        }
        any = true;
    }
    gp_free(&p);
    return any;
}

/* Breiten-Änderung aus den Phantompunkten von gvar (ohne HVAR). */
static float gvar_advance(const nhal_ttf_font* f, uint32_t g) {
    gpts p;
    memset(&p, 0, sizeof p);
    float adv = 0.0f;
    if (collect(f, g, &p, 0, &adv).code) adv = 0.0f;
    gp_free(&p);
    return adv;
}

/* ── CFF: Type-2-Charstrings ──────────────────────────────────────────── */

/* Stift: rastert (r != NULL) oder sammelt nur die Grenzen in Schrifteinheiten. */
typedef struct pen {
    raster* r;
    xform m;
    bool any;
    float bx0, by0, bx1, by1; /* Grenzen */
    float x, y, sx, sy;       /* aktueller Punkt, Anfang der Kontur */
    bool open;
} pen;

static void pen_point(pen* p, float x, float y) {
    if (!p->any) {
        p->bx0 = p->bx1 = x;
        p->by0 = p->by1 = y;
        p->any = true;
    }
    p->bx0 = x < p->bx0 ? x : p->bx0;
    p->bx1 = x > p->bx1 ? x : p->bx1;
    p->by0 = y < p->by0 ? y : p->by0;
    p->by1 = y > p->by1 ? y : p->by1;
}

static float sqrtf_(float v) {
    if (v <= 0.0f) return 0.0f;
    float r = v > 1.0f ? v : 1.0f;
    for (int i = 0; i < 30; ++i) r = 0.5f * (r + v / r);
    return r;
}

/* Extrema einer kubischen Kurve je Achse (Nullstellen der Ableitung in (0, 1)). */
static void cubic_extrema(pen* p, const float* x, const float* y) {
    for (int axis = 0; axis < 2; ++axis) {
        const float* v = axis == 0 ? x : y;
        const float a = -v[0] + 3.0f * v[1] - 3.0f * v[2] + v[3];
        const float b = 2.0f * (v[0] - 2.0f * v[1] + v[2]);
        const float c = v[1] - v[0];
        float t[2];
        int n = 0;
        if (absf_(a) < 1e-6f) {
            if (absf_(b) > 1e-6f) t[n++] = -c / b;
        } else {
            const float disc = b * b - 4.0f * a * c;
            if (disc >= 0.0f) {
                const float s = sqrtf_(disc);
                t[n++] = (-b + s) / (2.0f * a);
                t[n++] = (-b - s) / (2.0f * a);
            }
        }
        for (int i = 0; i < n; ++i) {
            if (!(t[i] > 0.0f && t[i] < 1.0f)) continue;
            const float u = 1.0f - t[i], tt = t[i];
            const float k0 = u * u * u, k1 = 3.0f * u * u * tt, k2 = 3.0f * u * tt * tt, k3 = tt * tt * tt;
            pen_point(p, k0 * x[0] + k1 * x[1] + k2 * x[2] + k3 * x[3], k0 * y[0] + k1 * y[1] + k2 * y[2] + k3 * y[3]);
        }
    }
}

static void pen_line(pen* p, float x, float y) {
    if (p->r) {
        const xform* m = &p->m;
        line(p->r, m->a * p->x + m->c * p->y + m->e, m->b * p->x + m->d * p->y + m->f, m->a * x + m->c * y + m->e,
             m->b * x + m->d * y + m->f);
    } else {
        pen_point(p, p->x, p->y);
        pen_point(p, x, y);
    }
    p->x = x;
    p->y = y;
}

static void pen_cubic(pen* p, float x1, float y1, float x2, float y2, float x3, float y3) {
    if (p->r) {
        const xform* m = &p->m;
        cubic(p->r, m->a * p->x + m->c * p->y + m->e, m->b * p->x + m->d * p->y + m->f, m->a * x1 + m->c * y1 + m->e,
              m->b * x1 + m->d * y1 + m->f, m->a * x2 + m->c * y2 + m->e, m->b * x2 + m->d * y2 + m->f,
              m->a * x3 + m->c * y3 + m->e, m->b * x3 + m->d * y3 + m->f);
    } else {
        const float xs[4] = { p->x, x1, x2, x3 }, ys[4] = { p->y, y1, y2, y3 };
        pen_point(p, p->x, p->y);
        pen_point(p, x3, y3);
        cubic_extrema(p, xs, ys);
    }
    p->x = x3;
    p->y = y3;
}

static void pen_close(pen* p) {
    if (p->open && (p->x != p->sx || p->y != p->sy)) pen_line(p, p->sx, p->sy);
    p->open = false;
}

static void pen_move(pen* p, float x, float y) {
    pen_close(p);
    p->x = p->sx = x;
    p->y = p->sy = y;
    p->open = true;
}

typedef struct charstring {
    const nhal_ttf_font* f;
    pen* p;
    float st[CS_STACK];
    int sp;
    int stems;
    bool width_done, ended;
    uint32_t ops;
    uint32_t lsubrs;
    uint32_t vsindex;      /* CFF2 */
    int32_t scal_for;      /* vsindex, für das scal gilt; −1 = keins */
    uint32_t regions;
    float scal[MAX_REGIONS];
} charstring;

/* Faktoren der Regionen von ItemVariationData vsindex; false = ungültig. */
static bool blend_scalars(charstring* c) {
    if (c->scal_for == (int32_t)c->vsindex) return true;
    const nhal_ttf_font* f = c->f;
    const uint32_t d = var_data(f, f->vstore, c->vsindex);
    if (!d) return false;
    const uint32_t n = rd16(f, d + 4u);
    if (n > MAX_REGIONS) return false;
    for (uint32_t j = 0; j < n; ++j)
        c->scal[j] = f->varied ? region_scalar(f, f->vstore, rd16(f, (size_t)d + 6u + 2u * j)) : 0.0f;
    c->regions = n;
    c->scal_for = (int32_t)c->vsindex;
    return true;
}

static int32_t subr_bias(uint32_t count) { return count < 1240u ? 107 : count < 33900u ? 1131 : 32768; }

/* Breite vor dem ersten Stapel leerenden Operator: genau dann, wenn ein Argument zu viel da ist. */
static int take_width(charstring* c, bool extra) {
    const int skip = !c->width_done && extra && !c->f->cff2 ? 1 : 0; /* CFF2 kennt keine Breite */
    c->width_done = true;
    return skip;
}

static void rcurve(charstring* c, float dx1, float dy1, float dx2, float dy2, float dx3, float dy3) {
    pen* p = c->p;
    const float x1 = p->x + dx1, y1 = p->y + dy1, x2 = x1 + dx2, y2 = y1 + dy2;
    pen_cubic(p, x1, y1, x2, y2, x2 + dx3, y2 + dy3);
}

static void run_charstring(charstring* c, uint32_t at, uint32_t len, int depth) {
    const nhal_ttf_font* f = c->f;
    pen* p = c->p;
    float* s = c->st;
    size_t i = at;
    const size_t end = (size_t)at + len;
    while (i < end && !c->ended) {
        if (++c->ops > CFF_MAX_OPS) {
            c->ended = true;
            return;
        }
        const uint8_t b = rd8(f, i);
        /* Zahlen */
        if (b >= 32 || b == 28) {
            float v;
            if (b == 28) {
                v = (float)(int16_t)rd16(f, i + 1u);
                i += 3;
            } else if (b <= 246) {
                v = (float)b - 139.0f;
                i += 1;
            } else if (b <= 250) {
                v = (float)((b - 247) * 256 + rd8(f, i + 1u) + 108);
                i += 2;
            } else if (b <= 254) {
                v = (float)(-(b - 251) * 256 - rd8(f, i + 1u) - 108);
                i += 2;
            } else {
                v = (float)(int32_t)rd32(f, i + 1u) / 65536.0f;
                i += 5;
            }
            if (c->sp < (f->cff2 ? CS_STACK : CFF_STACK)) s[c->sp++] = v;
            continue;
        }
        ++i;
        int k = 0;
        const int n = c->sp;
        if (f->cff2 && b == 16) { /* blend: n Werte + n·k Deltas + n → n Werte */
            if (n < 1 || !blend_scalars(c)) {
                c->ended = true;
                return;
            }
            const int cnt = (int)s[n - 1], kk = (int)c->regions;
            if (cnt < 0 || (long)cnt * (kk + 1) > n - 1) {
                c->ended = true;
                return;
            }
            const int base = n - 1 - cnt * (kk + 1);
            for (int q = 0; q < cnt; ++q) {
                float v = s[base + q];
                for (int r = 0; r < kk; ++r) v += s[base + cnt + q * kk + r] * c->scal[r];
                s[base + q] = v;
            }
            c->sp = base + cnt;
            continue;
        }
        if (f->cff2 && b == 15) { /* vsindex */
            if (n >= 1 && s[n - 1] >= 0.0f && s[n - 1] < 65536.0f) c->vsindex = (uint32_t)s[n - 1];
            c->sp = 0;
            continue;
        }
        switch (b) {
            case 1: case 3: case 18: case 23: /* hstem, vstem, hstemhm, vstemhm */
                k = take_width(c, n & 1);
                c->stems += (n - k) / 2;
                break;
            case 19: case 20: /* hintmask, cntrmask (davor: implizite vstem) */
                k = take_width(c, n & 1);
                c->stems += (n - k) / 2;
                i += (size_t)(c->stems + 7) / 8u;
                break;
            case 21: /* rmoveto */
                k = take_width(c, n > 2);
                if (n - k >= 2) pen_move(p, p->x + s[k], p->y + s[k + 1]);
                break;
            case 22: /* hmoveto */
                k = take_width(c, n > 1);
                if (n - k >= 1) pen_move(p, p->x + s[k], p->y);
                break;
            case 4: /* vmoveto */
                k = take_width(c, n > 1);
                if (n - k >= 1) pen_move(p, p->x, p->y + s[k]);
                break;
            case 5: /* rlineto */
                for (; k + 1 < n; k += 2) pen_line(p, p->x + s[k], p->y + s[k + 1]);
                break;
            case 6: case 7: { /* hlineto, vlineto: abwechselnd */
                bool horizontal = b == 6;
                for (; k < n; ++k, horizontal = !horizontal) {
                    if (horizontal) pen_line(p, p->x + s[k], p->y);
                    else pen_line(p, p->x, p->y + s[k]);
                }
                break;
            }
            case 8: /* rrcurveto */
                for (; k + 5 < n; k += 6) rcurve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]);
                break;
            case 24: /* rcurveline */
                for (; k + 5 < n - 2; k += 6) rcurve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]);
                if (k + 1 < n) pen_line(p, p->x + s[k], p->y + s[k + 1]);
                break;
            case 25: /* rlinecurve */
                for (; k + 1 < n - 6; k += 2) pen_line(p, p->x + s[k], p->y + s[k + 1]);
                if (k + 5 < n) rcurve(c, s[k], s[k + 1], s[k + 2], s[k + 3], s[k + 4], s[k + 5]);
                break;
            case 26: { /* vvcurveto */
                float dx1 = 0.0f;
                if (n & 1) dx1 = s[k++];
                for (; k + 3 < n; k += 4, dx1 = 0.0f) rcurve(c, dx1, s[k], s[k + 1], s[k + 2], 0.0f, s[k + 3]);
                break;
            }
            case 27: { /* hhcurveto */
                float dy1 = 0.0f;
                if (n & 1) dy1 = s[k++];
                for (; k + 3 < n; k += 4, dy1 = 0.0f) rcurve(c, s[k], dy1, s[k + 1], s[k + 2], s[k + 3], 0.0f);
                break;
            }
            case 30: case 31: { /* vhcurveto, hvcurveto: abwechselnd, letzte Kurve mit optionalem 5. Wert */
                bool horizontal = b == 31;
                for (; k + 3 < n; k += 4, horizontal = !horizontal) {
                    const float last = n - k == 5 ? s[k + 4] : 0.0f;
                    if (horizontal) rcurve(c, s[k], 0.0f, s[k + 1], s[k + 2], last, s[k + 3]);
                    else rcurve(c, 0.0f, s[k], s[k + 1], s[k + 2], s[k + 3], last);
                }
                break;
            }
            case 10: case 29: { /* callsubr, callgsubr */
                if (n < 1 || depth >= CFF_MAX_DEPTH) {
                    c->ended = true;
                    return;
                }
                const uint32_t idx = b == 10 ? c->lsubrs : f->gsubr_index;
                const int32_t num = (int32_t)s[--c->sp] + subr_bias(idx ? idx_count(f, idx) : 0u);
                uint32_t sa, sl;
                if (num < 0 || !idx_item(f, idx, (uint32_t)num, &sa, &sl)) {
                    c->ended = true;
                    return;
                }
                run_charstring(c, sa, sl, depth + 1);
                continue; /* Stapel bleibt für den Aufrufer */
            }
            case 11: /* return */
                return;
            case 14: /* endchar (seac-Form mit 4 Argumenten wird ohne Akzent gezeichnet) */
                take_width(c, n == 1 || n == 5);
                pen_close(p);
                c->ended = true;
                return;
            case 12: {
                const uint8_t e = rd8(f, i++);
                if (e == 35 && n >= 13) { /* flex */
                    rcurve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
                    rcurve(c, s[6], s[7], s[8], s[9], s[10], s[11]);
                } else if (e == 34 && n >= 7) { /* hflex */
                    const float y0 = p->y;
                    rcurve(c, s[0], 0.0f, s[1], s[2], s[3], 0.0f);
                    rcurve(c, s[4], 0.0f, s[5], y0 - p->y, s[6], 0.0f);
                } else if (e == 36 && n >= 9) { /* hflex1 */
                    const float y0 = p->y;
                    rcurve(c, s[0], s[1], s[2], s[3], s[4], 0.0f);
                    const float y5 = p->y + s[7];
                    rcurve(c, s[5], 0.0f, s[6], s[7], s[8], y0 - y5);
                } else if (e == 37 && n >= 11) { /* flex1 */
                    float dx = 0.0f, dy = 0.0f;
                    for (int q = 0; q < 10; q += 2) dx += s[q], dy += s[q + 1];
                    /* letzter Punkt: d6 auf der Hauptachse, auf der anderen zurück zum Anfang */
                    const bool horiz = absf_(dx) > absf_(dy);
                    rcurve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
                    rcurve(c, s[6], s[7], s[8], s[9], horiz ? s[10] : -dx, horiz ? -dy : s[10]);
                }
                break; /* Rechenoperatoren (veraltet): Stapel leeren */
            }
            default: break;
        }
        c->sp = 0;
    }
}

static void cff_outline(const nhal_ttf_font* f, uint32_t g, pen* p) {
    uint32_t at, len;
    if (g >= f->num_glyphs || !idx_item(f, f->cs_index, g, &at, &len)) return;
    charstring c;
    memset(&c, 0, sizeof c);
    c.f = f;
    c.p = p;
    c.lsubrs = local_subrs(f, g, &c.vsindex);
    c.scal_for = -1;
    run_charstring(&c, at, len, 0);
    pen_close(p);
}

/* Grenzen in Schrifteinheiten; false = leere Glyphe. */
static bool cff_bounds(const nhal_ttf_font* f, uint32_t g, float* x0, float* y0, float* x1, float* y1) {
    pen p;
    memset(&p, 0, sizeof p);
    cff_outline(f, g, &p);
    if (!p.any || !(p.bx1 - p.bx0 < 1e7f) || !(p.by1 - p.by0 < 1e7f)) return false;
    *x0 = p.bx0, *y0 = p.by0, *x1 = p.bx1, *y1 = p.by1;
    return true;
}

static nhal_status tt_rasterize(const nhal_ttf_font* f, uint32_t g, float scale, uint8_t* dst, uint32_t width,
                                uint32_t height, uint32_t stride) {
    nhal_ttf_glyph_info gi;
    nhal_status s = tt_glyph_info(f, g, scale, &gi);
    if (s.code != NHAL_OK) return s;
    if (!dst && width && height) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "dst ist NULL");
    if (stride < width) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "stride < width");
    /* Puffer nur so groß wie der sichtbare Teil (kaputte Schriften melden
     * riesige Boxen; abgeschnittene Kanten bleiben exakt, siehe line) */
    int w = gi.x1 - gi.x0, h = gi.y1 - gi.y0;
    for (uint32_t y = 0; y < height; ++y) memset(dst + (size_t)y * stride, 0, width);
    if (w <= 0 || h <= 0 || !width || !height) return nhal_status_ok();
    if ((uint32_t)w > width) w = (int)width;
    if ((uint32_t)h > height) h = (int)height;
    const size_t bytes = ((size_t)w * (size_t)h + 4u) * sizeof(float);
    float* acc = (float*)g_alloc->alloc(g_alloc->user, bytes, _Alignof(float));
    if (!acc) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher zum Rastern");
    memset(acc, 0, bytes);
    raster r = { acc, w, h };
    /* Schrifteinheiten → Pixel im Puffer: y kippen, Ursprung auf (x0, y0) */
    const xform m = { scale, 0.0f, 0.0f, -scale, -(float)gi.x0, -(float)gi.y0 };
    if (f->is_cff) {
        pen p;
        memset(&p, 0, sizeof p);
        p.r = &r;
        p.m = m;
        cff_outline(f, g, &p);
    } else {
        s = outline(f, g, &m, &r, 0);
    }
    if (s.code == NHAL_OK) {
        float sum = 0.0f;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                sum += acc[(size_t)y * (size_t)w + (size_t)x];
                if ((uint32_t)x >= width || (uint32_t)y >= height) continue;
                float a = absf_(sum);
                a = a > 1.0f ? 1.0f : a;
                dst[(size_t)y * stride + (size_t)x] = (uint8_t)(a * 255.0f + 0.5f);
            }
        }
    }
    g_alloc->free(g_alloc->user, acc, bytes);
    return s;
}

/* ── Atlas ────────────────────────────────────────────────────────────── */

static uint32_t default_cp(uint32_t i) {
    if (i < 95u) return 32u + i;          /* ASCII */
    if (i < 95u + 96u) return 160u + (i - 95u); /* Latin-1 */
    return 0x20ACu;                       /* € */
}

static nhal_status tt_bake(const nhal_ttf_font* f, const nhal_ttf_bake_desc* d, nhal_ttf_bake_result* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!f || !d || !out || !d->atlas_rgba || !d->atlas_width || !d->atlas_height || !d->glyphs ||
        d->pixel_height <= 0.0f)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schrift, Atlas, glyphs oder pixel_height fehlt");
    if (d->atlas_width > 16384u || d->atlas_height > 16384u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Atlas größer als 16384");
    const float scale = tt_scale_for_pixel_height(f, d->pixel_height);
    const float ascent = (float)f->ascent * scale;
    const uint32_t count = d->codepoints ? d->codepoint_count : 95u + 96u + 1u;
    const uint32_t aw = d->atlas_width, ah = d->atlas_height;
    memset(d->atlas_rgba, 0, (size_t)aw * ah * 4u);
    for (size_t i = 0; i < (size_t)aw * ah; ++i) { /* weiß, Alpha 0 */
        d->atlas_rgba[i * 4u] = d->atlas_rgba[i * 4u + 1u] = d->atlas_rgba[i * 4u + 2u] = 255u;
    }
    uint8_t* tmp = NULL;
    size_t tmp_bytes = 0;
    uint32_t pen_x = 1, pen_y = 1, shelf = 0;
    nhal_status s = nhal_status_ok();
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t cp = d->codepoints ? d->codepoints[i] : default_cp(i);
        const uint32_t g = tt_glyph_index(f, cp);
        if (!g) continue;
        nhal_ttf_glyph_info gi;
        s = tt_glyph_info(f, g, scale, &gi);
        if (s.code != NHAL_OK) break;
        if (out->glyph_count >= d->glyph_capacity) {
            s = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "glyph_capacity reicht nicht");
            break;
        }
        const uint32_t w = (uint32_t)(gi.x1 - gi.x0), h = (uint32_t)(gi.y1 - gi.y0);
        if (pen_x + w + 1u > aw) { /* neue Zeile im Atlas */
            pen_x = 1;
            pen_y += shelf + 1u;
            shelf = 0;
        }
        if (w + 2u > aw || pen_y + h + 1u > ah) {
            s = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Atlas zu klein");
            break;
        }
        if (w && h) {
            if ((size_t)w * h > tmp_bytes) {
                if (tmp) g_alloc->free(g_alloc->user, tmp, tmp_bytes);
                tmp_bytes = (size_t)w * h;
                tmp = (uint8_t*)g_alloc->alloc(g_alloc->user, tmp_bytes, 1u);
                if (!tmp) {
                    tmp_bytes = 0;
                    s = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher zum Rastern");
                    break;
                }
            }
            s = tt_rasterize(f, g, scale, tmp, w, h, w);
            if (s.code != NHAL_OK) break;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    d->atlas_rgba[(((size_t)pen_y + y) * aw + pen_x + x) * 4u + 3u] = tmp[(size_t)y * w + x];
        }
        nhal_gfx2d_glyph* o = &d->glyphs[out->glyph_count++];
        o->codepoint = cp;
        o->x = (uint16_t)pen_x;
        o->y = (uint16_t)pen_y;
        o->w = (uint16_t)w;
        o->h = (uint16_t)h;
        o->offset_x = (int16_t)gi.x0;
        o->offset_y = (int16_t)((int32_t)floorf_(ascent + 0.5f) + gi.y0);
        o->advance = (uint16_t)(gi.advance + 0.5f);
        if (w) pen_x += w + 1u;
        if (h > shelf) shelf = h;
        out->used_height = pen_y + shelf + 1u;
    }
    if (tmp) g_alloc->free(g_alloc->user, tmp, tmp_bytes);
    out->line_height = (uint32_t)ceilf_((float)(f->ascent - f->descent + f->line_gap) * scale);
    return s;
}

/* ── Feature ──────────────────────────────────────────────────────────── */

/* ── Shaping über GSUB ─────────────────────────────────────────────────── */

#define SHAPE_MAX_LOOKUPS 256
#define SHAPE_MAX_DEPTH 8
#define SHAPE_MAX_SEQ 64

/* Feature-Masken: Bit 0 = Lookup gilt überall; Verbindungsformen (Arabisch
 * usw.) und die indischen Features, die nur auf bestimmte Glyphen wirken. */
enum {
    MASK_GLOBAL = 1u << 0,
    FORM_ISOL = 1u << 1,
    FORM_FINA = 1u << 2,
    FORM_FIN2 = 1u << 3,
    FORM_FIN3 = 1u << 4,
    FORM_MEDI = 1u << 5,
    FORM_MED2 = 1u << 6,
    FORM_INIT = 1u << 7,
    IND_RPHF = 1u << 8,
    IND_PREF = 1u << 9,
    IND_BLWF = 1u << 10,
    IND_ABVF = 1u << 11,
    IND_HALF = 1u << 12,
    IND_PSTF = 1u << 13,
    IND_INIT = 1u << 14,
    KH_CFAR = IND_HALF, /* Khmer hat kein half, das Bit trägt cfar */
    FORM_ALL = FORM_ISOL | FORM_FINA | FORM_FIN2 | FORM_FIN3 | FORM_MEDI | FORM_MED2 | FORM_INIT,
};

/* Zusatzdaten je Glyphe (nur bei unsichtbaren Zeichen, Verbindungs- und
 * indischen Schriften). */
/* GP_NOCLASS: eingefügter Dotted Circle, ohne Glyphenklasse bis zur ersten
 * Ersetzung (wie HarfBuzz: wird nie als Basis übersprungen). */
/* GP_COMPONENT: zweite oder spätere Glyphe einer Mehrfach-Ersetzung. */
enum { GP_IGNORABLE = 1, GP_SUBST = 2, GP_LIGATED = 4, GP_MULTIPLIED = 8, GP_WORD = 16, GP_MARK = 32, GP_NOCLASS = 64,
       GP_COMPONENT = 128 };
typedef struct gaux {
    uint32_t syl;     /* Silbe (1 …; 0 = keine) */
    uint16_t mask;    /* Feature-Maske der Glyphe (Formen, indische Features) */
    uint8_t props;    /* GP_*: unsichtbar, ersetzt, Ligatur, vervielfacht, Wortzeichen */
    uint8_t cat, pos; /* indische Kategorie und Position */
    uint8_t stype;    /* Silbenart */
    uint8_t ign;      /* IGN_*: Art des unsichtbaren Zeichens (für das Überspringen beim Abgleich) */
} gaux;

/* Unsichtbare Zeichen beim Abgleich (wie HarfBuzz): ZWNJ und ZWJ je nach
 * Feature, versteckte (CGJ, mongolische Varianten, Tags) nie. */
enum { IGN_NONE, IGN_PLAIN, IGN_ZWNJ, IGN_ZWJ, IGN_HIDDEN };

static uint8_t ignorable_kind(uint32_t u) {
    if (u == 0x200Cu) return IGN_ZWNJ;
    if (u == 0x200Du) return IGN_ZWJ;
    if (u == 0x034Fu || (u >= 0x180Bu && u <= 0x180Du) || u == 0x180Fu || (u >= 0xE0020u && u <= 0xE007Fu))
        return IGN_HIDDEN;
    return IGN_PLAIN;
}

typedef struct shaper {
    const nhal_ttf_font* f;
    uint32_t* g;
    uint32_t* cl;  /* NULL = ohne Cluster */
    gaux* aux;     /* NULL = ohne Zusatzdaten */
    uint32_t cur_syl;  /* > 0: Abgleich nur innerhalb dieser Silbe */
    uint16_t cur_mask; /* Maske des laufenden Lookups (Ligatur-Bestandteile) */
    uint8_t manual;    /* MANUAL_*: Joiner beim Abgleich nicht von selbst überspringen */
    uint32_t n, cap;
    uint32_t lookups; /* Anfang der LookupList */
    uint32_t budget;  /* Schutz vor Endlosschleifen in kaputten Schriften */
    bool overflow;
} shaper;

static uint32_t gdef_class(const nhal_ttf_font* f, uint32_t g) {
    if (!f->gdef || !rd16(f, f->gdef + 4u)) return 0;
    return class_of(f, f->gdef + rd16(f, f->gdef + 4u), g);
}

/* Lookup-Flag: soll die Glyphe übersprungen werden? */
static bool has_glyph_classes(const nhal_ttf_font* f) { return f->gdef && rd16(f, f->gdef + 4u); }

/* Glyphenklasse: aus GDEF, sonst wie HarfBuzz aus Unicode (Mn = Mark,
 * Ligatur nach einer Ersetzung, sonst Basis). */
static uint32_t glyph_class_at(const shaper* s, uint32_t i) {
    if (s->aux && (s->aux[i].props & (GP_NOCLASS | GP_SUBST)) == GP_NOCLASS) return 0;
    if (has_glyph_classes(s->f)) return gdef_class(s->f, s->g[i]);
    if (!s->aux) return 0;
    const uint8_t p = s->aux[i].props;
    return (p & GP_MARK) ? 3u : (p & GP_LIGATED) ? 2u : 1u;
}

static bool skip_glyph(const shaper* s, uint32_t lookup, uint32_t i) {
    const uint16_t flag = rd16(s->f, lookup + 2u);
    if (!(flag & 0xFF1Eu)) return false;
    const uint32_t g = s->g[i];
    const uint32_t c = glyph_class_at(s, i);
    if (((flag & 2u) && c == 1) || ((flag & 4u) && c == 2) || ((flag & 8u) && c == 3)) return true;
    if (c != 3 || !s->f->gdef) return false;
    const nhal_ttf_font* f = s->f;
    if ((flag & 0xFF00u) && rd16(f, f->gdef + 10u) &&
        class_of(f, f->gdef + rd16(f, f->gdef + 10u), g) != (uint32_t)(flag >> 8))
        return true;
    if ((flag & 0x10u) && rd16(f, f->gdef + 2u) >= 2u && rd16(f, f->gdef + 12u)) { /* Mark-Filter (GDEF 1.2) */
        const uint32_t sets = f->gdef + rd16(f, f->gdef + 12u);
        const uint16_t idx = rd16(f, lookup + 6u + 2u * rd16(f, lookup + 4u));
        if (idx >= rd16(f, sets + 2u)) return true;
        return coverage_index(f, sets + rd32(f, sets + 4u + 4u * idx), g) < 0;
    }
    return false;
}

enum { MANUAL_ZWJ = 1, MANUAL_ZWNJ = 2 };

/* Was an einer Stelle erwartet wird: Glyphe, Klasse oder Coverage (siehe seq_match). */
typedef struct seq_want {
    int kind;
    uint32_t data, value_at;
} seq_want;

static bool seq_match(const nhal_ttf_font* f, int kind, uint32_t data, uint32_t value_at, uint32_t g);

/* Nächste passende Glyphe in Richtung dir wie der Abgleich von HarfBuzz:
 * Lookup-Flags überspringen immer; unsichtbare Zeichen werden übersprungen,
 * wenn sie nicht selbst passen (ZWJ im Kontext immer, sonst nur ohne
 * MANUAL_ZWJ; ZWNJ nur im Kontext ohne MANUAL_ZWNJ). Eingabe (context =
 * false) muss die Maske des Lookups tragen; mit Silbenbindung zählt nur die
 * eigene Silbe. -1 = keine. */
static int32_t seek(const shaper* s, uint32_t lookup, int32_t i, int dir, bool context, const seq_want* w) {
    for (i += dir; i >= 0 && (uint32_t)i < s->n; i += dir) {
        if (skip_glyph(s, lookup, (uint32_t)i)) continue;
        const gaux* a = s->aux ? &s->aux[i] : NULL;
        const uint8_t ig = a ? a->ign : IGN_NONE;
        const bool maybe = ig != IGN_NONE && ig != IGN_HIDDEN &&
                           (ig != IGN_ZWNJ || (context && !(s->manual & MANUAL_ZWNJ))) &&
                           (ig != IGN_ZWJ || context || !(s->manual & MANUAL_ZWJ));
        bool ok = true;
        if (a && !context && !(s->cur_mask & MASK_GLOBAL) && !(a->mask & s->cur_mask)) ok = false;
        if (a && s->cur_syl && a->syl != s->cur_syl) ok = false;
        if (ok) ok = seq_match(s->f, w->kind, w->data, w->value_at, s->g[i]);
        if (ok) return i;
        if (!maybe) return -1;
    }
    return -1;
}

/* Ersetzt count Glyphen ab at durch k neue (Cluster von at). */
static bool splice(shaper* s, uint32_t at, uint32_t count, const uint32_t* repl, uint32_t k) {
    if (s->n - count + k > s->cap) {
        s->overflow = true;
        return false;
    }
    const uint32_t cl = s->cl ? s->cl[at] : 0;
    gaux a;
    memset(&a, 0, sizeof a);
    if (s->aux && at < s->n) a = s->aux[at];
    a.props |= (uint8_t)(GP_SUBST | (k > 1u ? GP_MULTIPLIED : 0u));
    const uint32_t tail = s->n - at - count;
    memmove(s->g + at + k, s->g + at + count, tail * sizeof *s->g);
    if (s->cl) memmove(s->cl + at + k, s->cl + at + count, tail * sizeof *s->cl);
    if (s->aux) memmove(s->aux + at + k, s->aux + at + count, tail * sizeof *s->aux);
    for (uint32_t j = 0; j < k; ++j) {
        s->g[at + j] = repl[j];
        if (s->cl) s->cl[at + j] = cl;
        if (s->aux) { /* neue Glyphen erben Maske, Silbe und Kategorie */
            s->aux[at + j] = a;
            if (k > 1u && j) s->aux[at + j].props |= GP_COMPONENT;
            else if (k > 1u) s->aux[at + j].props &= (uint8_t)~GP_COMPONENT;
        }
    }
    s->n = s->n - count + k;
    return true;
}

static void remove_at(shaper* s, uint32_t at) { splice(s, at, 1, NULL, 0); }

/* Cluster in [a, b) auf den kleinsten setzen; wie HarfBuzz auch die Nachbarn,
 * die den Cluster des Randes teilen (sonst wäre die Folge nicht monoton). */
static void merge_clusters(shaper* s, uint32_t a, uint32_t b) {
    if (!s->cl || a + 1u >= b || b > s->n) return;
    uint32_t m = s->cl[a];
    for (uint32_t i = a; i < b; ++i) m = s->cl[i] < m ? s->cl[i] : m;
    if (m != s->cl[b - 1u])
        while (b < s->n && s->cl[b - 1u] == s->cl[b]) ++b;
    if (m != s->cl[a])
        while (a > 0 && s->cl[a - 1u] == s->cl[a]) --a;
    for (uint32_t i = a; i < b; ++i) s->cl[i] = m;
}

/* Wert k einer Folge passt? kind 1 = Glyphe, 2 = Klasse (data = ClassDef), 3 = Coverage (data = Basis). */
static bool seq_match(const nhal_ttf_font* f, int kind, uint32_t data, uint32_t value_at, uint32_t g) {
    const uint16_t v = rd16(f, value_at);
    if (kind == 1) return v == g;
    if (kind == 2) return class_of(f, data, g) == v;
    return coverage_index(f, data + v, g) >= 0;
}

static bool apply_lookup_at(shaper* s, uint32_t lookup_index, uint32_t* i, int depth);

/* Kontext-Regel prüfen und anwenden. Werte-Arrays: back (nächster zuerst), input (ab dem zweiten
 * Element, bei Coverage ab dem ersten), ahead. */
typedef struct ctx_rule {
    int kind;
    uint32_t back_data, in_data, ahead_data;
    uint32_t back, back_n, in, in_n, ahead, ahead_n, rec, rec_n;
    bool in_has_first; /* Format 3: input enthält die erste Glyphe */
} ctx_rule;

static bool apply_ctx(shaper* s, uint32_t lookup, const ctx_rule* r, uint32_t* i, int depth) {
    const nhal_ttf_font* f = s->f;
    if (!r->in_n || r->in_n > SHAPE_MAX_SEQ) return false;
    uint32_t pos[SHAPE_MAX_SEQ];
    pos[0] = *i;
    if (r->in_has_first && !seq_match(f, r->kind, r->in_data, r->in, s->g[*i])) return false;
    const uint32_t first = r->in_has_first ? 1u : 0u;
    int32_t p = (int32_t)*i;
    for (uint32_t k = 1; k < r->in_n; ++k) {
        const seq_want w = { r->kind, r->in_data, r->in + 2u * (k - 1u + first) };
        p = seek(s, lookup, p, 1, false, &w);
        if (p < 0) return false;
        pos[k] = (uint32_t)p;
    }
    int32_t b = (int32_t)*i;
    for (uint32_t k = 0; k < r->back_n; ++k) {
        const seq_want w = { r->kind, r->back_data, r->back + 2u * k };
        b = seek(s, lookup, b, -1, true, &w);
        if (b < 0) return false;
    }
    int32_t a = (int32_t)pos[r->in_n - 1u];
    for (uint32_t k = 0; k < r->ahead_n; ++k) {
        const seq_want w = { r->kind, r->ahead_data, r->ahead + 2u * k };
        a = seek(s, lookup, a, 1, true, &w);
        if (a < 0) return false;
    }
    uint32_t end = pos[r->in_n - 1u] + 1u;
    for (uint32_t k = 0; k < r->rec_n && depth < SHAPE_MAX_DEPTH; ++k) {
        const uint16_t seq = rd16(f, r->rec + 4u * k), li = rd16(f, r->rec + 4u * k + 2u);
        if (seq >= r->in_n) continue;
        const uint32_t before = s->n;
        uint32_t at = pos[seq];
        if (at >= s->n) continue;
        apply_lookup_at(s, li, &at, depth + 1);
        const int32_t delta = (int32_t)s->n - (int32_t)before;
        if (delta) {
            for (uint32_t m = 0; m < r->in_n; ++m)
                if (pos[m] > pos[seq]) pos[m] = (uint32_t)((int32_t)pos[m] + delta);
            end = (uint32_t)((int32_t)end + delta);
        }
    }
    *i = end > s->n ? s->n : end;
    if (*i <= pos[0]) *i = pos[0] + 1u;
    return true;
}

/* Eine Untertabelle an Position *i; true = angewandt (*i = nächste Position). */
static bool apply_subtable(shaper* s, uint32_t lookup, uint16_t type, uint32_t st, uint32_t* i, int depth) {
    const nhal_ttf_font* f = s->f;
    const uint32_t g = s->g[*i];
    const uint16_t fmt = rd16(f, st);
    if (type == 7) {
        if (fmt != 1u) return false;
        const uint16_t real = rd16(f, st + 2u);
        if (real == 7u) return false;
        return apply_subtable(s, lookup, real, st + rd32(f, st + 4u), i, depth);
    }
    if (type <= 4) {
        const int32_t ci = coverage_index(f, st + rd16(f, st + 2u), g);
        if (ci < 0) return false;
        if (type == 1) {
            if (fmt == 1) s->g[*i] = (uint16_t)(g + (uint32_t)rd16(f, st + 4u));
            else if (fmt == 2 && (uint32_t)ci < rd16(f, st + 4u)) s->g[*i] = rd16(f, st + 6u + 2u * (uint32_t)ci);
            else return false;
            if (s->aux) s->aux[*i].props |= GP_SUBST;
            ++*i;
            return true;
        }
        if (fmt != 1 || (uint32_t)ci >= rd16(f, st + 4u)) return false;
        const uint32_t set = st + rd16(f, st + 6u + 2u * (uint32_t)ci);
        if (type == 2) { /* Multiple: eine Glyphe → Folge */
            uint32_t repl[SHAPE_MAX_SEQ];
            const uint16_t k = rd16(f, set);
            if (k > SHAPE_MAX_SEQ) return false;
            for (uint32_t j = 0; j < k; ++j) repl[j] = rd16(f, set + 2u + 2u * j);
            if (!splice(s, *i, 1, repl, k)) return false;
            *i += k;
            return true;
        }
        if (type == 3) { /* Alternate: die erste */
            if (!rd16(f, set)) return false;
            s->g[*i] = rd16(f, set + 2u);
            if (s->aux) s->aux[*i].props |= GP_SUBST;
            ++*i;
            return true;
        }
        /* Ligatur: erste passende in der Reihenfolge der Schrift */
        const uint16_t nl = rd16(f, set);
        for (uint32_t l = 0; l < nl; ++l) {
            const uint32_t lig = set + rd16(f, set + 2u + 2u * l);
            const uint16_t comps = rd16(f, lig + 2u);
            if (!comps || comps > SHAPE_MAX_SEQ) continue;
            uint32_t pos[SHAPE_MAX_SEQ];
            pos[0] = *i;
            int32_t p = (int32_t)*i;
            bool ok = true;
            for (uint32_t c = 1; c < comps && ok; ++c) {
                const seq_want w = { 1, 0, lig + 4u + 2u * (c - 1u) };
                p = seek(s, lookup, p, 1, false, &w);
                ok = p >= 0;
                if (ok) pos[c] = (uint32_t)p;
            }
            if (!ok) continue;
            merge_clusters(s, *i, pos[comps - 1u] + 1u); /* auch übersprungene Marks dazwischen */
            s->g[*i] = rd16(f, lig);
            if (s->aux) s->aux[*i].props = (uint8_t)((s->aux[*i].props | GP_SUBST | GP_LIGATED) & ~(GP_MULTIPLIED | GP_COMPONENT));
            for (uint32_t c = comps - 1u; c >= 1u; --c) remove_at(s, pos[c]); /* von hinten: Positionen bleiben gültig */
            ++*i;
            return true;
        }
        return false;
    }
    if (type != 5 && type != 6) return false;
    ctx_rule r;
    memset(&r, 0, sizeof r);
    if (fmt == 3) {
        r.kind = 3;
        r.in_has_first = true;
        r.back_data = r.in_data = r.ahead_data = st;
        uint32_t q = st + 2u;
        if (type == 6) {
            r.back_n = rd16(f, q);
            r.back = q + 2u;
            q += 2u + 2u * r.back_n;
        }
        r.in_n = rd16(f, q);
        if (type == 5) {
            r.rec_n = rd16(f, q + 2u);
            r.in = q + 4u;
            r.rec = r.in + 2u * r.in_n;
        } else {
            r.in = q + 2u;
            q += 2u + 2u * r.in_n;
            r.ahead_n = rd16(f, q);
            r.ahead = q + 2u;
            q += 2u + 2u * r.ahead_n;
            r.rec_n = rd16(f, q);
            r.rec = q + 2u;
        }
        return apply_ctx(s, lookup, &r, i, depth);
    }
    if (fmt != 1 && fmt != 2) return false;
    const int32_t ci = coverage_index(f, st + rd16(f, st + 2u), g);
    if (ci < 0) return false;
    uint32_t sets, set_n, index = (uint32_t)ci;
    r.kind = (int)fmt;
    if (fmt == 1) {
        set_n = rd16(f, st + 4u);
        sets = st + 6u;
    } else if (type == 5) {
        r.in_data = st + rd16(f, st + 4u);
        set_n = rd16(f, st + 6u);
        sets = st + 8u;
        index = class_of(f, r.in_data, g);
    } else {
        r.back_data = st + rd16(f, st + 4u);
        r.in_data = st + rd16(f, st + 6u);
        r.ahead_data = st + rd16(f, st + 8u);
        set_n = rd16(f, st + 10u);
        sets = st + 12u;
        index = class_of(f, r.in_data, g);
    }
    if (index >= set_n || !rd16(f, sets + 2u * index)) return false;
    const uint32_t set = st + rd16(f, sets + 2u * index);
    const uint16_t rules = rd16(f, set);
    for (uint32_t k = 0; k < rules; ++k) {
        const uint32_t rule = set + rd16(f, set + 2u + 2u * k);
        if (type == 5) {
            r.in_n = rd16(f, rule);
            r.rec_n = rd16(f, rule + 2u);
            r.in = rule + 4u;
            r.rec = r.in + 2u * (r.in_n ? r.in_n - 1u : 0u);
        } else {
            uint32_t q = rule;
            r.back_n = rd16(f, q);
            r.back = q + 2u;
            q += 2u + 2u * r.back_n;
            r.in_n = rd16(f, q);
            r.in = q + 2u;
            q += 2u + 2u * (r.in_n ? r.in_n - 1u : 0u);
            r.ahead_n = rd16(f, q);
            r.ahead = q + 2u;
            q += 2u + 2u * r.ahead_n;
            r.rec_n = rd16(f, q);
            r.rec = q + 2u;
        }
        if (apply_ctx(s, lookup, &r, i, depth)) return true;
    }
    return false;
}

static bool apply_lookup_at(shaper* s, uint32_t lookup_index, uint32_t* i, int depth) {
    const nhal_ttf_font* f = s->f;
    if (lookup_index >= rd16(f, s->lookups) || *i >= s->n || !s->budget) return false;
    --s->budget;
    const uint32_t lk = s->lookups + rd16(f, s->lookups + 2u + 2u * lookup_index);
    if (skip_glyph(s, lk, *i)) return false;
    const uint16_t type = rd16(f, lk), n = rd16(f, lk + 4u);
    for (uint32_t k = 0; k < n; ++k)
        if (apply_subtable(s, lk, type, lk + rd16(f, lk + 6u + 2u * k), i, depth)) return true;
    return false;
}

/* Lookups der gewünschten Features im Sprachsystem, aufsteigend und ohne Doppelte. */
enum { MODE_PLAIN, MODE_JOIN, MODE_INDIC, MODE_KHMER, MODE_MYANMAR, MODE_USE };
#define USE_STAGE_FINAL 6u

/* Ein Lookup mit Stufe (Reihenfolge der Features), Maske und Silbenbindung. */
typedef struct shape_lookup {
    uint16_t index;
    uint16_t mask;
    uint8_t stage;
    uint8_t per_syl; /* Abgleich nur innerhalb der Silbe */
    uint8_t manual;  /* MANUAL_ZWJ, MANUAL_ZWNJ */
} shape_lookup;

/* Joiner, die das Feature selbst behandelt (wie HarfBuzz): Verbindungsschriften
 * ZWJ bei ccmp, locl, Formen, rlig, calt, liga, clig, mset; indische Features
 * und die Khmer-Features (außer locl, ccmp) beide. */
static bool is_shaper_feature(uint32_t tag, int mode);

static uint8_t feature_manual(uint32_t tag, int mode, uint8_t stage, uint16_t mask, uint8_t per_syl) {
    if (mode == MODE_JOIN) {
        static const uint32_t z[7] = { TAG('c', 'c', 'm', 'p'), TAG('l', 'o', 'c', 'l'), TAG('r', 'l', 'i', 'g'),
                                       TAG('c', 'a', 'l', 't'), TAG('l', 'i', 'g', 'a'), TAG('c', 'l', 'i', 'g'),
                                       TAG('m', 's', 'e', 't') };
        if (mask != MASK_GLOBAL) return MANUAL_ZWJ;
        for (uint32_t k = 0; k < 7u; ++k)
            if (tag == z[k]) return MANUAL_ZWJ;
        return 0;
    }
    if (mode == MODE_INDIC) return per_syl && stage >= 2u ? MANUAL_ZWJ | MANUAL_ZWNJ : 0;
    if (mode == MODE_KHMER) return is_shaper_feature(tag, mode) ? MANUAL_ZWJ | MANUAL_ZWNJ : 0;
    if (mode == MODE_MYANMAR) return is_shaper_feature(tag, mode) ? MANUAL_ZWJ : 0;
    if (mode == MODE_USE)
        return (per_syl && stage >= 2u) || tag == TAG('a', 'k', 'h', 'n') ||
                       (stage == USE_STAGE_FINAL && is_shaper_feature(tag, mode))
                   ? MANUAL_ZWJ
                   : 0;
    return 0;
}

#define INDIC_STAGE_FINAL 13u

/* Stufe und Maske eines Features wie HarfBuzz. Verbindungsschriften: ccmp/locl,
 * jede Form einzeln, rlig, rclt/calt, dann der Rest. Indisch: ccmp/locl, dann
 * (erste Umordnung) nukt … cjct einzeln, dann (letzte Umordnung) der Rest. */
static void feature_stage(uint32_t tag, int mode, uint8_t* stage, uint16_t* mask, uint8_t* per_syl) {
    *stage = 0;
    *mask = MASK_GLOBAL;
    *per_syl = 0;
    if (mode == MODE_JOIN) {
        static const uint32_t forms[7] = { TAG('i', 's', 'o', 'l'), TAG('f', 'i', 'n', 'a'), TAG('f', 'i', 'n', '2'),
                                           TAG('f', 'i', 'n', '3'), TAG('m', 'e', 'd', 'i'), TAG('m', 'e', 'd', '2'),
                                           TAG('i', 'n', 'i', 't') };
        static const uint16_t bits[7] = { FORM_ISOL, FORM_FINA, FORM_FIN2, FORM_FIN3, FORM_MEDI, FORM_MED2, FORM_INIT };
        for (uint32_t k = 0; k < 7u; ++k)
            if (tag == forms[k]) {
                *stage = (uint8_t)(2u + k);
                *mask = bits[k];
                return;
            }
        if (tag == TAG('c', 'c', 'm', 'p') || tag == TAG('l', 'o', 'c', 'l')) *stage = 1;
        else if (tag == TAG('r', 'l', 'i', 'g')) *stage = 9;
        else if (tag == TAG('r', 'c', 'l', 't') || tag == TAG('c', 'a', 'l', 't')) *stage = 10;
        else *stage = 11;
    } else if (mode == MODE_INDIC) {
        static const uint32_t basic[11] = { TAG('n', 'u', 'k', 't'), TAG('a', 'k', 'h', 'n'), TAG('r', 'p', 'h', 'f'),
                                            TAG('r', 'k', 'r', 'f'), TAG('p', 'r', 'e', 'f'), TAG('b', 'l', 'w', 'f'),
                                            TAG('a', 'b', 'v', 'f'), TAG('h', 'a', 'l', 'f'), TAG('p', 's', 't', 'f'),
                                            TAG('v', 'a', 't', 'u'), TAG('c', 'j', 'c', 't') };
        static const uint16_t bmask[11] = { MASK_GLOBAL, MASK_GLOBAL, IND_RPHF, MASK_GLOBAL, IND_PREF, IND_BLWF,
                                            IND_ABVF,    IND_HALF,    IND_PSTF, MASK_GLOBAL, MASK_GLOBAL };
        static const uint32_t late[6] = { TAG('i', 'n', 'i', 't'), TAG('p', 'r', 'e', 's'), TAG('a', 'b', 'v', 's'),
                                          TAG('b', 'l', 'w', 's'), TAG('p', 's', 't', 's'), TAG('h', 'a', 'l', 'n') };
        for (uint32_t k = 0; k < 11u; ++k)
            if (tag == basic[k]) {
                *stage = (uint8_t)(2u + k);
                *mask = bmask[k];
                *per_syl = 1;
                return;
            }
        for (uint32_t k = 0; k < 6u; ++k)
            if (tag == late[k]) {
                *stage = INDIC_STAGE_FINAL;
                *mask = k ? MASK_GLOBAL : IND_INIT;
                *per_syl = 1;
                return;
            }
        if (tag == TAG('c', 'c', 'm', 'p') || tag == TAG('l', 'o', 'c', 'l')) {
            *stage = 1;
            *per_syl = 1;
        } else {
            *stage = INDIC_STAGE_FINAL;
        }
    } else if (mode == MODE_KHMER) {
        /* Nach der Umordnung: locl, ccmp und die Grund-Features zusammen je
         * Silbe, dann pres … psts und der Rest ohne Silbengrenzen. */
        static const uint32_t basic[5] = { TAG('p', 'r', 'e', 'f'), TAG('b', 'l', 'w', 'f'), TAG('a', 'b', 'v', 'f'),
                                           TAG('p', 's', 't', 'f'), TAG('c', 'f', 'a', 'r') };
        static const uint16_t bmask[5] = { IND_PREF, IND_BLWF, IND_ABVF, IND_PSTF, KH_CFAR };
        *stage = 2;
        for (uint32_t k = 0; k < 5u; ++k)
            if (tag == basic[k]) {
                *stage = 1;
                *mask = bmask[k];
                *per_syl = 1;
                return;
            }
        if (tag == TAG('c', 'c', 'm', 'p') || tag == TAG('l', 'o', 'c', 'l')) {
            *stage = 1;
            *per_syl = 1;
        }
    } else if (mode == MODE_USE) {
        /* locl, ccmp, nukt, akhn je Silbe; rphf (Maske); pref; rkrf … cjct je
         * Silbe; Umordnung; isol … fina (Masken); abvs … psts und der Rest. */
        static const uint32_t pre[4] = { TAG('l', 'o', 'c', 'l'), TAG('c', 'c', 'm', 'p'), TAG('n', 'u', 'k', 't'),
                                         TAG('a', 'k', 'h', 'n') };
        static const uint32_t basic[7] = { TAG('r', 'k', 'r', 'f'), TAG('a', 'b', 'v', 'f'), TAG('b', 'l', 'w', 'f'),
                                           TAG('h', 'a', 'l', 'f'), TAG('p', 's', 't', 'f'), TAG('v', 'a', 't', 'u'),
                                           TAG('c', 'j', 'c', 't') };
        static const uint32_t forms[4] = { TAG('i', 's', 'o', 'l'), TAG('i', 'n', 'i', 't'), TAG('m', 'e', 'd', 'i'),
                                           TAG('f', 'i', 'n', 'a') };
        static const uint16_t fbits[4] = { FORM_ISOL, FORM_INIT, FORM_MEDI, FORM_FINA };
        *stage = USE_STAGE_FINAL;
        for (uint32_t k = 0; k < 4u; ++k)
            if (tag == pre[k]) *stage = 1, *per_syl = 1;
        if (tag == TAG('r', 'p', 'h', 'f')) *stage = 2, *per_syl = 1, *mask = IND_RPHF;
        if (tag == TAG('p', 'r', 'e', 'f')) *stage = 3, *per_syl = 1;
        for (uint32_t k = 0; k < 7u; ++k)
            if (tag == basic[k]) *stage = 4, *per_syl = 1;
        for (uint32_t k = 0; k < 4u; ++k)
            if (tag == forms[k]) *stage = 5, *mask = fbits[k];
    } else if (mode == MODE_MYANMAR) {
        /* locl/ccmp je Silbe, Umordnung, rphf, pref, blwf, pstf einzeln je
         * Silbe, dann pres … psts und der Rest. */
        static const uint32_t basic[4] = { TAG('r', 'p', 'h', 'f'), TAG('p', 'r', 'e', 'f'), TAG('b', 'l', 'w', 'f'),
                                           TAG('p', 's', 't', 'f') };
        *stage = 6;
        for (uint32_t k = 0; k < 4u; ++k)
            if (tag == basic[k]) {
                *stage = (uint8_t)(2u + k);
                *per_syl = 1;
                return;
            }
        if (tag == TAG('c', 'c', 'm', 'p') || tag == TAG('l', 'o', 'c', 'l')) {
            *stage = 1;
            *per_syl = 1;
        }
    }
}

/* Features, die der Shaper immer anwendet (Formen bzw. indische Features). */
static bool is_shaper_feature(uint32_t tag, int mode) {
    uint8_t stage, per_syl;
    uint16_t mask;
    feature_stage(tag, mode, &stage, &mask, &per_syl);
    if (mode == MODE_JOIN) return mask != MASK_GLOBAL;
    if (mode == MODE_USE) {
        if (stage >= 1u && stage < USE_STAGE_FINAL && tag != TAG('l', 'o', 'c', 'l') && tag != TAG('c', 'c', 'm', 'p'))
            return true;
        return tag == TAG('a', 'b', 'v', 's') || tag == TAG('b', 'l', 'w', 's') || tag == TAG('h', 'a', 'l', 'n') ||
               tag == TAG('p', 'r', 'e', 's') || tag == TAG('p', 's', 't', 's');
    }
    if (mode == MODE_KHMER || mode == MODE_MYANMAR) {
        if (mode == MODE_KHMER ? mask != MASK_GLOBAL : per_syl && stage >= 2u) return true;
        return tag == TAG('p', 'r', 'e', 's') || tag == TAG('a', 'b', 'v', 's') || tag == TAG('b', 'l', 'w', 's') ||
               tag == TAG('p', 's', 't', 's');
    }
    return mode == MODE_INDIC && per_syl && stage >= 2u;
}

/* Sprachsystem: das erste vorhandene Skript aus tags, sonst DFLT, sonst das
 * erste der Schrift; dann die Sprache (0 = Standard). *chosen = gewähltes Skript. */
static uint32_t find_langsys(const nhal_ttf_font* f, const uint32_t* tags, uint32_t ntags, uint32_t language,
                             uint32_t* chosen) {
    const uint32_t sl = f->gsub + rd16(f, f->gsub + 4u);
    const uint16_t ns = rd16(f, sl);
    uint32_t script = 0;
    *chosen = 0;
    for (uint32_t t = 0; t < ntags && !script; ++t)
        for (uint32_t k = 0; k < ns; ++k)
            if (rd32(f, sl + 2u + 6u * k) == tags[t]) {
                script = sl + rd16(f, sl + 6u + 6u * k);
                *chosen = tags[t];
                break;
            }
    for (uint32_t k = 0; k < ns && !script; ++k)
        if (rd32(f, sl + 2u + 6u * k) == TAG('D', 'F', 'L', 'T')) {
            script = sl + rd16(f, sl + 6u + 6u * k);
            *chosen = TAG('D', 'F', 'L', 'T');
        }
    if (!script && ns) {
        script = sl + rd16(f, sl + 6u);
        *chosen = rd32(f, sl + 2u);
    }
    if (!script) return 0;
    uint32_t ls = rd16(f, script) ? script + rd16(f, script) : 0;
    if (language) {
        const uint16_t nl = rd16(f, script + 2u);
        for (uint32_t k = 0; k < nl; ++k)
            if (rd32(f, script + 4u + 6u * k) == language) ls = script + rd16(f, script + 8u + 6u * k);
    }
    return ls;
}

static bool rtl_script(uint32_t script);

/* Richtungs-Features wie HarfBuzz: ltra/ltrm bei LTR, rtla bei RTL (früh, vor
 * allen Shaper-Features). */
static bool direction_feature(uint32_t tag, bool rtl) {
    return rtl ? tag == TAG('r', 't', 'l', 'a') : tag == TAG('l', 't', 'r', 'a') || tag == TAG('l', 't', 'r', 'm');
}

static uint32_t collect_lookups(const nhal_ttf_font* f, uint32_t ls, const nhal_ttf_shape_desc* d, int mode,
                                shape_lookup* out) {
    const uint32_t fl = f->gsub + rd16(f, f->gsub + 6u);
    static const uint32_t k_default[] = { TAG('c', 'c', 'm', 'p'), TAG('l', 'o', 'c', 'l'), TAG('r', 'l', 'i', 'g'),
                                          TAG('r', 'c', 'l', 't'), TAG('c', 'a', 'l', 't'), TAG('c', 'l', 'i', 'g'),
                                          TAG('l', 'i', 'g', 'a'), TAG('m', 's', 'e', 't') };
    const uint32_t* feats = d && d->features ? d->features : k_default;
    uint32_t nfeat = d && d->features ? d->feature_count : (uint32_t)(sizeof k_default / sizeof k_default[0]);
    if ((!d || !d->features) && mode != MODE_JOIN) nfeat -= 1u; /* mset nur bei Verbindungsschriften */
    if (!ls) return 0;
    const bool rtl = rtl_script(d && d->script ? d->script : TAG('l', 'a', 't', 'n'));
    const uint16_t nfi = rd16(f, ls + 4u), req = rd16(f, ls + 2u), nfl = rd16(f, fl);
    uint32_t count = 0;
    for (uint32_t k = 0; k <= nfi; ++k) {
        const uint16_t fi = k < nfi ? rd16(f, ls + 6u + 2u * k) : req; /* zuletzt das Pflicht-Feature */
        if (fi >= nfl) continue;
        const uint32_t tag = rd32(f, fl + 2u + 6u * fi);
        const bool dir_feat = direction_feature(tag, rtl);
        bool wanted = k == nfi || dir_feat || is_shaper_feature(tag, mode); /* Pflicht und Shaper-Features gelten immer */
        for (uint32_t w = 0; w < nfeat && !wanted; ++w) wanted = feats[w] == tag;
        if (mode == MODE_KHMER && k != nfi && feats == k_default && tag == TAG('l', 'i', 'g', 'a')) wanted = false; /* Khmer: clig statt liga */
        if (!wanted) continue;
        uint8_t stage, per_syl;
        uint16_t mask;
        feature_stage(tag, mode, &stage, &mask, &per_syl);
        if (k == nfi || dir_feat) stage = 0, mask = MASK_GLOBAL, per_syl = 0;
        const uint8_t manual = k == nfi || dir_feat ? 0 : feature_manual(tag, mode, stage, mask, per_syl);
        const uint32_t ft = fl + rd16(f, fl + 6u + 6u * fi);
        const uint16_t nli = rd16(f, ft + 2u);
        for (uint32_t j = 0; j < nli; ++j) {
            const uint16_t li = rd16(f, ft + 4u + 2u * j);
            uint32_t at = 0; /* sortiert nach Stufe, dann Lookup; gleiche zusammengelegt */
            while (at < count && (out[at].stage < stage || (out[at].stage == stage && out[at].index < li))) ++at;
            if (at < count && out[at].stage == stage && out[at].index == li) {
                out[at].mask |= mask;
                out[at].per_syl |= per_syl;
                out[at].manual |= manual;
                continue;
            }
            if (count == SHAPE_MAX_LOOKUPS) break;
            memmove(out + at + 1, out + at, (count - at) * sizeof *out);
            out[at].index = li;
            out[at].stage = stage;
            out[at].mask = mask;
            out[at].per_syl = per_syl;
            out[at].manual = manual;
            ++count;
        }
    }
    return count;
}

/* Würde ein Lookup des Features genau diese Glyphenfolge ersetzen (ohne
 * Kontext)? Einfach, mehrfach, alternativ und Ligaturen; wie would_apply in HarfBuzz. */
static bool lookup_would_apply(const nhal_ttf_font* f, uint32_t lookups, uint16_t li, const uint32_t* g, uint32_t len,
                               uint32_t* budget) {
    if (li >= rd16(f, lookups) || !len) return false;
    const uint32_t lk = lookups + rd16(f, lookups + 2u + 2u * li);
    uint16_t type = rd16(f, lk);
    const uint16_t n = rd16(f, lk + 4u);
    for (uint32_t k = 0; k < n && *budget; ++k) {
        --*budget;
        uint32_t st = lk + rd16(f, lk + 6u + 2u * k);
        uint16_t t = type;
        if (t == 7u) {
            t = rd16(f, st + 2u);
            st += rd32(f, st + 4u);
        }
        if (t < 1u || t > 4u) continue;
        const int32_t ci = coverage_index(f, st + rd16(f, st + 2u), g[0]);
        if (ci < 0) continue;
        if (t <= 3u) {
            if (len == 1u) return true;
            continue;
        }
        if ((uint32_t)ci >= rd16(f, st + 4u)) continue;
        const uint32_t set = st + rd16(f, st + 6u + 2u * (uint32_t)ci);
        const uint16_t nl = rd16(f, set);
        for (uint32_t l = 0; l < nl && *budget; ++l) {
            --*budget;
            const uint32_t lig = set + rd16(f, set + 2u + 2u * l);
            if (rd16(f, lig + 2u) != len) continue;
            bool ok = true;
            for (uint32_t c = 1; c < len && ok; ++c) ok = rd16(f, lig + 4u + 2u * (c - 1u)) == g[c];
            if (ok) return true;
        }
    }
    return false;
}

static bool would_substitute(const nhal_ttf_font* f, uint32_t ls, uint32_t tag, const uint32_t* g, uint32_t len) {
    if (!ls) return false;
    const uint32_t fl = f->gsub + rd16(f, f->gsub + 6u), lookups = f->gsub + rd16(f, f->gsub + 8u);
    const uint16_t nfi = rd16(f, ls + 4u), nfl = rd16(f, fl);
    uint32_t budget = 4096u; /* kaputte Schriften: Zähler bis 65535 auf jeder Ebene */
    for (uint32_t k = 0; k < nfi && budget; ++k) {
        --budget;
        const uint16_t fi = rd16(f, ls + 6u + 2u * k);
        if (fi >= nfl || rd32(f, fl + 2u + 6u * fi) != tag) continue;
        const uint32_t ft = fl + rd16(f, fl + 6u + 6u * fi);
        const uint16_t nli = rd16(f, ft + 2u);
        for (uint32_t j = 0; j < nli && budget; ++j) {
            --budget;
            if (lookup_would_apply(f, lookups, rd16(f, ft + 4u + 2u * j), g, len, &budget)) return true;
        }
    }
    return false;
}

static bool has_feature(const nhal_ttf_font* f, uint32_t ls, uint32_t tag) {
    if (!ls) return false;
    const uint32_t fl = f->gsub + rd16(f, f->gsub + 6u);
    const uint16_t nfi = rd16(f, ls + 4u), nfl = rd16(f, fl);
    for (uint32_t k = 0; k < nfi; ++k) {
        const uint16_t fi = rd16(f, ls + 6u + 2u * k);
        if (fi < nfl && rd32(f, fl + 2u + 6u * fi) == tag) return true;
    }
    return false;
}

/* Verbindungsart aus der Unicode-Tabelle (fehlt = U). */
static uint32_t ucd_joining(uint32_t u) {
    uint32_t lo = 0, hi = sizeof ucd_joining_table / sizeof ucd_joining_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_joining_table[mid].lo) hi = mid;
        else if (u > (ucd_joining_table[mid].hi_ccc & 0xFFFFFFu)) lo = mid + 1u;
        else return ucd_joining_table[mid].hi_ccc >> 24;
    }
    return UCD_JT_U;
}

/* Schriften, die von rechts nach links laufen (wie hb_script_get_horizontal_direction;
 * Altungarisch, Altitalisch, Runen und Tifinagh laufen dort von links nach rechts). */
static bool rtl_script(uint32_t script) {
    static const char k[] = "arabhebrsyrcthaanko sampmandmaniphlpadlmrohgsogdsogochrselymouygyezimendkhar"
                            "armiphnxavstprtiphlisarbnarbnbatpalmhatrlydiorkhcprtmercmerogarasidt";
    for (size_t i = 0; i + 4u <= sizeof k - 1u; i += 4u)
        if (script == TAG(k[i], k[i + 1u], k[i + 2u], k[i + 3u])) return true;
    return false;
}

static bool joining_script(uint32_t script) {
    static const uint32_t k[] = { TAG('a', 'r', 'a', 'b'), TAG('s', 'y', 'r', 'c'), TAG('m', 'o', 'n', 'g'),
                                  TAG('n', 'k', 'o', ' '), TAG('p', 'h', 'a', 'g'), TAG('m', 'a', 'n', 'd'),
                                  TAG('m', 'a', 'n', 'i'), TAG('p', 'h', 'l', 'p'), TAG('a', 'd', 'l', 'm'),
                                  TAG('r', 'o', 'h', 'g'), TAG('s', 'o', 'g', 'd'), TAG('c', 'h', 'r', 's') };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; ++i)
        if (script == k[i]) return true;
    return false;
}

/* Formen wie die Zustandsmaschine von HarfBuzz (Spalten U, L, R, D/C, Alaph, Dalath/Rish). */
static void joining_forms(const uint32_t* u, uint32_t n, gaux* aux) {
    enum { N = 0, I = FORM_ISOL, F = FORM_FINA, F2 = FORM_FIN2, F3 = FORM_FIN3, M = FORM_MEDI, M2 = FORM_MED2,
           S = FORM_INIT };
    static const uint8_t table[7][6][3] = {
        /* 0: davor U, verbindet nicht */
        { { N, N, 0 }, { N, I, 2 }, { N, I, 1 }, { N, I, 2 }, { N, I, 1 }, { N, I, 6 } },
        /* 1: davor R oder isoliertes Alaph */
        { { N, N, 0 }, { N, I, 2 }, { N, I, 1 }, { N, I, 2 }, { N, F2, 5 }, { N, I, 6 } },
        /* 2: davor D/L isoliert, verbindet */
        { { N, N, 0 }, { N, I, 2 }, { S, F, 1 }, { S, F, 3 }, { S, F, 4 }, { S, F, 6 } },
        /* 3: davor D als fina, verbindet */
        { { N, N, 0 }, { N, I, 2 }, { M, F, 1 }, { M, F, 3 }, { M, F, 4 }, { M, F, 6 } },
        /* 4: davor Alaph als fina */
        { { N, N, 0 }, { N, I, 2 }, { M2, I, 1 }, { M2, I, 2 }, { M2, F2, 5 }, { M2, I, 6 } },
        /* 5: davor Alaph als fin2/fin3 */
        { { N, N, 0 }, { N, I, 2 }, { I, I, 1 }, { I, I, 2 }, { I, F2, 5 }, { I, I, 6 } },
        /* 6: davor Dalath/Rish */
        { { N, N, 0 }, { N, I, 2 }, { N, I, 1 }, { N, I, 2 }, { N, F3, 5 }, { N, I, 6 } },
    };
    uint32_t prev = n, state = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t jt = ucd_joining(u[i]);
        aux[i].mask = 0;
        if (jt == UCD_JT_T) continue;
        const uint32_t col = jt == UCD_JT_L ? 1u : jt == UCD_JT_R ? 2u : jt == UCD_JT_D || jt == UCD_JT_C ? 3u
                           : jt == UCD_JT_ALAPH ? 4u : jt == UCD_JT_DALATH_RISH ? 5u : 0u;
        const uint8_t* e = table[state][col];
        if (e[0] && prev < n) aux[prev].mask = e[0];
        aux[i].mask = e[1];
        prev = i;
        state = e[2];
    }
}

/* ── Unicode-Normalisierung (vor GSUB, wie HarfBuzz) ─────────────────── */

static uint32_t ucd_class(uint32_t u) {
    uint32_t lo = 0, hi = sizeof ucd_ccc_table / sizeof ucd_ccc_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_ccc_table[mid].lo) hi = mid;
        else if (u > (ucd_ccc_table[mid].hi_ccc & 0xFFFFFFu)) lo = mid + 1u;
        else return ucd_ccc_table[mid].hi_ccc >> 24;
    }
    return 0;
}

/* Kombinationsklasse mit den Umstellungen von HarfBuzz: Hebräisch in der
 * Reihenfolge des SBL-Handbuchs, Arabisch Shadda vor den Vokalen, Telugu-
 * Längenzeichen und Thai sara u/uu vor dem Virama, Tibetisch u vor i;
 * Tai-Tham-Sakot und Tibetisch Padma ans Ende, Tsa-Phru vor U+0F74. */
static uint32_t norm_ccc(uint32_t u) {
    if (u == 0x1A60u || u == 0x0FC6u) return 254u; /* Sakot und Padma hinter die anderen Marks */
    if (u == 0x0F39u) return 127u;                  /* Tsa-Phru vor U+0F74 */
    static const uint8_t hebrew[17] = { 22, 15, 16, 17, 23, 18, 19, 20, 21, 14, 24, 12, 25, 13, 10, 11, 26 };
    static const uint8_t arabic[9] = { 28, 29, 30, 31, 32, 33, 27, 34, 35 };
    const uint32_t c = ucd_class(u);
    if (c >= 10u && c <= 26u) return hebrew[c - 10u];
    if (c >= 27u && c <= 35u) return arabic[c - 27u];
    switch (c) {
    case 84u: return 4u;
    case 91u: return 5u;
    case 103u: return 3u;
    case 130u: return 132u;
    case 132u: return 131u;
    default: return c;
    }
}

static bool ucd_is_mark(uint32_t u) {
    if (u < 0x300u) return false;
    if (u >= 0x1F3FBu && u <= 0x1F3FFu) return true; /* Hauttöne zählen wie bei HarfBuzz als Mark */
    uint32_t lo = 0, hi = sizeof ucd_mark_table / sizeof ucd_mark_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_mark_table[mid].lo) hi = mid;
        else if (u > ucd_mark_table[mid].hi) lo = mid + 1u;
        else return true;
    }
    return false;
}

/* Default_Ignorable_Code_Point, ohne die Hangul-Füller und U+1BCA0..1BCA3
 * (die Schriften als normale Glyphen zeichnen; wie HarfBuzz). */
static bool ucd_ignorable(uint32_t u) {
    if (u < 0xADu) return false;
    return u == 0xADu || u == 0x34Fu || u == 0x61Cu || (u >= 0x17B4u && u <= 0x17B5u) || (u >= 0x180Bu && u <= 0x180Fu) ||
           (u >= 0x200Bu && u <= 0x200Fu) || (u >= 0x202Au && u <= 0x202Eu) || (u >= 0x2060u && u <= 0x206Fu) ||
           (u >= 0xFE00u && u <= 0xFE0Fu) || u == 0xFEFFu || (u >= 0xFFF0u && u <= 0xFFF8u) ||
           (u >= 0x1D173u && u <= 0x1D17Au) || (u >= 0xE0000u && u <= 0xE0FFFu);
}

static bool ucd_variation_selector(uint32_t u) {
    return (u >= 0x180Bu && u <= 0x180Du) || u == 0x180Fu || (u >= 0xFE00u && u <= 0xFE0Fu) ||
           (u >= 0xE0100u && u <= 0xE01EFu);
}

/* Kanonische Zerlegung in einem Schritt (b = 0: ein Zeichen). */
static bool ucd_decompose(uint32_t u, uint32_t* a, uint32_t* b) {
    if (u >= 0xAC00u && u <= 0xD7A3u) { /* Hangul-Silben rechnerisch */
        const uint32_t s = u - 0xAC00u, t = s % 28u;
        if (t) {
            *a = u - t;
            *b = 0x11A7u + t;
        } else {
            *a = 0x1100u + s / 588u;
            *b = 0x1161u + (s % 588u) / 28u;
        }
        return true;
    }
    uint32_t lo = 0, hi = sizeof ucd_decomp_table / sizeof ucd_decomp_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u, cp = ucd_decomp_table[mid].cp & ~UCD_COMPOSES;
        if (u < cp) hi = mid;
        else if (u > cp) lo = mid + 1u;
        else {
            *a = ucd_decomp_table[mid].a;
            *b = ucd_decomp_table[mid].b;
            return true;
        }
    }
    return false;
}

static bool ucd_compose(uint32_t a, uint32_t b, uint32_t* ab) {
    for (size_t k = 0; k < sizeof ucd_decomp_table / sizeof ucd_decomp_table[0]; ++k) {
        const ucd_decomp* d = &ucd_decomp_table[k];
        if ((d->cp & UCD_COMPOSES) && d->a == a && d->b == b) {
            *ab = d->cp & ~UCD_COMPOSES;
            return true;
        }
    }
    return false;
}

typedef struct norm_buf {
    uint32_t* u;  /* Zeichen (liegt in glyphs) */
    uint32_t* cl; /* Cluster oder NULL */
    uint32_t n, cap;
    bool overflow;
    bool indic; /* indische Schriften: immer zerlegen, Ausnahmen wie HarfBuzz */
    bool khmer; /* Khmer: immer zerlegen, geteilte Vokalzeichen ohne Unicode-Zerlegung */
    bool full;  /* immer zerlegen (Myanmar, USE) */
    bool use;   /* USE: nach einer Mark nicht zusammensetzen (geteilte Vokalzeichen) */
    const uint32_t* clmap; /* Cluster je Eingabezeichen (NULL = Index) */
    uint8_t* cc; /* Verbindungsschriften: Klasse je Zeichen (MCM umnummeriert), sonst NULL */
} norm_buf;

/* Marks, die die Form des Buchstabens ändern (Modifier Combining Marks):
 * HarfBuzz stellt sie im arabischen Shaper an den Anfang der Mark-Folge. */
static bool is_mcm(uint32_t u) {
    static const uint16_t k[14] = { 0x0654, 0x0655, 0x0658, 0x06DC, 0x06E3, 0x06E7, 0x06E8,
                                    0x08CA, 0x08CB, 0x08CD, 0x08CE, 0x08CF, 0x08D3, 0x08F3 };
    for (uint32_t i = 0; i < 14u; ++i)
        if (u == k[i]) return true;
    return false;
}

/* MCM mit Klasse 220 bzw. 230 nach vorn (Folge [start, end) ist sortiert);
 * neue Klasse 22 bzw. 26 wie HarfBuzz, damit das Zusammensetzen passt. */
static void reorder_mcm(norm_buf* o, uint32_t start, uint32_t end) {
    uint32_t i = start;
    for (uint32_t cc = 220; cc <= 230u; cc += 10u) {
        while (i < end && o->cc[i] < cc) ++i;
        if (i == end) break;
        if (o->cc[i] > cc) continue;
        uint32_t j = i;
        while (j < end && o->cc[j] == cc && is_mcm(o->u[j])) ++j;
        if (i == j) continue;
        if (o->cl) { /* Cluster zusammenlegen */
            uint32_t m = o->cl[start];
            for (uint32_t k = start; k < j; ++k) m = o->cl[k] < m ? o->cl[k] : m;
            for (uint32_t k = start; k < j; ++k) o->cl[k] = m;
        }
        uint32_t tu[32], tc[32];
        const uint32_t len = j - i;
        memcpy(tu, o->u + i, len * sizeof *tu);
        if (o->cl) memcpy(tc, o->cl + i, len * sizeof *tc);
        memmove(o->u + start + len, o->u + start, (i - start) * sizeof *o->u);
        memmove(o->cc + start + len, o->cc + start, i - start);
        if (o->cl) memmove(o->cl + start + len, o->cl + start, (i - start) * sizeof *o->cl);
        memcpy(o->u + start, tu, len * sizeof *tu);
        if (o->cl) memcpy(o->cl + start, tc, len * sizeof *tc);
        for (uint32_t k = start; k < start + len; ++k) o->cc[k] = cc == 220u ? 22u : 26u;
        start += len; /* die nächste Klasse kommt dahinter */
        i = j;
    }
}

static uint32_t norm_cc(const norm_buf* o, uint32_t k) { return o->cc ? o->cc[k] : norm_ccc(o->u[k]); }

static bool norm_decomp(const norm_buf* o, uint32_t ab, uint32_t* a, uint32_t* b) {
    if (o->khmer && (ab == 0x17BEu || ab == 0x17BFu || ab == 0x17C0u || ab == 0x17C4u || ab == 0x17C5u)) {
        *a = 0x17C1u; /* linker Teil davor, das Zeichen selbst bleibt */
        *b = ab;
        return true;
    }
    if (o->indic && (ab == 0x0931u || ab == 0x09DCu || ab == 0x09DDu || ab == 0x0B94u)) return false;
    return ucd_decompose(ab, a, b);
}

static bool norm_comp(const norm_buf* o, uint32_t a, uint32_t b, uint32_t* ab) {
    if ((o->khmer || o->use) && ucd_is_mark(a)) return false;
    if (o->indic) {
        if (ucd_is_mark(a)) return false; /* geteilte Matras nicht wieder zusammensetzen */
        if (a == 0x09AFu && b == 0x09BCu) {
            *ab = 0x09DFu;
            return true;
        }
    }
    return ucd_compose(a, b, ab);
}

static void norm_put(norm_buf* o, uint32_t u, uint32_t cl) {
    if (o->n >= o->cap) {
        o->overflow = true;
        return;
    }
    o->u[o->n] = u;
    if (o->cl) o->cl[o->n] = cl;
    ++o->n;
}

static bool has_glyph(const nhal_ttf_font* f, uint32_t u) { return tt_glyph_index(f, u) != 0; }

/* Zerlegt ab so weit, dass die Schrift alle Teile hat; 0 = geht nicht. */
static uint32_t norm_decompose(const nhal_ttf_font* f, norm_buf* o, bool shortest, uint32_t ab, uint32_t cl, int depth) {
    uint32_t a, b;
    if (depth > 8 || !norm_decomp(o, ab, &a, &b) || (b && !has_glyph(f, b))) return 0;
    const bool has_a = has_glyph(f, a);
    uint32_t r = 0;
    if (!(shortest && has_a)) r = norm_decompose(f, o, shortest, a, cl, depth + 1);
    if (!r) {
        if (!has_a) return 0;
        norm_put(o, a, cl);
        r = 1;
    }
    if (b) norm_put(o, b, cl);
    return r + (b ? 1u : 0u);
}

static void norm_current(const nhal_ttf_font* f, norm_buf* o, uint32_t u, uint32_t cl, bool shortest) {
    if (shortest && has_glyph(f, u)) norm_put(o, u, cl);
    else if (!norm_decompose(f, o, shortest, u, cl, 0)) norm_put(o, u, cl);
}

/* Schreibt die normalisierten Zeichen nach o (Zerlegen, Marks sortieren,
 * wieder Zusammensetzen, wo die Schrift die fertige Glyphe hat). */
static void normalize(const nhal_ttf_font* f, const uint32_t* cps, uint32_t count, norm_buf* o) {
    for (uint32_t i = 0; i < count && !o->overflow;) {
        uint32_t end = i + 1u;
        while (end < count && ucd_is_mark(cps[end])) ++end;
        if (end == i + 1u) {
            norm_current(f, o, cps[i], o->clmap ? o->clmap[i] : i, !o->indic && !o->khmer && !o->full);
        } else {
            bool vs = false;
            for (uint32_t k = i; k < end; ++k) vs |= ucd_variation_selector(cps[k]);
            for (uint32_t k = i; k < end; ++k) {
                const uint32_t cl = o->clmap ? o->clmap[k] : k;
                if (vs) norm_put(o, cps[k], cl);
                else norm_current(f, o, cps[k], cl, false);
            }
        }
        i = end;
    }
    if (o->overflow) return;
    if (o->cc)
        for (uint32_t i = 0; i < o->n; ++i) o->cc[i] = (uint8_t)norm_ccc(o->u[i]);
    /* Marks nach Kombinationsklasse ordnen (stabil, höchstens 32 am Stück). */
    for (uint32_t i = 0; i < o->n; ++i) {
        if (!norm_ccc(o->u[i])) continue;
        uint32_t end = i + 1u;
        while (end < o->n && norm_ccc(o->u[end])) ++end;
        if (end - i <= 32u) {
            bool moved = false;
            for (uint32_t k = i + 1u; k < end; ++k) {
                const uint32_t u = o->u[k], c = norm_ccc(u), cl = o->cl ? o->cl[k] : 0;
                uint32_t j = k;
                for (; j > i && norm_ccc(o->u[j - 1u]) > c; --j) {
                    o->u[j] = o->u[j - 1u];
                    if (o->cl) o->cl[j] = o->cl[j - 1u];
                    if (o->cc) o->cc[j] = o->cc[j - 1u];
                }
                if (j != k) {
                    moved = true;
                    o->u[j] = u;
                    if (o->cl) o->cl[j] = cl;
                    if (o->cc) o->cc[j] = (uint8_t)c;
                }
            }
            if (moved && o->cl) { /* umgestellte Marks teilen sich den kleinsten Cluster */
                uint32_t m = o->cl[i];
                for (uint32_t k = i; k < end; ++k) m = o->cl[k] < m ? o->cl[k] : m;
                for (uint32_t k = i; k < end; ++k) o->cl[k] = m;
            }
            if (o->cc) reorder_mcm(o, i, end);
        }
        i = end;
    }
    /* Zusammensetzen: nur Marks mit dem vorigen Starter, wenn nichts blockiert. */
    if (!o->n) return;
    uint32_t out = 1, starter = 0; /* das erste Zeichen gilt immer als Starter */
    for (uint32_t i = 1; i < o->n; ++i) {
        const uint32_t u = o->u[i];
        uint32_t c;
        if (ucd_is_mark(u) &&
            (starter == out - 1u || norm_cc(o, out - 1u) < norm_cc(o, i)) && norm_comp(o, o->u[starter], u, &c) &&
            has_glyph(f, c)) {
            o->u[starter] = c;
            if (o->cl) {
                uint32_t m = o->cl[i];
                for (uint32_t k = starter; k < out; ++k) m = o->cl[k] < m ? o->cl[k] : m;
                for (uint32_t k = starter; k < out; ++k) o->cl[k] = m;
            }
            continue;
        }
        o->u[out] = u;
        if (o->cl) o->cl[out] = o->cl[i];
        if (o->cc) o->cc[out] = o->cc[i];
        ++out;
        if (!norm_cc(o, out - 1u)) starter = out - 1u;
    }
    o->n = out;
}

/* ── Indische Schriften (wie der Indic-Shaper von HarfBuzz) ─────────────── */

enum { REPH_IMPLICIT, REPH_EXPLICIT, REPH_LOG_REPHA };
enum { IS_DEVA, IS_BENG, IS_GURU, IS_GUJR, IS_ORYA, IS_TAML, IS_TELU, IS_KNDA, IS_MLYM };
enum { SYL_CONSONANT, SYL_VOWEL, SYL_STANDALONE, SYL_SYMBOL, SYL_BROKEN, SYL_OTHER,
       /* USE (gebrochen = SYL_BROKEN, keine Silbe = SYL_OTHER) */
       SYL_U_VIRAMA, SYL_U_SAKOT, SYL_U_STANDARD, SYL_U_NUMJOIN, SYL_U_NUMERAL, SYL_U_SYMBOL, SYL_U_HIERO };

typedef struct indic_config {
    uint32_t tag_new, tag_old, virama;
    uint8_t reph_pos, reph_mode, blwf_post_only;
} indic_config;

static const indic_config k_indic[9] = {
    { TAG('d', 'e', 'v', '2'), TAG('d', 'e', 'v', 'a'), 0x094Du, IP_BEFORE_POST, REPH_IMPLICIT, 0 },
    { TAG('b', 'n', 'g', '2'), TAG('b', 'e', 'n', 'g'), 0x09CDu, IP_AFTER_SUB, REPH_IMPLICIT, 0 },
    { TAG('g', 'u', 'r', '2'), TAG('g', 'u', 'r', 'u'), 0x0A4Du, IP_BEFORE_SUB, REPH_IMPLICIT, 0 },
    { TAG('g', 'j', 'r', '2'), TAG('g', 'u', 'j', 'r'), 0x0ACDu, IP_BEFORE_POST, REPH_IMPLICIT, 0 },
    { TAG('o', 'r', 'y', '2'), TAG('o', 'r', 'y', 'a'), 0x0B4Du, IP_AFTER_MAIN, REPH_IMPLICIT, 0 },
    { TAG('t', 'm', 'l', '2'), TAG('t', 'a', 'm', 'l'), 0x0BCDu, IP_AFTER_POST, REPH_IMPLICIT, 0 },
    { TAG('t', 'e', 'l', '2'), TAG('t', 'e', 'l', 'u'), 0x0C4Du, IP_AFTER_POST, REPH_EXPLICIT, 1 },
    { TAG('k', 'n', 'd', '2'), TAG('k', 'n', 'd', 'a'), 0x0CCDu, IP_AFTER_POST, REPH_IMPLICIT, 1 },
    { TAG('m', 'l', 'm', '2'), TAG('m', 'l', 'y', 'm'), 0x0D4Du, IP_AFTER_MAIN, REPH_LOG_REPHA, 0 },
};

static int indic_script(uint32_t tag) {
    for (int k = 0; k < 9; ++k)
        if (tag == k_indic[k].tag_new || tag == k_indic[k].tag_old) return k;
    return -1;
}

typedef struct indic_plan {
    int script;
    const indic_config* cfg;
    uint32_t ls;       /* Sprachsystem in GSUB (0 = keins) */
    bool old_spec;     /* altes Skript-Tag ('deva' statt 'dev2') */
    bool rphf, pref;   /* Schrift hat die Features */
    uint32_t virama;   /* Glyphe des Virama */
} indic_plan;

/* Kategorie (unteres Byte) und Position (oberes Byte); fehlt = X, END. */
static uint32_t indic_props(uint32_t u) {
    uint32_t lo = 0, hi = sizeof ucd_indic_table / sizeof ucd_indic_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_indic_table[mid].lo) hi = mid;
        else if (u > ucd_indic_table[mid].hi) lo = mid + 1u;
        else return ucd_indic_table[mid].v;
    }
    return IC_X | (uint32_t)IP_END << 8;
}

/* Buchstabe, Mark oder Format (Allgemeine Kategorie L*, M*, Cf): kein Wortanfang danach. */
static bool word_char(uint32_t u) {
    if (ucd_is_mark(u) || ucd_ignorable(u)) return true;
    if ((u | 0x20u) >= 'a' && (u | 0x20u) <= 'z') return true;
    if (u >= 0xC0u && u <= 0x24Fu) return u != 0xD7u && u != 0xF7u;
    if (u >= 0x370u && u <= 0x52Fu) return true;
    if (u >= 0x900u && u <= 0xDFFu) {
        const uint32_t c = indic_props(u) & 0xFFu;
        return c != IC_X && c != IC_PLACEHOLDER;
    }
    return false;
}

#define ICF(c) (1u << (c))
#define IC_CONSONANT_FLAGS \
    (ICF(IC_C) | ICF(IC_CS) | ICF(IC_RA) | ICF(IC_CM) | ICF(IC_V) | ICF(IC_PLACEHOLDER) | ICF(IC_DOTTEDCIRCLE))
#define IC_JOINER_FLAGS (ICF(IC_ZWJ) | ICF(IC_ZWNJ))

/* Ligierte Glyphen gehören zu keiner Kategorie mehr (wie HarfBuzz). */
static bool is_one_of(const gaux* a, uint32_t flags) { return !(a->props & GP_LIGATED) && ((flags >> a->cat) & 1u); }
static bool is_consonant(const gaux* a) { return is_one_of(a, IC_CONSONANT_FLAGS); }
static bool is_halant(const gaux* a) { return is_one_of(a, ICF(IC_H)); }
static bool is_joiner(const gaux* a) { return is_one_of(a, IC_JOINER_FLAGS); }

/* Silbenregeln als kleiner Thompson-Automat. Zeichen: C Konsonant, R Ra,
 * V Vokal, N Nukta, H Halant, n ZWNJ, j ZWJ, M Matra, S Bindu/Visarga,
 * s SM nach der Basis, P Matra nach der Basis, A Akzent, D VD, p Platzhalter,
 * o Dotted Circle, r Register-Shifter, e Repha, m Medial, y Symbol,
 * c Konsonant mit Stacker, . beliebig. */
#define NFA_MAX 2048u
#define NFA_NONE 0xFFFFu
#define FRAG_OUT 64u

typedef struct nfa {
    uint64_t set[NFA_MAX];
    uint16_t out1[NFA_MAX], out2[NFA_MAX];
    uint8_t kind[NFA_MAX]; /* 0 Zeichen, 1 Verzweigung, 2 Ende */
    uint8_t accept[NFA_MAX];
    uint16_t starts[12];
    uint8_t types[12]; /* Silbenart je Regel (SYL_*) */
    uint32_t n, npat;
    const char* p;
    bool bad;
    uint8_t abc; /* Alphabet der Regeln: ABC_INDIC, ABC_KHMER, ABC_MYANMAR, ABC_USE */
} nfa;

enum { ABC_INDIC, ABC_KHMER, ABC_MYANMAR, ABC_USE };

typedef struct frag {
    uint16_t start, nout;
    uint16_t out[FRAG_OUT]; /* offene Ausgänge: Zustand * 2 + (0 = out1, 1 = out2) */
} frag;

/* Khmer-Kategorien (wie HarfBuzz): Konsonant, Ro, unabhängiger Vokal, Coeng,
 * Joiner, Platzhalter, Dotted Circle, Vokalzeichen nach Lage, Robat-Zeichen
 * und die beiden Gruppen von Zeichen nach der Silbe. */
enum { KC_X, KC_C, KC_RA, KC_V, KC_H, KC_ZWNJ, KC_ZWJ, KC_PH, KC_DC, KC_VPRE, KC_VBLW, KC_VABV, KC_VPST, KC_ROB,
       KC_XG, KC_YG };

static uint8_t khmer_cat(uint32_t u) {
    if (u >= 0x1780u && u <= 0x17A2u) return u == 0x179Au ? KC_RA : KC_C;
    if (u >= 0x17A3u && u <= 0x17B3u) return KC_V;
    if ((u >= 0x17E0u && u <= 0x17E9u) || u == 0x17D9u) return KC_PH;
    switch (u) {
    case 0x17B6u: case 0x17BFu: case 0x17C0u: case 0x17C4u: case 0x17C5u: return KC_VPST;
    case 0x17B7u: case 0x17B8u: case 0x17B9u: case 0x17BAu: case 0x17BEu: return KC_VABV;
    case 0x17BBu: case 0x17BCu: case 0x17BDu: return KC_VBLW;
    case 0x17C1u: case 0x17C2u: case 0x17C3u: return KC_VPRE;
    case 0x17C9u: case 0x17CAu: case 0x17CCu: return KC_ROB;
    case 0x17C6u: case 0x17CBu: case 0x17CDu: case 0x17CEu: case 0x17CFu: case 0x17D0u: case 0x17D1u: return KC_XG;
    case 0x17C7u: case 0x17C8u: case 0x17D3u: case 0x17DDu: return KC_YG;
    case 0x17D2u: return KC_H;
    default: break;
    }
    /* Zeichen anderer Schriften mit ihrer indischen Kategorie (wie HarfBuzz) */
    switch (indic_props(u) & 0xFFu) {
    case IC_C: return KC_C;
    case IC_RA: return KC_RA;
    case IC_V: return KC_V;
    case IC_H: return KC_H;
    case IC_ZWNJ: return KC_ZWNJ;
    case IC_ZWJ: return KC_ZWJ;
    case IC_PLACEHOLDER: return KC_PH;
    case IC_DOTTEDCIRCLE: return KC_DC;
    default: return KC_X;
    }
}

/* Myanmar-Kategorien (wie HarfBuzz, kompakt nummeriert). */
enum { MC_X, MC_C, MC_IV, MC_DB, MC_H, MC_ZWNJ, MC_ZWJ, MC_SM, MC_A, MC_GB, MC_DC, MC_RA, MC_CS, MC_VABV, MC_VBLW,
       MC_VPRE, MC_VPST, MC_AS, MC_MH, MC_MR, MC_MW, MC_MY, MC_PT, MC_VS, MC_ML, MC_SMPST };

typedef struct my_range {
    uint32_t lo, hi;
    uint8_t cat;
} my_range;

static uint8_t myanmar_cat(uint32_t u) {
    static const my_range r[] = {
        { 0x1000, 0x1003, MC_C },    { 0x1004, 0x1004, MC_RA },   { 0x1005, 0x101A, MC_C },    { 0x101B, 0x101B, MC_RA },
        { 0x101C, 0x1020, MC_C },    { 0x1021, 0x102A, MC_IV },   { 0x102B, 0x102C, MC_VPST }, { 0x102D, 0x102E, MC_VABV },
        { 0x102F, 0x1030, MC_VBLW }, { 0x1031, 0x1031, MC_VPRE }, { 0x1032, 0x1032, MC_A },    { 0x1033, 0x1035, MC_VABV },
        { 0x1036, 0x1036, MC_A },    { 0x1037, 0x1037, MC_DB },   { 0x1038, 0x1038, MC_SM },   { 0x1039, 0x1039, MC_H },
        { 0x103A, 0x103A, MC_AS },   { 0x103B, 0x103B, MC_MY },   { 0x103C, 0x103C, MC_MR },   { 0x103D, 0x103D, MC_MW },
        { 0x103E, 0x103E, MC_MH },   { 0x103F, 0x103F, MC_C },    { 0x1040, 0x104B, MC_GB },   { 0x104E, 0x104E, MC_C },
        { 0x1050, 0x1051, MC_C },    { 0x1052, 0x1055, MC_IV },   { 0x1056, 0x1057, MC_VPST }, { 0x1058, 0x1059, MC_VBLW },
        { 0x105A, 0x105A, MC_RA },   { 0x105B, 0x105D, MC_C },    { 0x105E, 0x105F, MC_MY },   { 0x1060, 0x1060, MC_ML },
        { 0x1061, 0x1061, MC_C },    { 0x1062, 0x1062, MC_VPST }, { 0x1063, 0x1064, MC_PT },   { 0x1065, 0x1066, MC_C },
        { 0x1067, 0x1068, MC_VPST }, { 0x1069, 0x106D, MC_PT },   { 0x106E, 0x1070, MC_C },    { 0x1071, 0x1074, MC_VABV },
        { 0x1075, 0x1081, MC_C },    { 0x1082, 0x1082, MC_MW },   { 0x1083, 0x1083, MC_VPST }, { 0x1084, 0x1084, MC_VPRE },
        { 0x1085, 0x1086, MC_VABV }, { 0x1087, 0x108D, MC_SM },   { 0x108E, 0x108E, MC_C },    { 0x108F, 0x108F, MC_SM },
        { 0x1090, 0x1099, MC_GB },   { 0x109A, 0x109C, MC_SM },   { 0x109D, 0x109D, MC_VABV }, { 0xA9E0, 0xA9E4, MC_C },
        { 0xA9E5, 0xA9E5, MC_VABV }, { 0xA9E7, 0xA9EF, MC_C },    { 0xA9F0, 0xA9F9, MC_GB },   { 0xA9FA, 0xA9FE, MC_C },
        { 0xAA60, 0xAA6F, MC_C },    { 0xAA71, 0xAA73, MC_C },    { 0xAA74, 0xAA76, MC_GB },   { 0xAA7A, 0xAA7A, MC_C },
        { 0xAA7B, 0xAA7B, MC_PT },   { 0xAA7C, 0xAA7D, MC_DB },   { 0xAA7E, 0xAA7F, MC_C },    { 0xFE00, 0xFE0F, MC_VS },
        { 0x116D0, 0x116E3, MC_GB },
    };
    for (uint32_t k = 0; k < sizeof r / sizeof r[0]; ++k)
        if (u >= r[k].lo && u <= r[k].hi) return r[k].cat;
    if (u == 0xB2u || u == 0xB3u || u == 0x2074u || (u >= 0x2082u && u <= 0x2084u)) return MC_SMPST;
    /* Zeichen anderer Schriften mit ihrer indischen Kategorie (wie HarfBuzz) */
    switch (indic_props(u) & 0xFFu) {
    case IC_C: return MC_C;
    case IC_RA: return MC_RA;
    case IC_V: return MC_IV;
    case IC_N: return MC_DB;
    case IC_H: return MC_H;
    case IC_ZWNJ: return MC_ZWNJ;
    case IC_ZWJ: return MC_ZWJ;
    case IC_SM: return MC_SM;
    case IC_A: case IC_VD: return MC_A;
    case IC_PLACEHOLDER: return MC_GB;
    case IC_DOTTEDCIRCLE: return MC_DC;
    case IC_CS: return MC_CS;
    case IC_SMPST: return MC_SMPST;
    default: return MC_X;
    }
}

/* USE: ein Zeichen je Kategorie in der Reihenfolge von UC_* (siehe U_* unten). */
static const char k_use_sym[] = "OBNgcUHhzwR1234567890abdefijklCImnpSGJqrVMsK";

static uint64_t nfa_symbol_use(char c) {
    for (uint32_t k = 0; k_use_sym[k]; ++k)
        if (k_use_sym[k] == c) return (uint64_t)1 << k;
    return ~(uint64_t)0; /* '.' */
}

static uint64_t nfa_symbol_myanmar(char c) {
    static const char sym[] = "CIDHnjSAGoRcabLPshrwyTvlQ";
    for (uint32_t k = 0; sym[k]; ++k)
        if (sym[k] == c) return (uint64_t)1u << (k + 1u);
    return ~(uint64_t)0; /* '.' */
}

static uint64_t nfa_symbol_khmer(char c) {
    switch (c) {
    case 'C': return ICF(KC_C);
    case 'R': return ICF(KC_RA);
    case 'V': return ICF(KC_V);
    case 'H': return ICF(KC_H);
    case 'n': return ICF(KC_ZWNJ);
    case 'j': return ICF(KC_ZWJ);
    case 'p': return ICF(KC_PH);
    case 'o': return ICF(KC_DC);
    case 'L': return ICF(KC_VPRE);
    case 'B': return ICF(KC_VBLW);
    case 'A': return ICF(KC_VABV);
    case 'P': return ICF(KC_VPST);
    case 't': return ICF(KC_ROB);
    case 'x': return ICF(KC_XG);
    case 'y': return ICF(KC_YG);
    default: return ~(uint64_t)0; /* '.' */
    }
}

static uint64_t nfa_symbol(char c) {
    switch (c) {
    case 'C': return ICF(IC_C);
    case 'R': return ICF(IC_RA);
    case 'V': return ICF(IC_V);
    case 'N': return ICF(IC_N);
    case 'H': return ICF(IC_H);
    case 'n': return ICF(IC_ZWNJ);
    case 'j': return ICF(IC_ZWJ);
    case 'M': return ICF(IC_M);
    case 'S': return ICF(IC_SM);
    case 's': return ICF(IC_SMPST);
    case 'P': return ICF(IC_MPST);
    case 'A': return ICF(IC_A);
    case 'D': return ICF(IC_VD);
    case 'p': return ICF(IC_PLACEHOLDER);
    case 'o': return ICF(IC_DOTTEDCIRCLE);
    case 'r': return ICF(IC_RS);
    case 'e': return ICF(IC_REPHA);
    case 'm': return ICF(IC_CM);
    case 'y': return ICF(IC_SYMBOL);
    case 'c': return ICF(IC_CS);
    default: return ~(uint64_t)0; /* '.' */
    }
}

static uint16_t nfa_state(nfa* m, uint8_t kind, uint64_t set) {
    if (m->n >= NFA_MAX) {
        m->bad = true;
        return 0;
    }
    const uint16_t st = (uint16_t)m->n++;
    m->kind[st] = kind;
    m->set[st] = set;
    m->out1[st] = m->out2[st] = NFA_NONE;
    m->accept[st] = 0;
    return st;
}

static void frag_add(nfa* m, frag* f, uint32_t o) {
    if (f->nout >= FRAG_OUT) m->bad = true;
    else f->out[f->nout++] = (uint16_t)o;
}

static void frag_patch(nfa* m, const frag* f, uint16_t to) {
    for (uint32_t k = 0; k < f->nout; ++k) {
        if (f->out[k] & 1u) m->out2[f->out[k] >> 1] = to;
        else m->out1[f->out[k] >> 1] = to;
    }
}

static void nfa_alt(nfa* m, frag* out);

static uint64_t nfa_sym(const nfa* m, char c) {
    return m->abc == ABC_KHMER     ? nfa_symbol_khmer(c)
           : m->abc == ABC_MYANMAR ? nfa_symbol_myanmar(c)
           : m->abc == ABC_USE     ? nfa_symbol_use(c)
                                   : nfa_symbol(c);
}

static void nfa_atom(nfa* m, frag* out) {
    const char c = *m->p;
    if (c == '(') {
        ++m->p;
        nfa_alt(m, out);
        if (*m->p == ')') ++m->p;
        else m->bad = true;
        return;
    }
    uint64_t set = 0;
    if (c == '[') {
        for (++m->p; *m->p && *m->p != ']'; ++m->p) set |= nfa_sym(m, *m->p);
        if (*m->p) ++m->p;
    } else {
        set = nfa_sym(m, c);
        ++m->p;
    }
    const uint16_t st = nfa_state(m, 0, set);
    out->start = st;
    out->nout = 0;
    frag_add(m, out, st * 2u);
}

static void nfa_rep(nfa* m, frag* f) {
    nfa_atom(m, f);
    while (*m->p == '?' || *m->p == '*') {
        const char op = *m->p++;
        const uint16_t sp = nfa_state(m, 1, 0);
        m->out1[sp] = f->start;
        if (op == '*') {
            frag_patch(m, f, sp);
            f->nout = 0;
        }
        f->start = sp;
        frag_add(m, f, sp * 2u + 1u);
    }
}

static void nfa_cat(nfa* m, frag* f) {
    bool have = false;
    while (*m->p && *m->p != '|' && *m->p != ')' && !m->bad) {
        frag g;
        nfa_rep(m, &g);
        if (!have) {
            *f = g;
            have = true;
        } else {
            frag_patch(m, f, g.start);
            f->nout = g.nout;
            memcpy(f->out, g.out, g.nout * sizeof g.out[0]);
        }
    }
    if (!have) { /* leer */
        const uint16_t sp = nfa_state(m, 1, 0);
        f->start = sp;
        f->nout = 0;
        frag_add(m, f, sp * 2u);
    }
}

static void nfa_alt(nfa* m, frag* f) {
    nfa_cat(m, f);
    while (*m->p == '|' && !m->bad) {
        ++m->p;
        frag g;
        nfa_cat(m, &g);
        const uint16_t sp = nfa_state(m, 1, 0);
        m->out1[sp] = f->start;
        m->out2[sp] = g.start;
        f->start = sp;
        for (uint32_t k = 0; k < g.nout; ++k) frag_add(m, f, g.out[k]);
    }
}

#define I_CN "[CR]j?((n?r)?(NN?)?)?"
#define I_N "((n?r)?(NN?)?)"
#define I_HALANT "([jn]?H(jN?)?)"
#define I_MATRA "([jn]*(M|[Ss]?P)N?H?)"
#define I_TAIL "(([jn]?[Ss][Ss]?n?)?[AD]*)"
#define I_COMPLEX "((" I_HALANT I_CN ")*m?(" I_HALANT "|Hn|" I_MATRA "*)" I_TAIL ")"

/* Khmer (wie HarfBuzz): Konsonant mit Robat, Gruppen von Zeichen, Matras
 * nach Lage, Coeng + Konsonant. */
#define K_CN "([CRV]([jn]?t)?)"
#define K_X "(([jn]*x)*)"
#define K_MATRA "(L?" K_X "B?" K_X "([jn]?A)?" K_X "P?)"
#define K_TAIL "(" K_X K_MATRA K_X "(H[CRV])?y*)"
#define K_BROKEN "(t?(H" K_CN ")*(H|" K_TAIL "))"

/* Myanmar (wie HarfBuzz): Kinzi, Medials, Vokalgruppen, Ton und Zeichen nach der Silbe. */
#define M_MEDIAL "(y?s?r?((wh?l?|hl?|l)s?)?)"
#define M_MAIN "((Lv?)*a*b*A*(Ds?)?)"
#define M_POST "(Ph?l?s*a*A*(Ds?)?)"
#define M_TAIL "((H[CRI]v?)*(H|(s*" M_MEDIAL M_MAIN M_POST "*((TA*D?s?)|[SQ])*[jn]?)))"

/* USE (wie HarfBuzz 15): Symbole je Kategorie (k_use_sym), Bausteine der Silben. */
#define U_H "[HVIS]" /* H, HVM, IS, Sk */
#define U_CM "(0*a*((" U_H "B|U)0*a*)*)"
#define U_MIDDLE "(" U_CM "(9?6?7?8?)((1*b*d*e*)|H)(V?2*f*i*j*)(SB)*)"
#define U_CTAIL "(" U_MIDDLE "(3*4*5*)((m*n*)|p?))"
#define U_NJTAIL "((hN)*h)"
#define U_NUMTAIL "(hN(hN)*)"
#define U_SYMTAIL "((kk*l*)|ll*)"
#define U_VTTAIL "(" U_CM "[IK])"
#define U_SKTAIL "(" U_MIDDLE "S)"
#define U_TAIL "(" U_CTAIL "|" U_SKTAIL "|" U_SYMTAIL "|" U_VTTAIL ")"
#define U_START "([RC]?[Bg])"

static void nfa_build(nfa* m, uint8_t abc) {
    static const char* const indic[6] = {
        "[ec]?" I_CN I_COMPLEX,                       /* Konsonantensilbe */
        "(RH|e)?V" I_N "?(j|" I_COMPLEX ")",          /* Vokalsilbe */
        "([ec]?p|(RH|e)?o)" I_N "?" I_COMPLEX,        /* allein stehend */
        "yN?" I_TAIL,                                 /* Symbol */
        "(RH|e)?" I_N "?" I_COMPLEX,                  /* gebrochen */
        ".",                                          /* anderes */
    };
    static const uint8_t indic_types[6] = { SYL_CONSONANT, SYL_VOWEL, SYL_STANDALONE, SYL_SYMBOL, SYL_BROKEN, SYL_OTHER };
    static const char* const kh[3] = { "(" K_CN "|[po])" K_BROKEN, K_BROKEN, "." };
    static const uint8_t kh_types[3] = { SYL_CONSONANT, SYL_BROKEN, SYL_OTHER };
    static const char* const my[4] = { "((RsH|c)?[CRIGo]v?" M_TAIL ")", "[jn]", "((RsH)?v?" M_TAIL ")", "." };
    static const uint8_t my_types[4] = { SYL_CONSONANT, SYL_OTHER, SYL_BROKEN, SYL_OTHER };
    static const char* const use[10] = {
        U_START U_VTTAIL "z?",                                  /* endet mit Virama */
        U_START U_SKTAIL "z?",                                  /* endet mit Sakot */
        U_START U_CTAIL "z?",                                   /* Standard */
        "N" U_NJTAIL "z?",                                      /* Zahl mit Zahl-Joiner am Ende */
        "N" U_NUMTAIL "?z?",                                    /* Zahl */
        "[Ogq]" U_TAIL "z?",                                    /* Symbol */
        "q*Gs?M?r*(Jq*(Gs?M?r*)?)*z?",                          /* Hieroglyphen */
        "p",                                                    /* FMPst allein */
        "R?(" U_TAIL "|" U_NJTAIL "|" U_NUMTAIL ")z?",          /* gebrochen */
        ".",                                                    /* anderes */
    };
    static const uint8_t use_types[10] = { SYL_U_VIRAMA, SYL_U_SAKOT,  SYL_U_STANDARD, SYL_U_NUMJOIN, SYL_U_NUMERAL,
                                           SYL_U_SYMBOL, SYL_U_HIERO,  SYL_OTHER,      SYL_BROKEN,    SYL_OTHER };
    const char* const* patterns = abc == ABC_KHMER ? kh : abc == ABC_MYANMAR ? my : abc == ABC_USE ? use : indic;
    const uint8_t* types = abc == ABC_KHMER     ? kh_types
                           : abc == ABC_MYANMAR ? my_types
                           : abc == ABC_USE     ? use_types
                                                : indic_types;
    m->n = 0;
    m->bad = false;
    m->abc = abc;
    m->npat = abc == ABC_KHMER ? 3u : abc == ABC_MYANMAR ? 4u : abc == ABC_USE ? 10u : 6u;
    for (uint32_t k = 0; k < m->npat; ++k) {
        frag f;
        m->types[k] = types[k];
        m->p = patterns[k];
        nfa_alt(m, &f);
        const uint16_t acc = nfa_state(m, 2, 0);
        m->accept[acc] = (uint8_t)k;
        frag_patch(m, &f, acc);
        m->starts[k] = f.start;
    }
}

static void nfa_add(const nfa* m, uint8_t* on, uint16_t* list, uint32_t* n, uint16_t st, uint16_t* stack) {
    uint32_t sp = 0;
    stack[sp++] = st;
    while (sp) {
        const uint16_t x = stack[--sp];
        if (x == NFA_NONE || on[x]) continue;
        on[x] = 1;
        if (m->kind[x] == 1) {
            if (sp + 2u <= NFA_MAX) {
                stack[sp++] = m->out2[x];
                stack[sp++] = m->out1[x];
            }
        } else {
            list[(*n)++] = x;
        }
    }
}

/* Silben finden: längster Treffer, bei Gleichstand die frühere Regel. */
/* Arbeitsspeicher des Automaten (auf dem Heap: für USE zu groß für den Stack). */
typedef struct nfa_work {
    nfa m;
    uint8_t on[NFA_MAX];
    uint16_t cur[NFA_MAX], next[NFA_MAX], stack[NFA_MAX];
} nfa_work;

/* Silben nach den Regeln des Alphabets abc (längste Übereinstimmung, bei
 * Gleichstand die frühere Regel). USE wie HarfBuzz: CGJ und ein ZWNJ vor
 * einer Mark sieht der Automat nicht, sie gehören zur Silbe davor (am
 * Anfang zu keiner). u = Zeichen. */
static void indic_syllables(gaux* aux, const uint32_t* u, uint32_t count, uint8_t abc) {
    const size_t idx_bytes = (size_t)count * sizeof(uint32_t);
    nfa_work* w = (nfa_work*)galloc(sizeof *w);
    uint32_t* idx = (uint32_t*)galloc(idx_bytes);
    if (!w || !idx) {
        gfree(w, sizeof *w);
        gfree(idx, idx_bytes);
        for (uint32_t k = 0; k < count; ++k) aux[k].syl = k + 1u, aux[k].stype = SYL_OTHER;
        return;
    }
    nfa* m = &w->m;
    nfa_build(m, abc);
    uint32_t n = 0;
    for (uint32_t k = 0; k < count; ++k) {
        if (abc == ABC_USE && aux[k].cat == UC_CGJ) continue;
        if (abc == ABC_USE && aux[k].cat == UC_ZWNJ) {
            uint32_t j = k + 1u;
            while (j < count && aux[j].cat == UC_CGJ) ++j;
            if (j < count && ucd_is_mark(u[j])) continue;
        }
        idx[n++] = k;
    }
    uint32_t serial = 0;
    if (n && idx[0]) { /* Übersprungene am Anfang: eigene Einheit ohne Silbe */
        ++serial;
        for (uint32_t k = 0; k < idx[0]; ++k) aux[k].syl = serial, aux[k].stype = SYL_OTHER;
    }
    for (uint32_t i = 0; i < n;) {
        uint32_t best = 1, best_pat = m->npat - 1u;
        if (!m->bad) {
            uint32_t nc = 0;
            memset(w->on, 0, m->n);
            for (uint32_t k = 0; k < m->npat; ++k) nfa_add(m, w->on, w->cur, &nc, m->starts[k], w->stack);
            best = 0;
            for (uint32_t j = i;; ++j) {
                for (uint32_t k = 0; k < nc; ++k) {
                    const uint16_t x = w->cur[k];
                    if (m->kind[x] != 2 || j == i) continue;
                    if (j - i > best || (j - i == best && m->accept[x] < best_pat)) {
                        best = j - i;
                        best_pat = m->accept[x];
                    }
                }
                if (j == n || !nc) break;
                uint32_t nn = 0;
                memset(w->on, 0, m->n);
                const uint32_t cat = aux[idx[j]].cat;
                for (uint32_t k = 0; k < nc; ++k) {
                    const uint16_t x = w->cur[k];
                    if (m->kind[x] == 0 && ((m->set[x] >> cat) & 1u)) nfa_add(m, w->on, w->next, &nn, m->out1[x], w->stack);
                }
                memcpy(w->cur, w->next, nn * sizeof w->cur[0]);
                nc = nn;
            }
            if (!best) best = 1, best_pat = m->npat - 1u;
        }
        ++serial;
        uint8_t type = m->bad ? (uint8_t)SYL_OTHER : m->types[best_pat];
        /* Myanmar: ein einzelnes SMPst ist keine gebrochene Silbe (wie HarfBuzz) */
        if (abc == ABC_MYANMAR && best == 1u && type == SYL_BROKEN && aux[idx[i]].cat == MC_SMPST) type = SYL_OTHER;
        const uint32_t from = idx[i], to = i + best < n ? idx[i + best] : count;
        for (uint32_t k = from; k < to; ++k) {
            aux[k].syl = serial;
            aux[k].stype = type;
        }
        i += best;
    }
    for (uint32_t k = 0; k < count && !n; ++k) aux[k].syl = 1u, aux[k].stype = SYL_OTHER; /* nur Übersprungene */
    gfree(w, sizeof *w);
    gfree(idx, idx_bytes);
}

/* Glyphen samt Cluster und Zusatzdaten umstellen. */
static void gmove(shaper* s, uint32_t from, uint32_t to) {
    if (from == to) return;
    const uint32_t g = s->g[from], cl = s->cl ? s->cl[from] : 0;
    const gaux a = s->aux[from];
    if (from < to) {
        memmove(s->g + from, s->g + from + 1, (to - from) * sizeof *s->g);
        if (s->cl) memmove(s->cl + from, s->cl + from + 1, (to - from) * sizeof *s->cl);
        memmove(s->aux + from, s->aux + from + 1, (to - from) * sizeof *s->aux);
    } else {
        memmove(s->g + to + 1, s->g + to, (from - to) * sizeof *s->g);
        if (s->cl) memmove(s->cl + to + 1, s->cl + to, (from - to) * sizeof *s->cl);
        memmove(s->aux + to + 1, s->aux + to, (from - to) * sizeof *s->aux);
    }
    s->g[to] = g;
    if (s->cl) s->cl[to] = cl;
    s->aux[to] = a;
}

static void greverse(shaper* s, uint32_t a, uint32_t b) {
    for (; a + 1u < b; ++a, --b) {
        const uint32_t g = s->g[a];
        s->g[a] = s->g[b - 1u];
        s->g[b - 1u] = g;
        if (s->cl) {
            const uint32_t c = s->cl[a];
            s->cl[a] = s->cl[b - 1u];
            s->cl[b - 1u] = c;
        }
        const gaux x = s->aux[a];
        s->aux[a] = s->aux[b - 1u];
        s->aux[b - 1u] = x;
    }
}

static uint8_t consonant_position(const nhal_ttf_font* f, const indic_plan* P, uint32_t g) {
    const uint32_t gl[3] = { P->virama, g, P->virama };
    const uint32_t blwf = TAG('b', 'l', 'w', 'f'), vatu = TAG('v', 'a', 't', 'u'), pstf = TAG('p', 's', 't', 'f'),
                   pref = TAG('p', 'r', 'e', 'f');
    if (would_substitute(f, P->ls, blwf, gl, 2) || would_substitute(f, P->ls, blwf, gl + 1, 2) ||
        would_substitute(f, P->ls, vatu, gl, 2) || would_substitute(f, P->ls, vatu, gl + 1, 2))
        return IP_BELOW_C;
    if (would_substitute(f, P->ls, pstf, gl, 2) || would_substitute(f, P->ls, pstf, gl + 1, 2)) return IP_POST_C;
    if (would_substitute(f, P->ls, pref, gl, 2) || would_substitute(f, P->ls, pref, gl + 1, 2)) return IP_POST_C;
    return IP_BASE_C;
}

static void indic_initial_syllable(shaper* s, const indic_plan* P, uint32_t start, uint32_t end) {
    gaux* A = s->aux;
    const nhal_ttf_font* f = s->f;
    if (A[start].stype == SYL_SYMBOL || A[start].stype == SYL_OTHER) return;
    /* Kannada: Ra, H, ZWJ wie Ra, ZWJ, H */
    if (P->script == IS_KNDA && start + 3u <= end && is_one_of(&A[start], ICF(IC_RA)) &&
        is_one_of(&A[start + 1u], ICF(IC_H)) && is_one_of(&A[start + 2u], ICF(IC_ZWJ))) {
        merge_clusters(s, start + 1u, start + 3u);
        gmove(s, start + 2u, start + 1u);
    }
    /* 1. Basis-Konsonant finden */
    uint32_t base = end, limit = start;
    bool has_reph = false;
    const uint8_t mode = P->cfg->reph_mode;
    if (P->rphf && start + 3u <= end &&
        ((mode == REPH_IMPLICIT && !is_joiner(&A[start + 2u])) || (mode == REPH_EXPLICIT && A[start + 2u].cat == IC_ZWJ))) {
        const uint32_t gl[3] = { s->g[start], s->g[start + 1u], mode == REPH_EXPLICIT ? s->g[start + 2u] : 0 };
        if (would_substitute(f, P->ls, TAG('r', 'p', 'h', 'f'), gl, 2) ||
            (mode == REPH_EXPLICIT && would_substitute(f, P->ls, TAG('r', 'p', 'h', 'f'), gl, 3))) {
            limit += 2u;
            while (limit < end && is_joiner(&A[limit])) ++limit;
            base = start;
            has_reph = true;
        }
    } else if (mode == REPH_LOG_REPHA && A[start].cat == IC_REPHA) {
        limit += 1u;
        while (limit < end && is_joiner(&A[limit])) ++limit;
        base = start;
        has_reph = true;
    }
    {
        uint32_t i = end;
        bool seen_below = false;
        do {
            --i;
            if (is_consonant(&A[i])) {
                if (A[i].pos != IP_BELOW_C && (A[i].pos != IP_POST_C || seen_below)) {
                    base = i;
                    break;
                }
                if (A[i].pos == IP_BELOW_C) seen_below = true;
                base = i;
            } else if (start < i && A[i].cat == IC_ZWJ && A[i - 1u].cat == IC_H) {
                break; /* ZWJ nach Halant verlangt Halbform */
            }
        } while (i > limit);
    }
    if (has_reph && base == start && limit - base <= 2u) has_reph = false; /* kein weiterer Konsonant */

    for (uint32_t i = start; i < base; ++i) A[i].pos = A[i].pos < IP_PRE_C ? A[i].pos : (uint8_t)IP_PRE_C;
    if (base < end) A[base].pos = IP_BASE_C;
    if (has_reph) A[start].pos = IP_RA_TO_BECOME_REPH;
    /* Altes Schema: erstes Halant nach der Basis hinter den letzten Konsonanten */
    if (P->old_spec) {
        const bool no_double = P->script == IS_KNDA;
        for (uint32_t i = base + 1u; i < end; ++i)
            if (A[i].cat == IC_H) {
                uint32_t j;
                for (j = end - 1u; j > i; --j)
                    if (is_consonant(&A[j]) || (no_double && A[j].cat == IC_H)) break;
                if (A[j].cat != IC_H && j > i) gmove(s, i, j);
                break;
            }
    }
    /* Kleine Zeichen hängen am vorigen */
    {
        uint8_t last_pos = IP_START;
        for (uint32_t i = start; i < end; ++i) {
            if (ICF(A[i].cat) & (IC_JOINER_FLAGS | ICF(IC_N) | ICF(IC_RS) | ICF(IC_CM) | ICF(IC_H))) {
                A[i].pos = last_pos;
                if (A[i].cat == IC_H && A[i].pos == IP_PRE_M) {
                    for (uint32_t j = i; j > start; --j)
                        if (A[j - 1u].pos != IP_PRE_M) {
                            A[i].pos = A[j - 1u].pos;
                            break;
                        }
                }
            } else if (A[i].pos != IP_SMVD) {
                if (A[i].cat == IC_MPST && i > start && A[i - 1u].cat == IC_SM) A[i - 1u].pos = A[i].pos;
                last_pos = A[i].pos;
            }
        }
    }
    /* Konsonanten nach der Basis übernehmen alles davor seit dem letzten Konsonanten oder Matra */
    {
        uint32_t last = base;
        for (uint32_t i = base + 1u; i < end; ++i) {
            if (is_consonant(&A[i])) {
                for (uint32_t j = last + 1u; j < i; ++j)
                    if (A[j].pos < IP_SMVD) A[j].pos = A[i].pos;
                last = i;
            } else if (ICF(A[i].cat) & (ICF(IC_M) | ICF(IC_MPST))) {
                last = i;
            }
        }
    }
    /* Sortieren (stabil); syl merkt sich die alte Stelle für die Cluster */
    {
        const uint32_t syl = A[start].syl;
        for (uint32_t i = start; i < end; ++i) A[i].syl = i - start;
        for (uint32_t i = start + 1u; i < end; ++i) {
            uint32_t j = i;
            while (j > start && A[j - 1u].pos > A[i].pos) --j;
            gmove(s, i, j);
        }
        uint32_t first_left = end, last_left = end;
        base = end;
        for (uint32_t i = start; i < end; ++i) {
            if (A[i].pos == IP_BASE_C) {
                base = i;
                break;
            }
            if (A[i].pos == IP_PRE_M) {
                if (first_left == end) first_left = i;
                last_left = i;
            }
        }
        if (first_left < last_left) { /* mehrere linke Matras: Reihenfolge umdrehen */
            greverse(s, first_left, last_left + 1u);
            uint32_t i = first_left;
            for (uint32_t j = i; j <= last_left; ++j)
                if (ICF(A[j].cat) & (ICF(IC_M) | ICF(IC_MPST))) {
                    greverse(s, i, j + 1u);
                    i = j + 1u;
                }
        }
        if (P->old_spec || end - start > 127u) {
            merge_clusters(s, base, end);
        } else {
            for (uint32_t i = base; i < end; ++i)
                if (A[i].syl != 255u) {
                    uint32_t lo = i, hi = i, j = start + A[i].syl;
                    while (j != i && j < end) {
                        lo = j < lo ? j : lo;
                        hi = j > hi ? j : hi;
                        const uint32_t nx = start + A[j].syl;
                        A[j].syl = 255u;
                        j = nx;
                    }
                    merge_clusters(s, base > lo ? base : lo, hi + 1u);
                }
        }
        for (uint32_t i = start; i < end; ++i) A[i].syl = syl;
    }
    /* Masken */
    for (uint32_t i = start; i < end && A[i].pos == IP_RA_TO_BECOME_REPH; ++i) A[i].mask |= IND_RPHF;
    uint16_t m = IND_HALF;
    if (!P->old_spec && !P->cfg->blwf_post_only) m |= IND_BLWF;
    for (uint32_t i = start; i < base; ++i) A[i].mask |= m;
    for (uint32_t i = base + 1u; i < end; ++i) A[i].mask |= IND_BLWF | IND_ABVF | IND_PSTF;
    if (P->old_spec && P->script == IS_DEVA) { /* Augenwimper-Ra im alten Schema */
        for (uint32_t i = start; i + 1u < base; ++i)
            if (A[i].cat == IC_RA && A[i + 1u].cat == IC_H && (i + 2u == base || A[i + 2u].cat != IC_ZWJ)) {
                A[i].mask |= IND_BLWF;
                A[i + 1u].mask |= IND_BLWF;
            }
    }
    if (P->pref && base + 2u < end) {
        for (uint32_t i = base + 1u; i + 1u < end; ++i) {
            const uint32_t gl[2] = { s->g[i], s->g[i + 1u] };
            if (would_substitute(f, P->ls, TAG('p', 'r', 'e', 'f'), gl, 2)) {
                A[i].mask |= IND_PREF;
                A[i + 1u].mask |= IND_PREF;
                break;
            }
        }
    }
    /* ZWNJ verhindert die Halbform davor */
    for (uint32_t i = start + 1u; i < end; ++i)
        if (is_joiner(&A[i])) {
            const bool non_joiner = A[i].cat == IC_ZWNJ;
            uint32_t j = i;
            do {
                --j;
                if (non_joiner) A[j].mask &= (uint16_t)~IND_HALF;
            } while (j > start && !is_consonant(&A[j]));
        }
}

static void indic_initial(shaper* s, const indic_plan* P) {
    gaux* A = s->aux;
    uint32_t seen_g[8];
    uint8_t seen_pos[8];
    uint32_t seen = 0; /* Position je Glyphe merken (die Prüfung kostet bei großen Schriften) */
    for (uint32_t i = 0; i < s->n; ++i) {
        if (A[i].pos != IP_BASE_C) continue;
        uint32_t k = 0;
        while (k < seen && k < 8u && seen_g[k] != s->g[i]) ++k;
        if (k == seen || k == 8u) {
            k = seen++ % 8u;
            seen_g[k] = s->g[i];
            seen_pos[k] = consonant_position(s->f, P, s->g[i]);
        }
        A[i].pos = seen_pos[k];
    }
    /* Gebrochene Silben: Dotted Circle davor (nach einem Repha) */
    const uint32_t dc = tt_glyph_index(s->f, 0x25CCu);
    if (dc) {
        uint32_t last = 0;
        for (uint32_t i = 0; i < s->n && !s->overflow; ++i) {
            if (A[i].stype != SYL_BROKEN || A[i].syl == last) continue;
            last = A[i].syl;
            gaux a = A[i];
            const uint32_t cl = s->cl ? s->cl[i] : 0;
            uint32_t j = i;
            while (j < s->n && A[j].syl == last && A[j].cat == IC_REPHA) ++j;
            if (!splice(s, j, 0, &dc, 1)) break;
            a.cat = IC_DOTTEDCIRCLE;
            a.pos = IP_END;
            a.props = GP_NOCLASS;
            A = s->aux;
            A[j] = a;
            if (s->cl) s->cl[j] = cl;
            i = j;
        }
    }
    for (uint32_t i = 0; i < s->n;) {
        uint32_t e = i + 1u;
        while (e < s->n && A[e].syl == A[i].syl) ++e;
        indic_initial_syllable(s, P, i, e);
        i = e;
    }
}

static bool ligated_only(const gaux* a) { return (a->props & GP_LIGATED) && !(a->props & GP_MULTIPLIED); }

static void indic_final_syllable(shaper* s, const indic_plan* P, uint32_t start, uint32_t end) {
    gaux* A = s->aux;
    /* Verlorenes Halant wiederfinden (Ligatur, danach vervielfacht) */
    if (P->virama)
        for (uint32_t i = start; i < end; ++i)
            if (s->g[i] == P->virama && (A[i].props & GP_LIGATED) && (A[i].props & GP_MULTIPLIED)) {
                A[i].cat = IC_H;
                A[i].props &= (uint8_t)~(GP_LIGATED | GP_MULTIPLIED);
            }
    bool try_pref = P->pref;
    const bool mlym = P->script == IS_MLYM, taml = P->script == IS_TAML;
    uint32_t base;
    for (base = start; base < end; ++base)
        if (A[base].pos >= IP_BASE_C) {
            if (try_pref && base + 1u < end) {
                for (uint32_t i = base + 1u; i < end; ++i)
                    if (A[i].mask & IND_PREF) {
                        if (!((A[i].props & GP_SUBST) && ligated_only(&A[i]))) {
                            base = i;
                            while (base < end && is_halant(&A[base])) ++base;
                            if (base < end) A[base].pos = IP_BASE_C;
                            try_pref = false;
                        }
                        break;
                    }
                if (base == end) break;
            }
            if (mlym) { /* nicht gebildete untere Formen überspringen */
                for (uint32_t i = base + 1u; i < end; ++i) {
                    while (i < end && is_joiner(&A[i])) ++i;
                    if (i == end || !is_halant(&A[i])) break;
                    ++i;
                    while (i < end && is_joiner(&A[i])) ++i;
                    if (i < end && is_consonant(&A[i]) && A[i].pos == IP_BELOW_C) {
                        base = i;
                        A[base].pos = IP_BASE_C;
                    }
                }
            }
            if (start < base && A[base].pos > IP_BASE_C) --base;
            break;
        }
    if (base == end && start < base && is_one_of(&A[base - 1u], ICF(IC_ZWJ))) --base;
    if (base < end)
        while (start < base && is_one_of(&A[base], ICF(IC_N) | ICF(IC_H))) --base;

    /* Linke Matra näher an die Basis */
    if (start + 1u < end && start < base) {
        uint32_t new_pos = base == end ? base - 2u : base - 1u;
        if (!mlym && !taml) {
            for (;;) {
                while (new_pos > start && !is_one_of(&A[new_pos], ICF(IC_M) | ICF(IC_MPST) | ICF(IC_H))) --new_pos;
                if (is_halant(&A[new_pos]) && A[new_pos].pos != IP_PRE_M) {
                    if (new_pos + 1u < end && A[new_pos + 1u].cat == IC_ZWJ && new_pos > start) {
                        --new_pos; /* ZWJ nach Halant: weitersuchen */
                        continue;
                    }
                } else {
                    new_pos = start;
                }
                break;
            }
        }
        if (start < new_pos && A[new_pos].pos != IP_PRE_M) {
            for (uint32_t i = new_pos; i > start; --i)
                if (A[i - 1u].pos == IP_PRE_M) {
                    const uint32_t old_pos = i - 1u;
                    if (old_pos < base && base <= new_pos) --base;
                    gmove(s, old_pos, new_pos);
                    merge_clusters(s, new_pos, base + 1u < end ? base + 1u : end);
                    --new_pos;
                }
        } else {
            for (uint32_t i = start; i < base; ++i)
                if (A[i].pos == IP_PRE_M) {
                    merge_clusters(s, i, base + 1u < end ? base + 1u : end);
                    break;
                }
        }
    }

    /* Reph an seinen Platz */
    if (start + 1u < end && A[start].pos == IP_RA_TO_BECOME_REPH &&
        ((A[start].cat == IC_REPHA) ^ ligated_only(&A[start]))) {
        const uint8_t reph_pos = P->cfg->reph_pos;
        uint32_t new_reph = start;
        bool found = false;
        if (reph_pos != IP_AFTER_POST) {
            /* 2. nach dem ersten Halant zwischen Reph und Basis */
            new_reph = start + 1u;
            while (new_reph < base && !is_halant(&A[new_reph])) ++new_reph;
            if (new_reph < base && is_halant(&A[new_reph])) {
                if (new_reph + 1u < base && is_joiner(&A[new_reph + 1u])) ++new_reph;
                found = true;
            }
            /* 3. nach der Basis */
            if (!found && reph_pos == IP_AFTER_MAIN) {
                new_reph = base;
                while (new_reph + 1u < end && A[new_reph + 1u].pos <= IP_AFTER_MAIN) ++new_reph;
                if (new_reph < end) found = true;
            }
            /* 4. vor den Formen nach der Basis */
            if (!found && reph_pos == IP_AFTER_SUB) {
                new_reph = base;
                while (new_reph + 1u < end && A[new_reph + 1u].pos != IP_POST_C &&
                       A[new_reph + 1u].pos != IP_AFTER_POST && A[new_reph + 1u].pos != IP_SMVD)
                    ++new_reph;
                if (new_reph < end) found = true;
            }
        }
        if (!found) { /* 5. wie Schritt 2 */
            new_reph = start + 1u;
            while (new_reph < base && !is_halant(&A[new_reph])) ++new_reph;
            if (new_reph < base && is_halant(&A[new_reph])) {
                if (new_reph + 1u < base && is_joiner(&A[new_reph + 1u])) ++new_reph;
                found = true;
            }
        }
        if (!found) { /* 6. ans Ende der Silbe */
            new_reph = end - 1u;
            while (new_reph > start && A[new_reph].pos == IP_SMVD) --new_reph;
            if (is_halant(&A[new_reph]))
                for (uint32_t i = base + 1u; i < new_reph; ++i)
                    if (ICF(A[i].cat) & (ICF(IC_M) | ICF(IC_MPST))) --new_reph;
        }
        merge_clusters(s, start, new_reph + 1u);
        gmove(s, start, new_reph);
        if (start < base && base <= new_reph) --base;
    }

    /* Vor die Basis gestellte Konsonanten (pref) */
    if (try_pref && base + 1u < end) {
        for (uint32_t i = base + 1u; i < end; ++i)
            if (A[i].mask & IND_PREF) {
                if (ligated_only(&A[i])) {
                    uint32_t new_pos = base;
                    if (!mlym && !taml)
                        while (new_pos > start && !is_one_of(&A[new_pos - 1u], ICF(IC_M) | ICF(IC_MPST) | ICF(IC_H)))
                            --new_pos;
                    if (new_pos > start && is_halant(&A[new_pos - 1u]))
                        if (new_pos < end && is_joiner(&A[new_pos])) ++new_pos;
                    merge_clusters(s, new_pos, i + 1u);
                    gmove(s, i, new_pos);
                    if (new_pos <= base && base < i) ++base;
                }
                break;
            }
    }

    /* 'init' für die linke Matra am Wortanfang */
    if (A[start].pos == IP_PRE_M && (!start || !(A[start - 1u].props & GP_WORD))) A[start].mask |= IND_INIT;
}

static void indic_final(shaper* s, const indic_plan* P) {
    for (uint32_t i = 0; i < s->n;) {
        uint32_t e = i + 1u;
        while (e < s->n && s->aux[e].syl == s->aux[i].syl) ++e;
        indic_final_syllable(s, P, i, e);
        i = e;
    }
}

/* Dotted Circle in jede gebrochene Silbe, nach führenden Glyphen der
 * Kategorie repha (0xFF = keine); Kategorie dc_cat, Maske und Cluster vom
 * Silbenanfang (wie HarfBuzz). */
static void insert_dotted_circles(shaper* s, uint8_t dc_cat, uint8_t repha) {
    const uint32_t dc = tt_glyph_index(s->f, 0x25CCu);
    if (!dc) return;
    uint32_t last = 0;
    for (uint32_t i = 0; i < s->n && !s->overflow; ++i) {
        if (s->aux[i].stype != SYL_BROKEN || s->aux[i].syl == last) continue;
        last = s->aux[i].syl;
        gaux a = s->aux[i];
        const uint32_t cl = s->cl ? s->cl[i] : 0;
        uint32_t j = i;
        while (repha != 0xFFu && j < s->n && s->aux[j].syl == last && s->aux[j].cat == repha) ++j;
        if (!splice(s, j, 0, &dc, 1)) break;
        a.cat = dc_cat;
        a.props = GP_NOCLASS;
        a.ign = IGN_NONE;
        s->aux[j] = a;
        if (s->cl) s->cl[j] = cl;
        i = j;
    }
}

/* Khmer, eine Silbe wie HarfBuzz: alles nach der Basis bekommt blwf, abvf
 * und pstf; Coeng + Ro wandert vor die Basis (pref, danach cfar), ein
 * linkes Vokalzeichen an den Anfang. */
static void khmer_syllable(shaper* s, uint32_t start, uint32_t end) {
    gaux* A = s->aux;
    for (uint32_t i = start + 1u; i < end; ++i) A[i].mask |= IND_BLWF | IND_ABVF | IND_PSTF;
    uint32_t coengs = 0;
    for (uint32_t i = start + 1u; i < end; ++i) {
        if (A[i].cat == KC_H && coengs < 2u && i + 1u < end) {
            ++coengs;
            if (A[i + 1u].cat == KC_RA) {
                A[i].mask |= IND_PREF;
                A[i + 1u].mask |= IND_PREF;
                merge_clusters(s, start, i + 2u);
                gmove(s, i, start);
                gmove(s, i + 1u, start + 1u);
                for (uint32_t j = i + 2u; j < end; ++j) A[j].mask |= KH_CFAR;
                coengs = 2;
            }
        } else if (A[i].cat == KC_VPRE) {
            merge_clusters(s, start, i + 1u);
            gmove(s, i, start);
        }
    }
}

/* Khmer vor allen Lookups: Dotted Circle vor gebrochene Silben, dann je Silbe umordnen. */
static void khmer_reorder(shaper* s) {
    insert_dotted_circles(s, KC_DC, 0xFFu);
    gaux* A = s->aux;
    for (uint32_t i = 0; i < s->n;) {
        uint32_t e = i + 1u;
        while (e < s->n && A[e].syl == A[i].syl) ++e;
        if (A[i].stype == SYL_CONSONANT || A[i].stype == SYL_BROKEN) khmer_syllable(s, i, e);
        i = e;
    }
}

static bool myanmar_consonant(const gaux* a) {
    if (a->props & GP_LIGATED) return false;
    return a->cat == MC_C || a->cat == MC_CS || a->cat == MC_RA || a->cat == MC_IV || a->cat == MC_GB ||
           a->cat == MC_DC;
}

/* Myanmar, eine Silbe wie HarfBuzz: Kinzi (Ra + Asat + Virama) hinter die
 * Basis, Positionen je Kategorie, stabil sortieren (Cluster zusammenlegen),
 * dann die Folge linker Vokalzeichen umdrehen. */
static void myanmar_syllable(shaper* s, uint32_t start, uint32_t end) {
    gaux* A = s->aux;
    uint32_t base = end, limit = start;
    bool kinzi = false;
    if (start + 3u <= end && A[start].cat == MC_RA && A[start + 1u].cat == MC_AS && A[start + 2u].cat == MC_H) {
        limit += 3u;
        base = start;
        kinzi = true;
    }
    if (!kinzi) base = limit;
    for (uint32_t i = limit; i < end; ++i)
        if (myanmar_consonant(&A[i])) {
            base = i;
            break;
        }
    uint32_t i = start;
    for (; i < start + (kinzi ? 3u : 0u); ++i) A[i].pos = IP_AFTER_MAIN;
    for (; i < base; ++i) A[i].pos = IP_PRE_C;
    if (i < end) A[i++].pos = IP_BASE_C;
    uint8_t pos = IP_AFTER_MAIN;
    for (; i < end; ++i) {
        const uint8_t c = A[i].cat;
        if (c == MC_MR) A[i].pos = IP_PRE_C;
        else if (c == MC_VPRE) A[i].pos = IP_PRE_M;
        else if (c == MC_VS) A[i].pos = A[i - 1u].pos;
        else if (pos == IP_AFTER_MAIN && c == MC_VBLW) A[i].pos = pos = IP_BELOW_C;
        else if (pos == IP_BELOW_C && c == MC_A) A[i].pos = IP_BEFORE_SUB;
        else if (pos == IP_BELOW_C && c == MC_VBLW) A[i].pos = pos;
        else if (pos == IP_BELOW_C) A[i].pos = pos = IP_AFTER_SUB;
        else A[i].pos = pos;
    }
    for (uint32_t k = start + 1u; k < end; ++k) { /* stabil, wie hb_buffer_t::sort */
        uint32_t j = k;
        while (j > start && A[j - 1u].pos > A[k].pos) --j;
        if (j == k) continue;
        merge_clusters(s, j, k + 1u);
        gmove(s, k, j);
    }
    uint32_t first = end, last = end;
    for (uint32_t k = start; k < end; ++k)
        if (A[k].pos == IP_PRE_M) {
            if (first == end) first = k;
            last = k;
        }
    if (first < last) {
        greverse(s, first, last + 1u);
        uint32_t a = first;
        for (uint32_t j = first; j <= last; ++j)
            if (A[j].cat == MC_VPRE) {
                greverse(s, a, j + 1u);
                a = j + 1u;
            }
    }
}

static void myanmar_reorder(shaper* s) {
    insert_dotted_circles(s, MC_DC, 0xFFu);
    for (uint32_t i = 0; i < s->n;) {
        uint32_t e = i + 1u;
        while (e < s->n && s->aux[e].syl == s->aux[i].syl) ++e;
        if (s->aux[i].stype == SYL_CONSONANT || s->aux[i].stype == SYL_BROKEN) myanmar_syllable(s, i, e);
        i = e;
    }
}

/* ── USE (Universal Shaping Engine, wie HarfBuzz 15) ─────────────────── */

static uint8_t use_cat(uint32_t u) {
    uint32_t lo = 0, hi = sizeof ucd_use_table / sizeof ucd_use_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_use_table[mid].lo) hi = mid;
        else if (u > (ucd_use_table[mid].hi_ccc & 0xFFFFFFu)) lo = mid + 1u;
        else return (uint8_t)(ucd_use_table[mid].hi_ccc >> 24);
    }
    return UC_O;
}

/* Schriften, die HarfBuzz mit der USE formt (OpenType-Skript-Tags). */
static bool use_script(uint32_t script) {
    static const char k[] = "tibtmongsinhbuhdhanotglgtagblimbtalebugikharsylotfngbalinko phagchamkalilepcrjngsaur"
                            "sundegypjavakthimteilanatavtbatkbrahmandcakmplrdshrdtakrdupl"
                            "grankhojsindmahjmanimodihmngphlpsiddtirhahommultadlmbhksmarcnewagonmsoyozanbdogrgong"
                            "rohgmakamedfsogosogdelymnandhmnpwchochrsdiakkitsyezicpmnougrtnsatotovithkawinagm"
                            "garagukhkraionaosunutodrtutgberfsidttayotolsjurcpcunseal";
    for (size_t i = 0; i + 4u <= sizeof k - 1u; i += 4u)
        if (script == TAG(k[i], k[i + 1u], k[i + 2u], k[i + 3u])) return true;
    return false;
}

static bool use_halant(const gaux* a) {
    return (a->cat == UC_H || a->cat == UC_HVM || a->cat == UC_IS) && !(a->props & GP_LIGATED);
}

/* Masken vor GSUB: rphf auf die ersten Glyphen jeder Silbe (eine bei
 * Repha, sonst bis zu drei); Formen nach Silben, wenn die Schrift nicht
 * wie Arabisch verbindet (dann setzt joining_forms sie). */
static void use_masks(gaux* aux, uint32_t count, bool topographical) {
    uint32_t last_start = 0, last_form = 0;
    for (uint32_t i = 0; i < count;) {
        uint32_t e = i + 1u;
        while (e < count && aux[e].syl == aux[i].syl) ++e;
        const uint32_t limit = aux[i].cat == UC_R ? 1u : (e - i < 3u ? e - i : 3u);
        if (topographical) {
            const uint8_t t = aux[i].stype;
            if (t == SYL_U_HIERO || t == SYL_OTHER) {
                last_form = 0;
            } else {
                const bool join = last_form == FORM_FINA || last_form == FORM_ISOL;
                if (join) {
                    last_form = last_form == FORM_FINA ? FORM_MEDI : FORM_INIT;
                    for (uint32_t k = last_start; k < i; ++k) aux[k].mask = (uint16_t)((aux[k].mask & ~FORM_ALL) | last_form);
                }
                last_form = join ? FORM_FINA : FORM_ISOL;
                for (uint32_t k = i; k < e; ++k) aux[k].mask = (uint16_t)((aux[k].mask & ~FORM_ALL) | last_form);
            }
        }
        for (uint32_t k = i; k < i + limit; ++k) aux[k].mask |= IND_RPHF;
        last_start = i;
        i = e;
    }
}

/* Nach rphf: die erste ersetzte Glyphe im rphf-Bereich wird Repha; nach
 * pref: die erste ersetzte Glyphe der Silbe verhält sich wie VPre. */
static void use_record(shaper* s, bool rphf) {
    gaux* A = s->aux;
    for (uint32_t i = 0; i < s->n;) {
        uint32_t e = i + 1u;
        while (e < s->n && A[e].syl == A[i].syl) ++e;
        for (uint32_t k = i; k < e && (!rphf || (A[k].mask & IND_RPHF)); ++k)
            if (A[k].props & GP_SUBST) {
                A[k].cat = rphf ? UC_R : UC_VPRE;
                break;
            }
        i = e;
    }
}

static void clear_subst(shaper* s) {
    for (uint32_t i = 0; i < s->n; ++i) s->aux[i].props &= (uint8_t)~GP_SUBST;
}

/* Eine Silbe: Repha vor die erste Glyphe nach der Basis (oder ans Ende),
 * VPre/VMPre an den Anfang bzw. hinter das letzte Halant. */
static void use_syllable(shaper* s, uint32_t start, uint32_t end) {
    gaux* A = s->aux;
    const uint8_t t = A[start].stype;
    if (t != SYL_U_VIRAMA && t != SYL_U_SAKOT && t != SYL_U_STANDARD && t != SYL_U_SYMBOL && t != SYL_BROKEN) return;
    const uint64_t post = (1ull << UC_FABV) | (1ull << UC_FBLW) | (1ull << UC_FPST) | (1ull << UC_FMABV) |
                          (1ull << UC_FMBLW) | (1ull << UC_FMPST) | (1ull << UC_MABV) | (1ull << UC_MBLW) |
                          (1ull << UC_MPST) | (1ull << UC_MPRE) | (1ull << UC_VABV) | (1ull << UC_VBLW) |
                          (1ull << UC_VPST) | (1ull << UC_VPRE) | (1ull << UC_VMABV) | (1ull << UC_VMBLW) |
                          (1ull << UC_VMPST) | (1ull << UC_VMPRE);
    if (A[start].cat == UC_R && end - start > 1u) {
        for (uint32_t i = start + 1u; i < end; ++i) {
            const bool is_post = ((post >> A[i].cat) & 1u) || use_halant(&A[i]);
            if (is_post || i == end - 1u) {
                if (is_post) --i;
                merge_clusters(s, start, i + 1u);
                gmove(s, start, i);
                break;
            }
        }
    }
    uint32_t j = start;
    for (uint32_t i = start; i < end; ++i) {
        if (use_halant(&A[i])) {
            j = i + 1u;
        } else if ((A[i].cat == UC_VPRE || A[i].cat == UC_VMPRE) && !(A[i].props & GP_COMPONENT) && j < i) {
            merge_clusters(s, j, i + 1u);
            gmove(s, i, j);
        }
    }
}

static void use_reorder(shaper* s) {
    insert_dotted_circles(s, UC_B, UC_R);
    for (uint32_t i = 0; i < s->n;) {
        uint32_t e = i + 1u;
        while (e < s->n && s->aux[e].syl == s->aux[i].syl) ++e;
        use_syllable(s, i, e);
        i = e;
    }
}

static void apply_lookup_all(shaper* s, const shape_lookup* L) {
    const nhal_ttf_font* f = s->f;
    const uint32_t lk = s->lookups + rd16(f, s->lookups + 2u + 2u * L->index);
    if (rd16(f, lk) == 8u) return; /* Rückwärts-Verkettung: nicht unterstützt */
    s->cur_mask = L->mask;
    s->manual = L->manual;
    for (uint32_t i = 0; i < s->n && s->budget && !s->overflow;) {
        if (s->aux && !(L->mask & MASK_GLOBAL) && !(s->aux[i].mask & L->mask)) { /* Maske passt nicht */
            ++i;
            continue;
        }
        s->cur_syl = L->per_syl && s->aux ? s->aux[i].syl : 0;
        if (!apply_lookup_at(s, L->index, &i, 0)) ++i;
    }
    s->cur_syl = 0;
}

/* Vokalfolgen, die wie ein anderer Vokal aussehen (Microsofts Liste
 * ungültiger Cluster): ein Dotted Circle kommt dazwischen. Je Regel: erstes
 * Zeichen, zweites, optional drittes (der Kreis steht dann vor dem dritten). */
static const uint16_t k_vowel_rules[][3] = {
    { 0x0905, 0x093A, 0 }, { 0x0905, 0x093B, 0 }, { 0x0905, 0x093E, 0 }, { 0x0905, 0x0945, 0 }, { 0x0905, 0x0946, 0 },
    { 0x0905, 0x0949, 0 }, { 0x0905, 0x094A, 0 }, { 0x0905, 0x094B, 0 }, { 0x0905, 0x094C, 0 }, { 0x0905, 0x094F, 0 },
    { 0x0905, 0x0956, 0 }, { 0x0905, 0x0957, 0 }, { 0x0906, 0x093A, 0 }, { 0x0906, 0x0945, 0 }, { 0x0906, 0x0946, 0 },
    { 0x0906, 0x0947, 0 }, { 0x0906, 0x0948, 0 }, { 0x0909, 0x0941, 0 }, { 0x090F, 0x0945, 0 }, { 0x090F, 0x0946, 0 },
    { 0x090F, 0x0947, 0 }, { 0x0930, 0x094D, 0x0907 }, { 0x0985, 0x09BE, 0 }, { 0x098B, 0x09C3, 0 },
    { 0x098C, 0x09E2, 0 }, { 0x0A05, 0x0A3E, 0 }, { 0x0A05, 0x0A48, 0 }, { 0x0A05, 0x0A4C, 0 }, { 0x0A72, 0x0A3F, 0 },
    { 0x0A72, 0x0A40, 0 }, { 0x0A72, 0x0A47, 0 }, { 0x0A73, 0x0A41, 0 }, { 0x0A73, 0x0A42, 0 }, { 0x0A73, 0x0A4B, 0 },
    { 0x0A85, 0x0ABE, 0 }, { 0x0A85, 0x0AC5, 0 }, { 0x0A85, 0x0AC7, 0 }, { 0x0A85, 0x0AC8, 0 }, { 0x0A85, 0x0AC9, 0 },
    { 0x0A85, 0x0ACB, 0 }, { 0x0A85, 0x0ACC, 0 }, { 0x0AC5, 0x0ABE, 0 }, { 0x0B05, 0x0B3E, 0 }, { 0x0B0F, 0x0B13, 0 },
    { 0x0B0F, 0x0B57, 0 }, { 0x0B85, 0x0BC2, 0 }, { 0x0C12, 0x0C4C, 0 }, { 0x0C12, 0x0C55, 0 }, { 0x0C3F, 0x0C46, 0 },
    { 0x0C3F, 0x0C4A, 0 }, { 0x0C3F, 0x0C55, 0 }, { 0x0C89, 0x0C8B, 0 }, { 0x0C89, 0x0CBE, 0 }, { 0x0C92, 0x0CCC, 0 },
    { 0x0D07, 0x0D09, 0 }, { 0x0D07, 0x0D57, 0 }, { 0x0D0E, 0x0D46, 0 }, { 0x0D12, 0x0D3E, 0 }, { 0x0D12, 0x0D57, 0 },
};

/* Länge der Regel ab i (2 oder 3), 0 = keine. */
static bool ucd_pictographic(uint32_t u) {
    uint32_t lo = 0, hi = sizeof ucd_picto_table / sizeof ucd_picto_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_picto_table[mid].lo) hi = mid;
        else if (u > ucd_picto_table[mid].hi) lo = mid + 1u;
        else return true;
    }
    return false;
}

static bool ucd_nonspacing(uint32_t u) {
    if (u < 0x300u) return false;
    uint32_t lo = 0, hi = sizeof ucd_nsm_table / sizeof ucd_nsm_table[0];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (u < ucd_nsm_table[mid].lo) hi = mid;
        else if (u > ucd_nsm_table[mid].hi) lo = mid + 1u;
        else return true;
    }
    return false;
}

/* ── Arabische Ersatzformen (Schrift ohne init/medi/fina/isol in GSUB) ──── */

/* Ersetzung je Form aus den Präsentationsformen der cmap (wie HarfBuzz). */
static void fallback_forms(shaper* s) {
    const nhal_ttf_font* f = s->f;
    static const uint16_t bits[4] = { FORM_INIT, FORM_MEDI, FORM_FINA, FORM_ISOL };
    enum { N = sizeof ucd_arabic_forms / sizeof ucd_arabic_forms[0] };
    for (uint32_t k = 0; k < 4u; ++k) {
        uint16_t from[N], to[N];
        uint32_t n = 0;
        for (uint32_t r = 0; r < N; ++r) {
            if (!ucd_arabic_forms[r][1u + k]) continue;
            const uint32_t ug = tt_glyph_index(f, ucd_arabic_forms[r][0]), sg = tt_glyph_index(f, ucd_arabic_forms[r][1u + k]);
            if (!ug || !sg || ug == sg || ug > 0xFFFFu || sg > 0xFFFFu) continue;
            uint32_t at = n; /* stabil nach Glyphe sortieren */
            while (at && from[at - 1u] > ug) {
                from[at] = from[at - 1u], to[at] = to[at - 1u];
                --at;
            }
            from[at] = (uint16_t)ug, to[at] = (uint16_t)sg;
            ++n;
        }
        for (uint32_t i = 0; i < s->n && n; ++i) {
            if (!(s->aux[i].mask & bits[k])) continue;
            uint32_t lo = 0, hi = n; /* erste passende */
            while (lo < hi) {
                const uint32_t mid = (lo + hi) / 2u;
                if (from[mid] < s->g[i]) lo = mid + 1u;
                else hi = mid;
            }
            if (lo < n && from[lo] == s->g[i]) {
                s->g[i] = to[lo];
                s->aux[i].props |= GP_SUBST;
            }
        }
    }
}

/* Nächste Position für die Ersatz-Ligaturen (Marks überspringen oder nicht). */
static int32_t fallback_next(const shaper* s, int32_t i, bool ignore_marks) {
    for (++i; (uint32_t)i < s->n; ++i)
        if (!ignore_marks || glyph_class_at(s, (uint32_t)i) != 3u) return i;
    return -1;
}

/* Ligaturen aus einer Tabelle mit k Bestandteilen je Zeile (k + 1 Werte). */
static void fallback_ligatures(shaper* s, const uint16_t* table, uint32_t rows, uint32_t k, bool ignore_marks) {
    const nhal_ttf_font* f = s->f;
    for (uint32_t i = 0; i < s->n;) {
        if (ignore_marks && glyph_class_at(s, i) == 3u) {
            ++i;
            continue;
        }
        bool done = false;
        for (uint32_t r = 0; r < rows && !done; ++r) {
            const uint16_t* e = table + r * (k + 1u);
            if (tt_glyph_index(f, e[0]) != s->g[i]) continue;
            const uint32_t lig = tt_glyph_index(f, e[k]);
            if (!lig) continue;
            uint32_t pos[3] = { i, 0, 0 };
            bool ok = true;
            int32_t p = (int32_t)i;
            for (uint32_t c = 1; c < k && ok; ++c) {
                const uint32_t want = tt_glyph_index(f, e[c]);
                p = fallback_next(s, p, ignore_marks);
                ok = want && p >= 0 && s->g[p] == want;
                if (ok) pos[c] = (uint32_t)p;
            }
            if (!ok) continue;
            merge_clusters(s, i, pos[k - 1u] + 1u);
            s->g[i] = lig;
            s->aux[i].props = (uint8_t)((s->aux[i].props | GP_SUBST | GP_LIGATED) & ~(GP_MULTIPLIED | GP_COMPONENT));
            for (uint32_t c = k - 1u; c >= 1u; --c) remove_at(s, pos[c]);
            done = true;
        }
        ++i;
    }
}

static void arabic_fallback(shaper* s) {
    fallback_forms(s);
    fallback_ligatures(s, &ucd_arabic_lig3[0][0], sizeof ucd_arabic_lig3 / sizeof ucd_arabic_lig3[0], 3, true);
    fallback_ligatures(s, &ucd_arabic_lig2[0][0], sizeof ucd_arabic_lig2 / sizeof ucd_arabic_lig2[0], 2, true);
    fallback_ligatures(s, &ucd_arabic_ligmark[0][0], sizeof ucd_arabic_ligmark / sizeof ucd_arabic_ligmark[0], 2, false);
}

static bool regional_indicator(uint32_t u) { return u >= 0x1F1E6u && u <= 0x1F1FFu; }

static uint32_t vowel_rule(const uint32_t* cps, uint32_t count, uint32_t i) {
    if (i + 1u >= count) return 0;
    for (uint32_t k = 0; k < sizeof k_vowel_rules / sizeof k_vowel_rules[0]; ++k) {
        const uint16_t* r = k_vowel_rules[k];
        if (cps[i] != r[0] || cps[i + 1u] != r[1]) continue;
        if (!r[2]) return 2;
        if (i + 2u < count && cps[i + 2u] == r[2]) return 3;
    }
    return 0;
}

static nhal_status tt_shape(const nhal_ttf_font* f, const uint32_t* cps, uint32_t count, const nhal_ttf_shape_desc* d,
                            uint32_t* glyphs, uint32_t* clusters, uint32_t capacity, uint32_t* glyph_count) {
    if (glyph_count) *glyph_count = 0;
    if (!f || !glyph_count || (count && (!cps || !glyphs)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "font, codepoints, glyphs oder glyph_count fehlt");
    if (d && d->struct_size < sizeof(uint32_t)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc.struct_size fehlt");
    if (d && d->struct_size < sizeof *d) d = NULL; /* ältere Beschreibung: Standard */
    if (count > capacity) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "capacity kleiner als count");
    const uint32_t script = d && d->script ? d->script : TAG('l', 'a', 't', 'n');
    const int ind = indic_script(script);
    /* Myanmar: eigener Shaper nur, wenn die Schrift 'mym2' hat (wie HarfBuzz) */
    const bool myanmar = script == TAG('m', 'y', 'm', 'r') || script == TAG('m', 'y', 'm', '2');
    const uint32_t my_tags[2] = { TAG('m', 'y', 'm', '2'), TAG('m', 'y', 'm', 'r') };
    uint32_t my_chosen = 0;
    if (myanmar && f->gsub) (void)find_langsys(f, my_tags, 2, d ? d->language : 0, &my_chosen);
    /* USE-Schriften: eigener Shaper, außer die Schrift führt sie unter
     * 'DFLT' oder 'latn' (dann wie HarfBuzz ohne Shaper) */
    const bool use = use_script(script);
    uint32_t use_chosen = 0;
    if (use && f->gsub) (void)find_langsys(f, &script, 1, d ? d->language : 0, &use_chosen);
    const int mode = ind >= 0                                     ? MODE_INDIC
                     : script == TAG('k', 'h', 'm', 'r')            ? MODE_KHMER
                     : myanmar && my_chosen == TAG('m', 'y', 'm', '2') ? MODE_MYANMAR
                     : use ? (use_chosen == TAG('D', 'F', 'L', 'T') || use_chosen == TAG('l', 'a', 't', 'n') ? MODE_PLAIN
                                                                                                         : MODE_USE)
                     : joining_script(script) ? MODE_JOIN
                                              : MODE_PLAIN;
    bool plain = true; /* nur Zeichen unter U+00C0: Normalisierung ändert nichts */
    for (uint32_t k = 0; k < count && plain; ++k) plain = cps[k] < 0xC0u;
    if (plain) {
        for (uint32_t k = 0; k < count; ++k) {
            glyphs[k] = cps[k];
            if (clusters) clusters[k] = k;
        }
    } else {
        /* Vorbereitung wie HarfBuzz: Graphem-Cluster (Marks, Hauttöne,
         * Regionalindikator-Paare, ZWJ + Piktogramm, Tags gehören zum Zeichen
         * davor) und Dotted Circle zwischen Vokalfolgen, die wie ein anderer
         * Vokal aussehen. */
        uint32_t extra = 0;
        for (uint32_t i = 0; mode == MODE_INDIC && i < count; ++i) {
            const uint32_t r = vowel_rule(cps, count, i);
            if (r) extra += 1u, i += r - 2u;
        }
        const size_t words = ((size_t)count + extra) * 2u;
        const size_t bytes = words * sizeof(uint32_t) + (mode == MODE_JOIN ? capacity : 0u);
        uint32_t* tmp = (uint32_t*)g_alloc->alloc(g_alloc->user, bytes, _Alignof(uint32_t));
        if (!tmp) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "kein Speicher für shape");
        uint32_t* map = tmp + count + extra;
        uint32_t n = 0, grapheme = 0;
        bool prev_cont = false;
        for (uint32_t i = 0; i < count;) {
            const uint32_t r = mode == MODE_INDIC ? vowel_rule(cps, count, i) : 0u;
            const uint32_t keep = r ? r - 1u : 1u;
            for (uint32_t k = 0; k < keep; ++k, ++i) {
                const uint32_t u = cps[i];
                bool cont = ucd_is_mark(u) || (u >= 0xFF9Eu && u <= 0xFF9Fu) || (u >= 0xE0020u && u <= 0xE007Fu);
                if (i && regional_indicator(u) && regional_indicator(cps[i - 1u]) && !prev_cont) cont = true;
                if (i && cps[i - 1u] == 0x200Du && ucd_pictographic(u)) cont = true;
                if (u == 0x200Du) cont = true;
                if (!cont || !i) grapheme = i;
                prev_cont = cont;
                tmp[n] = u, map[n++] = grapheme;
            }
            if (r) tmp[n] = 0x25CCu, map[n++] = ucd_is_mark(cps[i]) ? grapheme : i; /* Cluster des Folgezeichens */
        }
        norm_buf o = { glyphs,
                       clusters,
                       0,
                       capacity,
                       false,
                       mode == MODE_INDIC,
                       mode == MODE_KHMER,
                       mode == MODE_MYANMAR || mode == MODE_USE,
                       mode == MODE_USE,
                       map,
                       mode == MODE_JOIN ? (uint8_t*)(tmp + words) : NULL };
        normalize(f, tmp, n, &o);
        g_alloc->free(g_alloc->user, tmp, bytes);
        if (o.overflow) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "capacity reicht für die Zerlegung nicht");
        count = o.n;
    }
    /* Zusatzdaten: unsichtbare Zeichen (fallen weg, wenn GSUB sie nicht
     * ersetzt), Verbindungsformen, indische Kategorien und Silben */
    const bool synth_marks = !has_glyph_classes(f); /* ohne GDEF: Marks aus Unicode */
    bool need_aux = count && mode != MODE_PLAIN;
    for (uint32_t k = 0; k < count && !need_aux; ++k)
        need_aux = ucd_ignorable(glyphs[k]) || (synth_marks && ucd_nonspacing(glyphs[k]));
    gaux* aux = NULL;
    const size_t aux_bytes = (size_t)capacity * sizeof(gaux);
    if (need_aux) {
        aux = (gaux*)g_alloc->alloc(g_alloc->user, aux_bytes, _Alignof(gaux));
        if (!aux) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "kein Speicher für shape");
        memset(aux, 0, aux_bytes);
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t u = glyphs[k];
            aux[k].ign = ucd_ignorable(u) ? ignorable_kind(u) : (uint8_t)IGN_NONE;
            aux[k].props = (uint8_t)((ucd_ignorable(u) ? GP_IGNORABLE : 0u) | (word_char(u) ? GP_WORD : 0u) |
                                     (synth_marks && ucd_nonspacing(u) && !ucd_ignorable(u) ? GP_MARK : 0u));
            if (mode == MODE_INDIC) {
                const uint32_t v = indic_props(u);
                aux[k].cat = (uint8_t)(v & 0xFFu);
                aux[k].pos = (uint8_t)(v >> 8);
            }
            if (mode == MODE_KHMER) aux[k].cat = khmer_cat(u);
            if (mode == MODE_MYANMAR) aux[k].cat = myanmar_cat(u);
            if (mode == MODE_USE) aux[k].cat = use_cat(u);
        }
        /* CGJ bleibt nur versteckt, wo er eine Umordnung der Marks verhindert (wie HarfBuzz). */
        for (uint32_t k = 1; k + 1u < count; ++k)
            if (glyphs[k] == 0x034Fu && (!norm_ccc(glyphs[k + 1u]) || norm_ccc(glyphs[k - 1u]) <= norm_ccc(glyphs[k + 1u])))
                aux[k].ign = IGN_PLAIN;
        const bool use_join = mode == MODE_USE && joining_script(script);
        if (mode == MODE_JOIN || use_join) joining_forms(glyphs, count, aux);
        /* Mongolisch: Varianten-Selektoren übernehmen die Form davor (wie HarfBuzz) */
        for (uint32_t k = 1; use_join && script == TAG('m', 'o', 'n', 'g') && k < count; ++k)
            if ((glyphs[k] >= 0x180Bu && glyphs[k] <= 0x180Du) || glyphs[k] == 0x180Fu) aux[k].mask = aux[k - 1u].mask;
        if (mode == MODE_INDIC || mode == MODE_KHMER || mode == MODE_MYANMAR || mode == MODE_USE)
            indic_syllables(aux, glyphs, count,
                            mode == MODE_KHMER     ? ABC_KHMER
                            : mode == MODE_MYANMAR ? ABC_MYANMAR
                            : mode == MODE_USE     ? ABC_USE
                                                   : ABC_INDIC);
        if (mode == MODE_USE) use_masks(aux, count, !use_join);
    }
    for (uint32_t k = 0; k < count; ++k) glyphs[k] = tt_glyph_index(f, glyphs[k]);
    shaper s;
    memset(&s, 0, sizeof s);
    s.aux = aux;
    s.f = f;
    s.g = glyphs;
    s.cl = clusters;
    s.n = count;
    s.cap = capacity;
    s.budget = 64u * (count + 16u) * 16u;
    if (count && (f->gsub || aux)) {
        shape_lookup list[SHAPE_MAX_LOOKUPS];
        uint32_t nl = 0, chosen = 0, ls = 0;
        indic_plan P;
        memset(&P, 0, sizeof P);
        if (f->gsub) {
            s.lookups = f->gsub + rd16(f, f->gsub + 8u);
            uint32_t tags[2] = { script, 0 };
            uint32_t ntags = 1;
            if (mode == MODE_INDIC) tags[0] = k_indic[ind].tag_new, tags[1] = k_indic[ind].tag_old, ntags = 2;
            if (myanmar) tags[0] = my_tags[0], tags[1] = my_tags[1], ntags = 2;
            ls = find_langsys(f, tags, ntags, d ? d->language : 0, &chosen);
            nl = collect_lookups(f, ls, d, mode, list);
        }
        if (mode == MODE_INDIC) {
            P.script = ind;
            P.cfg = &k_indic[ind];
            P.ls = ls;
            P.old_spec = (chosen & 0xFFu) != '2';
            P.rphf = has_feature(f, ls, TAG('r', 'p', 'h', 'f'));
            P.pref = has_feature(f, ls, TAG('p', 'r', 'e', 'f'));
            P.virama = tt_glyph_index(f, P.cfg->virama);
        }
        /* Arabisch ohne Form-Features: Ersatzformen nach rlig (Stufe 9) */
        const uint32_t fb_tags[4] = { TAG('i', 'n', 'i', 't'), TAG('m', 'e', 'd', 'i'), TAG('f', 'i', 'n', 'a'),
                                      TAG('i', 's', 'o', 'l') };
        bool fallback = mode == MODE_JOIN && script == TAG('a', 'r', 'a', 'b') && aux;
        for (uint32_t t = 0; t < 4u && fallback; ++t) fallback = !has_feature(f, ls, fb_tags[t]);
        uint32_t k = 0;
        for (uint32_t stage = 0; stage < 256u && !s.overflow; ++stage) {
            if (mode == MODE_KHMER && stage == 1u) khmer_reorder(&s);
            if (mode == MODE_MYANMAR && stage == 2u) myanmar_reorder(&s);
            if (mode == MODE_USE && stage == 2u) clear_subst(&s);
            if (mode == MODE_USE && stage == 3u) use_record(&s, true), clear_subst(&s);
            if (mode == MODE_USE && stage == 4u) use_record(&s, false);
            if (mode == MODE_USE && stage == 5u) use_reorder(&s);
            if (mode == MODE_INDIC && stage == 2u) indic_initial(&s, &P);
            if (mode == MODE_INDIC && stage == INDIC_STAGE_FINAL) indic_final(&s, &P);
            if (fallback && stage == 10u) arabic_fallback(&s);
            for (; k < nl && list[k].stage == stage && !s.overflow; ++k) apply_lookup_all(&s, &list[k]);
            if (k >= nl && (mode != MODE_INDIC || stage >= INDIC_STAGE_FINAL) && (mode != MODE_KHMER || stage >= 1u) &&
                (mode != MODE_MYANMAR || stage >= 2u) && (mode != MODE_USE || stage >= 5u) &&
                (!fallback || stage >= 10u))
                break;
        }
    }
    if (aux) {
        /* Unsichtbare entfernen; ihr Cluster geht wie bei HarfBuzz an den
         * Nachbarn (gerechnet in Laufrichtung, bei RTL also umgedreht). */
        const bool rtl = rtl_script(script);
        if (rtl) greverse(&s, 0, s.n);
        uint32_t out = 0;
        for (uint32_t k = 0; k < s.n; ++k) {
            if ((aux[k].props & GP_IGNORABLE) && !(aux[k].props & GP_SUBST)) {
                if (!clusters) continue;
                const uint32_t c = clusters[k];
                if ((k + 1u < s.n && clusters[k + 1u] == c) || (out && clusters[out - 1u] == c)) continue;
                if (out) { /* nach hinten zusammenlegen */
                    const uint32_t old = clusters[out - 1u];
                    if (c < old)
                        for (uint32_t i = out; i && clusters[i - 1u] == old; --i) clusters[i - 1u] = c;
                } else if (k + 1u < s.n) { /* nach vorn zusammenlegen */
                    const uint32_t m = c < clusters[k + 1u] ? c : clusters[k + 1u];
                    uint32_t e = k + 2u;
                    if (m != clusters[e - 1u])
                        while (e < s.n && clusters[e - 1u] == clusters[e]) ++e;
                    for (uint32_t i = k + 1u; i < e; ++i) clusters[i] = m;
                }
                continue;
            }
            glyphs[out] = glyphs[k];
            if (clusters) clusters[out] = clusters[k];
            ++out;
        }
        s.n = out;
        for (uint32_t a = 0, b = out; rtl && a + 1u < b; ++a, --b) {
            const uint32_t g = glyphs[a];
            glyphs[a] = glyphs[b - 1u], glyphs[b - 1u] = g;
            if (clusters) {
                const uint32_t c = clusters[a];
                clusters[a] = clusters[b - 1u], clusters[b - 1u] = c;
            }
        }
        g_alloc->free(g_alloc->user, aux, aux_bytes);
    }
    *glyph_count = s.n;
    if (s.overflow) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "capacity reicht für die Ersetzungen nicht");
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

/* ── Variationen ──────────────────────────────────────────────────────── */

static uint32_t tt_axes(const nhal_ttf_font* f, nhal_ttf_axis* out, uint32_t capacity) {
    if (!f) return 0;
    for (uint32_t a = 0; out && a < f->axis_count && a < capacity; ++a) {
        memset(&out[a], 0, sizeof out[a]);
        fvar_axis(f, a, &out[a].tag, &out[a].min, &out[a].def, &out[a].max);
    }
    return f->axis_count;
}

static nhal_status tt_set_variation(nhal_ttf_font* f, const nhal_ttf_variation* v, uint32_t n) {
    if (!f || (n && !v)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schrift oder Werte fehlen");
    if (n && !f->axis_count) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Schrift ohne Achsen ('fvar')");
    bool varied = false;
    for (uint32_t a = 0; a < f->axis_count; ++a) {
        uint32_t tag;
        float lo, def, hi;
        float norm = 0.0f;
        if (fvar_axis(f, a, &tag, &lo, &def, &hi)) {
            float x = def;
            for (uint32_t k = 0; k < n; ++k)
                if (v[k].tag == tag && v[k].value == v[k].value) x = v[k].value; /* letzter Wert gilt, NaN nicht */
            x = x < lo ? lo : x > hi ? hi : x;
            if (x < def && def > lo) norm = (x - def) / (def - lo);
            else if (x > def && hi > def) norm = (x - def) / (hi - def);
            norm = avar_map(f, a, norm);
            norm = norm < -1.0f ? -1.0f : norm > 1.0f ? 1.0f : norm;
        }
        const float q = norm * 16384.0f;
        f->coords[a] = (int16_t)(q < 0.0f ? q - 0.5f : q + 0.5f);
        varied |= f->coords[a] != 0;
    }
    f->varied = varied;
    return nhal_status_ok();
}

static const nhal_text_truetype_v1 table = {
    sizeof(nhal_text_truetype_v1),
    tt_load, tt_destroy, tt_scale_for_pixel_height, tt_metrics, tt_glyph_index, tt_glyph_info, tt_kerning,
    tt_rasterize, tt_bake, tt_shape, tt_axes, tt_set_variation,
};

const nhal_feature_impl nhal_impl_text_truetype = { 1u, feature_init, feature_shutdown, &table };
