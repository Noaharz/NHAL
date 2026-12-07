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
        int score = 0;
        const bool unicode = pid == 0 || (pid == 3 && (eid == 1 || eid == 10));
        if (fmt == 12 && unicode) score = 3;
        else if (fmt == 4 && unicode) score = 2;
        else if (fmt == 4 && pid == 3 && eid == 0) score = 1; /* Symbol-Schriften */
        if (score > best) {
            best = score;
            f->cmap_sub = sub;
            f->cmap_format = fmt;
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
    const uint32_t g = f->cmap_format == 12 ? cmap12(f, cp) : cmap4(f, cp);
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
                        if (in_exp) expo = expo * 10 + nib;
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
static float hvar_advance(const nhal_ttf_font* f, uint32_t g) {
    if (!f->hvar || !f->varied) return 0.0f;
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

static void line(raster* r, float x0, float y0, float x1, float y1) {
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

static xform compose(const xform* p, const xform* c) {
    xform r;
    r.a = p->a * c->a + p->c * c->b;
    r.b = p->b * c->a + p->d * c->b;
    r.c = p->a * c->c + p->c * c->d;
    r.d = p->b * c->c + p->d * c->d;
    r.e = p->a * c->e + p->c * c->f + p->e;
    r.f = p->b * c->e + p->d * c->f + p->f;
    return r;
}

static float f2dot14(const nhal_ttf_font* f, size_t o) { return (float)rds16(f, o) / 16384.0f; }

/* Einfache Glyphe: Punkte lesen, Konturen als Strecken und Kurven ausgeben. */
static nhal_status simple_glyph(const nhal_ttf_font* f, uint32_t at, uint32_t len, int contours, const xform* m,
                                raster* r) {
    (void)len;
    const uint32_t ends = at + 10u;
    const uint32_t n = (uint32_t)rd16(f, ends + 2u * (uint32_t)(contours - 1)) + 1u;
    if (n > 0xFFFFu) return nhal_status_ok();
    const size_t bytes = (size_t)n * (sizeof(float) * 2u + 1u);
    uint8_t* mem = (uint8_t*)g_alloc->alloc(g_alloc->user, bytes, _Alignof(float));
    if (!mem) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Glyphe");
    float* xs = (float*)mem;
    float* ys = xs + n;
    uint8_t* fl = (uint8_t*)(ys + n);

    uint32_t p = ends + 2u * (uint32_t)contours;
    p += 2u + rd16(f, p); /* Hinting-Programm überspringen */
    for (uint32_t i = 0; i < n;) { /* Flags mit Wiederholung */
        const uint8_t flag = rd8(f, p++);
        fl[i++] = flag;
        if (flag & 8u) {
            uint32_t rep = rd8(f, p++);
            while (rep-- && i < n) fl[i++] = flag;
        }
    }
    int32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (fl[i] & 2u) {
            const int32_t dv = rd8(f, p++);
            v += (fl[i] & 16u) ? dv : -dv;
        } else if (!(fl[i] & 16u)) {
            v += rds16(f, p);
            p += 2u;
        }
        xs[i] = (float)v;
    }
    v = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (fl[i] & 4u) {
            const int32_t dv = rd8(f, p++);
            v += (fl[i] & 32u) ? dv : -dv;
        } else if (!(fl[i] & 32u)) {
            v += rds16(f, p);
            p += 2u;
        }
        ys[i] = (float)v;
    }
    for (uint32_t i = 0; i < n; ++i) { /* in Pixel umrechnen */
        const float x = xs[i], y = ys[i];
        xs[i] = m->a * x + m->c * y + m->e;
        ys[i] = m->b * x + m->d * y + m->f;
    }

    uint32_t s = 0;
    for (int c = 0; c < contours; ++c) {
        uint32_t e = rd16(f, ends + 2u * (uint32_t)c);
        if (e >= n || e < s) break;
        const uint32_t cnt = e - s + 1u;
        /* Startpunkt: erster Punkt auf der Kurve, sonst Mitte zwischen erstem und letztem */
        float sx, sy;
        uint32_t first, todo;
        if (fl[s] & 1u) {
            sx = xs[s];
            sy = ys[s];
            first = s + 1u;
            todo = cnt - 1u;
        } else if (fl[e] & 1u) {
            sx = xs[e];
            sy = ys[e];
            first = s;
            todo = cnt - 1u;
        } else {
            sx = 0.5f * (xs[s] + xs[e]);
            sy = 0.5f * (ys[s] + ys[e]);
            first = s;
            todo = cnt;
        }
        float px = sx, py = sy, cx = 0.0f, cy = 0.0f;
        bool ctrl = false;
        for (uint32_t k = 0; k < todo; ++k) {
            const uint32_t i = first + k;
            const float x = xs[i], y = ys[i];
            if (fl[i] & 1u) {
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
        if (ctrl) quad(r, px, py, cx, cy, sx, sy);
        else line(r, px, py, sx, sy);
        s = e + 1u;
    }
    g_alloc->free(g_alloc->user, mem, bytes);
    return nhal_status_ok();
}

static nhal_status outline(const nhal_ttf_font* f, uint32_t g, const xform* m, raster* r, int depth) {
    uint32_t at, len;
    if (depth > MAX_COMPOSITE_DEPTH || !glyph_range(f, g, &at, &len)) return nhal_status_ok();
    const int contours = rds16(f, at);
    if (contours > 0) return simple_glyph(f, at, len, contours, m, r);
    if (contours == 0) return nhal_status_ok();
    /* Zusammengesetzt: Teile mit eigener Verschiebung bzw. Matrix */
    uint32_t p = at + 10u;
    const uint32_t end = at + len;
    uint16_t flags;
    do {
        if (p + 4u > end) break;
        flags = rd16(f, p);
        const uint16_t part = rd16(f, p + 2u);
        p += 4u;
        float dx = 0.0f, dy = 0.0f;
        if (flags & 1u) {
            if (flags & 2u) {
                dx = (float)rds16(f, p);
                dy = (float)rds16(f, p + 2u);
            }
            p += 4u;
        } else {
            if (flags & 2u) {
                dx = (float)(int8_t)rd8(f, p);
                dy = (float)(int8_t)rd8(f, p + 1u);
            }
            p += 2u;
        }
        xform c = { 1.0f, 0.0f, 0.0f, 1.0f, dx, dy };
        if (flags & 8u) {
            c.a = c.d = f2dot14(f, p);
            p += 2u;
        } else if (flags & 0x40u) {
            c.a = f2dot14(f, p);
            c.d = f2dot14(f, p + 2u);
            p += 4u;
        } else if (flags & 0x80u) {
            c.a = f2dot14(f, p);
            c.b = f2dot14(f, p + 2u);
            c.c = f2dot14(f, p + 4u);
            c.d = f2dot14(f, p + 6u);
            p += 8u;
        }
        const xform t = compose(m, &c);
        const nhal_status s = outline(f, part, &t, r, depth + 1);
        if (s.code != NHAL_OK) return s;
    } while (flags & 0x20u);
    return nhal_status_ok();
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
    const int w = gi.x1 - gi.x0, h = gi.y1 - gi.y0;
    for (uint32_t y = 0; y < height; ++y) memset(dst + (size_t)y * stride, 0, width);
    if (w <= 0 || h <= 0 || !width || !height) return nhal_status_ok();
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

typedef struct shaper {
    const nhal_ttf_font* f;
    uint32_t* g;
    uint32_t* cl; /* NULL = ohne Cluster */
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
static bool skip_glyph(const shaper* s, uint32_t lookup, uint32_t g) {
    const uint16_t flag = rd16(s->f, lookup + 2u);
    if (!(flag & 0xFF1Eu)) return false;
    const uint32_t c = gdef_class(s->f, g);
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

static int32_t next_pos(const shaper* s, uint32_t lookup, int32_t i) {
    for (++i; (uint32_t)i < s->n; ++i)
        if (!skip_glyph(s, lookup, s->g[i])) return i;
    return -1;
}

static int32_t prev_pos(const shaper* s, uint32_t lookup, int32_t i) {
    for (--i; i >= 0; --i)
        if (!skip_glyph(s, lookup, s->g[i])) return i;
    return -1;
}

/* Ersetzt count Glyphen ab at durch k neue (Cluster von at). */
static bool splice(shaper* s, uint32_t at, uint32_t count, const uint32_t* repl, uint32_t k) {
    if (s->n - count + k > s->cap) {
        s->overflow = true;
        return false;
    }
    const uint32_t cl = s->cl ? s->cl[at] : 0;
    const uint32_t tail = s->n - at - count;
    memmove(s->g + at + k, s->g + at + count, tail * sizeof *s->g);
    if (s->cl) memmove(s->cl + at + k, s->cl + at + count, tail * sizeof *s->cl);
    for (uint32_t j = 0; j < k; ++j) {
        s->g[at + j] = repl[j];
        if (s->cl) s->cl[at + j] = cl;
    }
    s->n = s->n - count + k;
    return true;
}

static void remove_at(shaper* s, uint32_t at) { splice(s, at, 1, NULL, 0); }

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
        p = next_pos(s, lookup, p);
        if (p < 0 || !seq_match(f, r->kind, r->in_data, r->in + 2u * (k - 1u + first), s->g[p])) return false;
        pos[k] = (uint32_t)p;
    }
    int32_t b = (int32_t)*i;
    for (uint32_t k = 0; k < r->back_n; ++k) {
        b = prev_pos(s, lookup, b);
        if (b < 0 || !seq_match(f, r->kind, r->back_data, r->back + 2u * k, s->g[b])) return false;
    }
    int32_t a = (int32_t)pos[r->in_n - 1u];
    for (uint32_t k = 0; k < r->ahead_n; ++k) {
        a = next_pos(s, lookup, a);
        if (a < 0 || !seq_match(f, r->kind, r->ahead_data, r->ahead + 2u * k, s->g[a])) return false;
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
            int32_t p = (int32_t)*i;
            bool ok = true;
            for (uint32_t c = 1; c < comps && ok; ++c) {
                p = next_pos(s, lookup, p);
                ok = p >= 0 && s->g[p] == rd16(f, lig + 4u + 2u * (c - 1u));
                if (ok) pos[c] = (uint32_t)p;
            }
            if (!ok) continue;
            s->g[*i] = rd16(f, lig);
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
    if (skip_glyph(s, lk, s->g[*i])) return false;
    const uint16_t type = rd16(f, lk), n = rd16(f, lk + 4u);
    for (uint32_t k = 0; k < n; ++k)
        if (apply_subtable(s, lk, type, lk + rd16(f, lk + 6u + 2u * k), i, depth)) return true;
    return false;
}

/* Lookups der gewünschten Features im Sprachsystem, aufsteigend und ohne Doppelte. */
static uint32_t collect_lookups(const nhal_ttf_font* f, const nhal_ttf_shape_desc* d, uint16_t* out) {
    const uint32_t gs = f->gsub;
    const uint32_t sl = gs + rd16(f, gs + 4u), fl = gs + rd16(f, gs + 6u);
    static const uint32_t k_default[] = { TAG('c', 'c', 'm', 'p'), TAG('l', 'o', 'c', 'l'), TAG('r', 'l', 'i', 'g'),
                                          TAG('r', 'c', 'l', 't'), TAG('c', 'a', 'l', 't'), TAG('c', 'l', 'i', 'g'),
                                          TAG('l', 'i', 'g', 'a') };
    const uint32_t* feats = d && d->features ? d->features : k_default;
    const uint32_t nfeat = d && d->features ? d->feature_count : (uint32_t)(sizeof k_default / sizeof k_default[0]);
    const uint32_t want_script = d && d->script ? d->script : TAG('l', 'a', 't', 'n');
    /* Schrift: gewünscht, sonst DFLT, sonst die erste */
    const uint16_t ns = rd16(f, sl);
    uint32_t script = 0, dflt = 0;
    for (uint32_t k = 0; k < ns; ++k) {
        const uint32_t tag = rd32(f, sl + 2u + 6u * k), at = sl + rd16(f, sl + 6u + 6u * k);
        if (tag == want_script) script = at;
        if (tag == TAG('D', 'F', 'L', 'T')) dflt = at;
    }
    if (!script) script = dflt;
    if (!script && ns) script = sl + rd16(f, sl + 6u);
    if (!script) return 0;
    uint32_t ls = rd16(f, script) ? script + rd16(f, script) : 0;
    if (d && d->language) {
        const uint16_t nl = rd16(f, script + 2u);
        for (uint32_t k = 0; k < nl; ++k)
            if (rd32(f, script + 4u + 6u * k) == d->language) ls = script + rd16(f, script + 8u + 6u * k);
    }
    if (!ls) return 0;
    const uint16_t nfi = rd16(f, ls + 4u), req = rd16(f, ls + 2u), nfl = rd16(f, fl);
    uint32_t count = 0;
    for (uint32_t k = 0; k <= nfi; ++k) {
        const uint16_t fi = k < nfi ? rd16(f, ls + 6u + 2u * k) : req; /* zuletzt das Pflicht-Feature */
        if (fi >= nfl) continue;
        const uint32_t tag = rd32(f, fl + 2u + 6u * fi);
        bool wanted = k == nfi; /* Pflicht-Feature gilt immer */
        for (uint32_t w = 0; w < nfeat && !wanted; ++w) wanted = feats[w] == tag;
        if (!wanted) continue;
        const uint32_t ft = fl + rd16(f, fl + 6u + 6u * fi);
        const uint16_t nli = rd16(f, ft + 2u);
        for (uint32_t j = 0; j < nli; ++j) {
            const uint16_t li = rd16(f, ft + 4u + 2u * j);
            uint32_t at = 0;
            while (at < count && out[at] < li) ++at;
            if (at < count && out[at] == li) continue;
            if (count == SHAPE_MAX_LOOKUPS) break;
            memmove(out + at + 1, out + at, (count - at) * sizeof *out);
            out[at] = li;
            ++count;
        }
    }
    return count;
}

static nhal_status tt_shape(const nhal_ttf_font* f, const uint32_t* cps, uint32_t count, const nhal_ttf_shape_desc* d,
                            uint32_t* glyphs, uint32_t* clusters, uint32_t capacity, uint32_t* glyph_count) {
    if (glyph_count) *glyph_count = 0;
    if (!f || !glyph_count || (count && (!cps || !glyphs)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "font, codepoints, glyphs oder glyph_count fehlt");
    if (d && d->struct_size < sizeof(uint32_t)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc.struct_size fehlt");
    if (d && d->struct_size < sizeof *d) d = NULL; /* ältere Beschreibung: Standard */
    if (count > capacity) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "capacity kleiner als count");
    for (uint32_t k = 0; k < count; ++k) {
        glyphs[k] = tt_glyph_index(f, cps[k]);
        if (clusters) clusters[k] = k;
    }
    shaper s;
    memset(&s, 0, sizeof s);
    s.f = f;
    s.g = glyphs;
    s.cl = clusters;
    s.n = count;
    s.cap = capacity;
    s.budget = 64u * (count + 16u) * 16u;
    if (f->gsub && count) {
        s.lookups = f->gsub + rd16(f, f->gsub + 8u);
        uint16_t list[SHAPE_MAX_LOOKUPS];
        const uint32_t nl = collect_lookups(f, d, list);
        for (uint32_t k = 0; k < nl && !s.overflow; ++k) {
            const uint32_t lk = s.lookups + rd16(f, s.lookups + 2u + 2u * list[k]);
            if (rd16(f, lk) == 8u) continue; /* Rückwärts-Verkettung: nicht unterstützt */
            for (uint32_t i = 0; i < s.n && s.budget && !s.overflow;) {
                if (!apply_lookup_at(&s, list[k], &i, 0)) ++i;
            }
        }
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
    if (n && !f->cff2)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Variationen von TrueType-Umrissen ('gvar') fehlen noch");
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
