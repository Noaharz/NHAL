/*
 * text.truetype – plattformunabhängig, ohne libm.
 *
 * Lesen: Jeder Zugriff auf die Datei läuft über rd8/rd16/rd32 mit Grenzprüfung
 * (außerhalb = 0), dadurch bleiben kaputte Schriften harmlos.
 *
 * Rastern: Umrisse werden in Pixelkoordinaten umgerechnet, quadratische Kurven
 * in Strecken zerlegt. Jede Strecke trägt ihre vorzeichenbehaftete Fläche in
 * einen float-Puffer ein (je Zeile: Anteil links und rechts vom Schnittpunkt);
 * die laufende Summe über eine Zeile ergibt die Abdeckung je Pixel. Weil jeder
 * Umriss geschlossen ist, summiert sich jede Zeile zu 0.
 */
#include "nhal/features/text/truetype.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#define MAX_COMPOSITE_DEPTH 8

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
        why = "CFF-Umrisse (.otf) werden nicht unterstützt";
        code = NHAL_ERR_UNSUPPORTED;
    } else if (tag != 0x00010000u && tag != TAG('t', 'r', 'u', 'e')) {
        why = "Keine TrueType-Datei";
    }
    uint32_t len = 0;
    const uint32_t head = why ? 0 : find_table(f, dir, TAG('h', 'e', 'a', 'd'), &len);
    const uint32_t hhea = head ? find_table(f, dir, TAG('h', 'h', 'e', 'a'), NULL) : 0;
    const uint32_t maxp = hhea ? find_table(f, dir, TAG('m', 'a', 'x', 'p'), NULL) : 0;
    const uint32_t cmap = maxp ? find_table(f, dir, TAG('c', 'm', 'a', 'p'), NULL) : 0;
    uint32_t loca_len = 0;
    if (cmap) {
        f->loca = find_table(f, dir, TAG('l', 'o', 'c', 'a'), &loca_len);
        f->glyf = find_table(f, dir, TAG('g', 'l', 'y', 'f'), &f->glyf_len);
        f->hmtx = find_table(f, dir, TAG('h', 'm', 't', 'x'), &f->hmtx_len);
        f->kern = find_table(f, dir, TAG('k', 'e', 'r', 'n'), &f->kern_len);
    }
    if (!why && (!head || !hhea || !maxp || !cmap || !f->loca || !f->glyf || !f->hmtx)) why = "Pflichttabelle fehlt";
    if (!why) {
        f->units_per_em = rd16(f, head + 18u);
        f->loca_long = rds16(f, head + 50u) != 0;
        f->ascent = rds16(f, hhea + 4u);
        f->descent = rds16(f, hhea + 6u);
        f->line_gap = rds16(f, hhea + 8u);
        f->num_hmetrics = rd16(f, hhea + 34u);
        f->num_glyphs = rd16(f, maxp + 4u);
        const uint32_t need = ((uint32_t)f->num_glyphs + 1u) * (f->loca_long ? 4u : 2u);
        if (f->units_per_em < 16u || f->num_glyphs == 0 || f->num_hmetrics == 0 || loca_len < need ||
            f->hmtx_len < 4u * (uint32_t)f->num_hmetrics || f->ascent <= f->descent)
            why = "Kopfdaten ungültig";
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
    if (g >= f->num_glyphs) return false;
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
}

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
    if (glyph_range(f, g, &at, &len) && rds16(f, at) != 0) {
        const float x0 = (float)rds16(f, at + 2u) * scale, y0 = (float)rds16(f, at + 4u) * scale;
        const float x1 = (float)rds16(f, at + 6u) * scale, y1 = (float)rds16(f, at + 8u) * scale;
        if (x1 > x0 && y1 > y0 && x1 - x0 < 8192.0f && y1 - y0 < 8192.0f) {
            out->x0 = (int32_t)floorf_(x0);
            out->x1 = (int32_t)ceilf_(x1);
            out->y0 = (int32_t)floorf_(-y1);
            out->y1 = (int32_t)ceilf_(-y0);
        }
    }
    return nhal_status_ok();
}

static float tt_kerning(const nhal_ttf_font* f, uint32_t left, uint32_t right, float scale) {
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
    s = outline(f, g, &m, &r, 0);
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

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_text_truetype_v1 table = {
    sizeof(nhal_text_truetype_v1),
    tt_load, tt_destroy, tt_scale_for_pixel_height, tt_metrics, tt_glyph_index, tt_glyph_info, tt_kerning,
    tt_rasterize, tt_bake,
};

const nhal_feature_impl nhal_impl_text_truetype = { 1u, feature_init, feature_shutdown, &table };
