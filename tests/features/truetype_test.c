/*
 * text.truetype: Der Test baut sich eine kleine TrueType-Datei selbst
 * (Quadrat, Kreis nur aus Kontrollpunkten, zusammengesetzte Glyphe mit
 * Skalierung, Kerning, cmap Format 4 bzw. 12), dazu eine Fassung mit GPOS und
 * eine OpenType-Schrift mit CFF-Umrissen, eine variable mit CFF2 (blend in
 * Glyphe und Subroutine, vsindex, fvar, avar, HVAR), eine variable TrueType-Schrift
 * (gvar mit Punktliste, Interpolation, Phantompunkten und Teil-Versatz) und eine mit GSUB/GDEF (Ligatur,
 * verketteter Kontext, Mehrfach-Ersetzung, Extension, Lookup-Flag), und prüft Maße, Rasterung
 * (exakte Abdeckung, Kantenglättung bei halben Pixeln), Atlas und Fehler.
 * Kaputte Dateien (abgeschnitten, Bytes verfälscht) dürfen nur Fehler oder
 * leere Glyphen liefern.
 *
 * NHAL_TTF=<datei.ttf|.otf|.ttc>: zusätzlich eine echte Schrift laden und alle
 * Standardzeichen rastern (z. B. Umlaute als zusammengesetzte Glyphen).
 */
#include "nhal/features/text/truetype.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

static const nhal_text_truetype_v1* T;

/* Xernel hat kein libm */
static double absd(double v) { return v < 0.0 ? -v : v; }

/* ── Schrift bauen ─────────────────────────────────────────────────────── */

static uint8_t g_font[2048];
static size_t g_size;

static void w16(size_t at, uint32_t v) {
    g_font[at] = (uint8_t)(v >> 8);
    g_font[at + 1] = (uint8_t)v;
}
static void w32(size_t at, uint32_t v) {
    w16(at, v >> 16);
    w16(at + 2, v & 0xFFFFu);
}

typedef struct table {
    const char* tag;
    size_t at, len;
} table;

/* Glyphen: 0 leer, 1 Quadrat 500×500, 2 Kreis (nur Kontrollpunkte), 3 = Glyphe 1 halb so groß, um 500 versetzt. */
static size_t put_glyf(size_t at, size_t* loca) {
    size_t p = at;
    loca[0] = loca[1] = 0;
    for (int g = 1; g <= 2; ++g) {
        w16(p, 1); /* eine Kontur */
        w16(p + 2, 0), w16(p + 4, 0), w16(p + 6, 500), w16(p + 8, 500);
        w16(p + 10, 3); /* letzter Punkt */
        w16(p + 12, 0); /* kein Hinting */
        g_font[p + 14] = g == 1 ? 0x09 : 0x08; /* auf (1) bzw. aus der Kurve, wiederholt (8) */
        g_font[p + 15] = 3;
        /* x: 0, 0, +500, 0   y: 0, +500, 0, −500 */
        w16(p + 16, 0), w16(p + 18, 0), w16(p + 20, 500), w16(p + 22, 0);
        w16(p + 24, 0), w16(p + 26, 500), w16(p + 28, 0), w16(p + 30, (uint16_t)-500);
        p += 32;
        loca[g + 1] = p - at;
    }
    w16(p, (uint16_t)-1); /* zusammengesetzt */
    w16(p + 2, 500), w16(p + 4, 0), w16(p + 6, 750), w16(p + 8, 250);
    w16(p + 10, 0x0B); /* Wörter, x/y-Werte, eine Skalierung */
    w16(p + 12, 1);
    w16(p + 14, 500), w16(p + 16, 0);
    w16(p + 18, 0x2000); /* 0,5 */
    p += 20;
    loca[4] = p - at;
    return p - at;
}

/* Type-2-Zahl anhängen: kurze Formen und für große Werte Operator 28 (int16). */
static void cs_num(uint8_t* b, size_t* n, int v) {
    if (v >= -107 && v <= 107) {
        b[(*n)++] = (uint8_t)(v + 139);
    } else if (v >= 108 && v <= 1131) {
        b[(*n)++] = (uint8_t)(247 + (v - 108) / 256);
        b[(*n)++] = (uint8_t)((v - 108) % 256);
    } else if (v <= -108 && v >= -1131) {
        b[(*n)++] = (uint8_t)(251 + (-v - 108) / 256);
        b[(*n)++] = (uint8_t)((-v - 108) % 256);
    } else {
        b[(*n)++] = 28;
        b[(*n)++] = (uint8_t)((uint16_t)v >> 8);
        b[(*n)++] = (uint8_t)v;
    }
}

static void cs_nums(uint8_t* b, size_t* n, const int* v, int count, uint8_t op) {
    for (int i = 0; i < count; ++i) cs_num(b, n, v[i]);
    b[(*n)++] = op;
}

/* INDEX mit offSize 1 schreiben; Größe zurück. */
static size_t put_index(size_t at, const uint8_t* const* items, const size_t* lens, int count) {
    w16(at, (uint32_t)count);
    g_font[at + 2] = 1;
    size_t off = 1, data = at + 3 + (size_t)count + 1;
    g_font[at + 3] = 1;
    for (int i = 0; i < count; ++i) {
        memcpy(&g_font[data + off - 1], items[i], lens[i]);
        off += lens[i];
        g_font[at + 4 + (size_t)i] = (uint8_t)off;
    }
    return data + off - 1 - at;
}

/* CFF-Tabelle: Glyphen wie bei glyf, 3 = Kreis wie 2, aber mit hvcurveto (statt der zusammengesetzten Glyphe). */
static size_t put_cff(size_t at) {
    uint8_t g1[32], g2[64], g3[64], gsub[48], lsub[16];
    size_t n1 = 0, n2 = 0, n3 = 0, ng = 0, nl = 0;
    /* 1: Breite 600, hstem, hintmask, Umriss in lokaler Subroutine */
    static const int stem[3] = { 600, 0, 500 };
    cs_nums(g1, &n1, stem, 3, 1);
    g1[n1++] = 19, g1[n1++] = 0x80;
    static const int origin[2] = { 0, 0 };
    cs_nums(g1, &n1, origin, 2, 21);
    cs_num(g1, &n1, -107), g1[n1++] = 10;
    g1[n1++] = 14;
    static const int box[3] = { 500, 500, -500 };
    cs_nums(lsub, &nl, box, 3, 6);
    lsub[nl++] = 11;
    /* 2: Kreis aus vier kubischen Kurven (exakt die quadratischen aus glyf, 600er Quadrat), Hälfte global */
    static const int start[2] = { 300, 0 };
    cs_nums(g2, &n2, start, 2, 21);
    static const int c12[12] = { -200, 0, -100, 100, 0, 200, 0, 200, 100, 100, 200, 0 };
    cs_nums(g2, &n2, c12, 12, 8);
    cs_num(g2, &n2, -107), g2[n2++] = 29;
    g2[n2++] = 14;
    static const int c34[12] = { 200, 0, 100, -100, 0, -200, 0, -200, -100, -100, -200, 0 };
    cs_nums(gsub, &ng, c34, 12, 8);
    gsub[ng++] = 11;
    /* 3: derselbe Kreis über hvcurveto (abwechselnd waagrecht/senkrecht beginnend) */
    cs_nums(g3, &n3, start, 2, 21);
    static const int hv[16] = { -200, -100, 100, 200, 200, 100, 100, 200, 200, 100, -100, -200, -200, -100, -100, -200 };
    cs_nums(g3, &n3, hv, 16, 31);
    g3[n3++] = 14;
    static const uint8_t g0[1] = { 14 };

    size_t p = at;
    g_font[p] = 1, g_font[p + 1] = 0, g_font[p + 2] = 4, g_font[p + 3] = 1;
    p += 4;
    const uint8_t* name[1] = { (const uint8_t*)"T" };
    const size_t name_len[1] = { 1 };
    p += put_index(p, name, name_len, 1);
    const size_t top = p; /* Top DICT INDEX mit 17 Bytes Daten, Werte unten */
    p += 2 + 1 + 2 + 17;
    w16(p, 0); /* String INDEX leer */
    p += 2;
    const uint8_t* gs[1] = { gsub };
    p += put_index(p, gs, &ng, 1);
    const size_t cs = p;
    const uint8_t* glyphs[4] = { g0, g1, g2, g3 };
    const size_t lens[4] = { 1, n1, n2, n3 };
    p += put_index(p, glyphs, lens, 4);
    const size_t priv = p;
    g_font[p] = 29, w32(p + 1, 6), g_font[p + 5] = 19; /* Subrs direkt hinter dem Private DICT */
    p += 6;
    const uint8_t* ls[1] = { lsub };
    p += put_index(p, ls, &nl, 1);
    /* Top DICT: CharStrings (17), Private (18: Größe, Offset) – Offsets ab CFF-Anfang */
    uint8_t td[17];
    td[0] = 29, td[1] = 0, td[2] = 0, td[3] = (uint8_t)((cs - at) >> 8), td[4] = (uint8_t)(cs - at), td[5] = 17;
    td[6] = 29, td[7] = 0, td[8] = 0, td[9] = 0, td[10] = 6;
    td[11] = 29, td[12] = 0, td[13] = 0, td[14] = (uint8_t)((priv - at) >> 8), td[15] = (uint8_t)(priv - at), td[16] = 18;
    const uint8_t* tds[1] = { td };
    const size_t td_len[1] = { 17 };
    put_index(top, tds, td_len, 1);
    return p - at;
}

/* CFF2-INDEX (32-Bit-Zähler) mit offSize 1; Größe zurück. */
static size_t put_index2(size_t at, const uint8_t* const* items, const size_t* lens, int count) {
    w32(at, (uint32_t)count);
    g_font[at + 4] = 1;
    size_t off = 1, data = at + 5 + (size_t)count + 1;
    g_font[at + 5] = 1;
    for (int i = 0; i < count; ++i) {
        memcpy(&g_font[data + off - 1], items[i], lens[i]);
        off += lens[i];
        g_font[at + 6 + (size_t)i] = (uint8_t)off;
    }
    return data + off - 1 - at;
}

/* ItemVariationStore mit einer Achse, einer Region (0 → 1, Spitze 1) und
 * einem ItemVariationData mit rows Zeilen int16-Deltas. */
static size_t put_ivs(size_t at, const int16_t* rows, int nrows) {
    w16(at, 1), w32(at + 2, 12), w16(at + 6, 1), w32(at + 8, 22);
    w16(at + 12, 1), w16(at + 14, 1), w16(at + 16, 0), w16(at + 18, 0x4000), w16(at + 20, 0x4000);
    const size_t d = at + 22;
    w16(d, (uint32_t)nrows), w16(d + 2, nrows ? 1 : 0), w16(d + 4, 1), w16(d + 6, 0);
    for (int i = 0; i < nrows; ++i) w16(d + 8 + 2 * (size_t)i, (uint16_t)rows[i]);
    return 22 + 8 + 2 * (size_t)nrows;
}

/* CFF2: 1 = Quadrat 500 breit, +300 bei voller Achse (blend); 2 = dasselbe in
 * einer globalen Subroutine; 3 = 250 breit, +150, mit vsindex und blend über zwei Werte. */
static size_t put_cff2(size_t at) {
    uint8_t g1[40], g2[16], g3[48], gs[40];
    size_t n1 = 0, n2 = 0, n3 = 0, ng = 0;
    static const int origin[2] = { 0, 0 };
    static const int w[3] = { 500, 300, 1 }, h[1] = { 500 }, back[3] = { -500, -300, 1 }, zero[1] = { 0 };
    cs_nums(g1, &n1, origin, 2, 21);
    cs_nums(g1, &n1, w, 3, 16), cs_nums(g1, &n1, zero, 1, 5);
    cs_nums(g1, &n1, h, 1, 7), cs_nums(g1, &n1, back, 3, 16);
    g1[n1++] = 6; /* hlineto mit dem Ergebnis von blend */
    cs_nums(gs, &ng, w, 3, 16), cs_nums(gs, &ng, zero, 1, 5);
    cs_nums(gs, &ng, h, 1, 7), cs_nums(gs, &ng, back, 3, 16);
    gs[ng++] = 6;
    cs_nums(g2, &n2, origin, 2, 21);
    cs_num(g2, &n2, -107), g2[n2++] = 29;
    cs_nums(g3, &n3, origin, 2, 21);
    cs_nums(g3, &n3, zero, 1, 15); /* vsindex 0 */
    static const int two[5] = { 250, 0, 150, 0, 2 };
    cs_nums(g3, &n3, two, 5, 16);
    g3[n3++] = 5; /* rlineto (250 + 150·s, 0) */
    static const int back3[3] = { -250, -150, 1 };
    cs_nums(g3, &n3, h, 1, 7), cs_nums(g3, &n3, back3, 3, 16);
    g3[n3++] = 6;

    const size_t td = at + 5;
    g_font[at] = 2, g_font[at + 2] = 5, w16(at + 3, 19);
    size_t p = td + 19;
    const uint8_t* gsi[1] = { gs };
    p += put_index2(p, gsi, &ng, 1);
    const size_t cs = p;
    static const uint8_t g0[1] = { 0 };
    const uint8_t* glyphs[4] = { g0, g1, g2, g3 };
    const size_t lens[4] = { 0, n1, n2, n3 };
    p += put_index2(p, glyphs, lens, 4);
    const size_t fda = p, priv = p + 5 + 2 + 11;
    uint8_t fd[11] = { 139, 29, 0, 0, 0, 0, 18 }; /* Private: Größe 0, Offset */
    fd[3] = (uint8_t)((priv - at) >> 16), fd[4] = (uint8_t)((priv - at) >> 8), fd[5] = (uint8_t)(priv - at);
    const uint8_t* fds[1] = { fd };
    const size_t fd_len[1] = { 7 };
    p += put_index2(p, fds, fd_len, 1);
    p = priv;
    const size_t vs = p;
    const size_t ivs_len = put_ivs(p + 2, NULL, 0);
    w16(p, (uint32_t)ivs_len);
    p += 2 + ivs_len;
    /* Top DICT: CharStrings (17), FDArray (12 36), vstore (24) */
    uint8_t* t = &g_font[td];
    t[0] = 29, w32(td + 1, (uint32_t)(cs - at)), t[5] = 17;
    t[6] = 29, w32(td + 7, (uint32_t)(fda - at)), t[11] = 12, t[12] = 36;
    t[13] = 29, w32(td + 14, (uint32_t)(vs - at)), t[18] = 24;
    return p - at;
}

/* GPOS mit Feature 'kern': Lookup 0 = PairPos Format 2 (Klassen), (1, 2) = −150;
 * Lookup 1 = Extension → PairPos Format 1 mit XPlacement + XAdvance, (2, 1) = +40, (2, 3) = −30. */
static size_t put_gpos(size_t at) {
    const size_t sl = at + 10, fl = sl + 2, ll = fl + 16;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(fl, 1), memcpy(&g_font[fl + 2], "kern", 4), w16(fl + 6, 8);
    w16(fl + 10, 2), w16(fl + 12, 0), w16(fl + 14, 1);
    const size_t l0 = ll + 6;
    w16(ll, 2), w16(ll + 2, (uint32_t)(l0 - ll));
    w16(l0, 2), w16(l0 + 4, 1), w16(l0 + 6, 8);
    const size_t pp = l0 + 8;
    w16(pp, 2), w16(pp + 2, 24), w16(pp + 4, 4), w16(pp + 8, 30), w16(pp + 10, 38), w16(pp + 12, 2), w16(pp + 14, 2);
    w16(pp + 22, (uint16_t)-150);         /* Klasse 1 × Klasse 1 */
    w16(pp + 24, 1), w16(pp + 26, 1), w16(pp + 28, 1); /* Coverage: Glyphe 1 */
    w16(pp + 30, 1), w16(pp + 32, 1), w16(pp + 34, 1), w16(pp + 36, 1); /* ClassDef1: Glyphe 1 → 1 */
    w16(pp + 38, 2), w16(pp + 40, 1), w16(pp + 42, 2), w16(pp + 44, 2), w16(pp + 46, 1); /* ClassDef2: 2 → 1 */
    const size_t l1 = pp + 48;
    w16(ll + 4, (uint32_t)(l1 - ll));
    w16(l1, 9), w16(l1 + 4, 1), w16(l1 + 6, 8);
    const size_t ext = l1 + 8;
    w16(ext, 1), w16(ext + 2, 2), w32(ext + 4, 8);
    const size_t p1 = ext + 8;
    w16(p1, 1), w16(p1 + 2, 12), w16(p1 + 4, 5), w16(p1 + 8, 1), w16(p1 + 10, 18);
    w16(p1 + 12, 1), w16(p1 + 14, 1), w16(p1 + 16, 2); /* Coverage: Glyphe 2 */
    w16(p1 + 18, 2);
    w16(p1 + 20, 1), w16(p1 + 22, 7), w16(p1 + 24, 40);
    w16(p1 + 26, 3), w16(p1 + 28, 0), w16(p1 + 30, (uint16_t)-30);
    return p1 + 32 - at;
}

/* GSUB (Glyphen: A = 1, O = 2, C = 3), Sprachsystem 'latn':
 *   L0 liga: Ligatur (1, 3) → 2          L1 calt: Kontext – 3 vor 2 → L2
 *   L2 (nur verschachtelt): 3 → 1         L3 ccmp: Mehrfach 2 → (1, 1)
 *   L4 ss01: Extension → einfach 1 → 3   L5 dlig: Ligatur (1, 3) → 3, Marks überspringen
 * GDEF: 1 und 3 Basis, 2 Mark. */
static size_t lookup_head(size_t lk, uint32_t type, uint32_t flag) {
    w16(lk, type), w16(lk + 2, flag), w16(lk + 4, 1), w16(lk + 6, 8);
    return lk + 8;
}

static void coverage1(size_t at, uint32_t glyph) { w16(at, 1), w16(at + 2, 1), w16(at + 4, glyph); }

static size_t put_ligature(size_t st, uint32_t lig) {
    w16(st, 1), w16(st + 2, 8), w16(st + 4, 1), w16(st + 6, 14);
    coverage1(st + 8, 1);
    w16(st + 14, 1), w16(st + 16, 4);
    w16(st + 18, lig), w16(st + 20, 2), w16(st + 22, 3);
    return st + 24;
}

static size_t put_gsub(size_t at) {
    const size_t sl = at + 10, fl = sl + 28, ll = fl + 62;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(sl, 1), memcpy(&g_font[sl + 2], "latn", 4), w16(sl + 6, 8);
    w16(sl + 8, 4), w16(sl + 10, 0);                 /* Script: Standard-Sprachsystem */
    w16(sl + 12, 0), w16(sl + 14, 0xFFFF), w16(sl + 16, 5);
    for (uint32_t k = 0; k < 5; ++k) w16(sl + 18 + 2 * k, k);
    static const char* tags[5] = { "calt", "ccmp", "dlig", "liga", "ss01" };
    static const uint32_t feature_lookup[5] = { 1, 3, 5, 0, 4 };
    w16(fl, 5);
    for (uint32_t k = 0; k < 5; ++k) {
        memcpy(&g_font[fl + 2 + 6 * k], tags[k], 4);
        w16(fl + 6 + 6 * k, 32 + 6 * k);
        w16(fl + 32 + 6 * k + 2, 1), w16(fl + 32 + 6 * k + 4, feature_lookup[k]);
    }
    w16(ll, 6);
    size_t p = ll + 14;
    /* L0 */
    w16(ll + 2, (uint32_t)(p - ll));
    p = put_ligature(lookup_head(p, 4, 0), 2);
    /* L1: verkettet, Format 3 */
    w16(ll + 4, (uint32_t)(p - ll));
    size_t st = lookup_head(p, 6, 0);
    w16(st, 3), w16(st + 2, 0), w16(st + 4, 1), w16(st + 6, 18), w16(st + 8, 1), w16(st + 10, 24);
    w16(st + 12, 1), w16(st + 14, 0), w16(st + 16, 2);
    coverage1(st + 18, 3), coverage1(st + 24, 2);
    p = st + 30;
    /* L2: einfach, Format 1 (Delta −2) */
    w16(ll + 6, (uint32_t)(p - ll));
    st = lookup_head(p, 1, 0);
    w16(st, 1), w16(st + 2, 6), w16(st + 4, (uint16_t)-2);
    coverage1(st + 6, 3);
    p = st + 12;
    /* L3: mehrfach */
    w16(ll + 8, (uint32_t)(p - ll));
    st = lookup_head(p, 2, 0);
    w16(st, 1), w16(st + 2, 8), w16(st + 4, 1), w16(st + 6, 14);
    coverage1(st + 8, 2);
    w16(st + 14, 2), w16(st + 16, 1), w16(st + 18, 1);
    p = st + 20;
    /* L4: Extension → einfach, Format 2 */
    w16(ll + 10, (uint32_t)(p - ll));
    st = lookup_head(p, 7, 0);
    w16(st, 1), w16(st + 2, 1), w32(st + 4, 8);
    w16(st + 8, 2), w16(st + 10, 8), w16(st + 12, 1), w16(st + 14, 3);
    coverage1(st + 16, 1);
    p = st + 22;
    /* L5: Ligatur, Marks überspringen */
    w16(ll + 12, (uint32_t)(p - ll));
    p = put_ligature(lookup_head(p, 4, 8), 3);
    return p - at;
}

/* Einfache Ersetzung, Format 2: from[k] → to[k]. */
static size_t single2(size_t st, const uint32_t* from, const uint32_t* to, uint32_t n) {
    w16(st, 2), w16(st + 2, 6 + 2 * n), w16(st + 4, n);
    const size_t cov = st + 6 + 2 * n;
    w16(cov, 1), w16(cov + 2, n);
    for (uint32_t k = 0; k < n; ++k) w16(st + 6 + 2 * k, to[k]), w16(cov + 4 + 2 * k, from[k]);
    return cov + 4 + 2 * n;
}

/* GSUB für Verbindungsformen: Skript 'arab' mit isol (Beh → 10, Alef → 20), fina (Beh → 11,
 * Alef → 21), medi (Beh → 12) und init (Beh → 13). */
static size_t put_gsub_join(size_t at) {
    const size_t sl = at + 10, fl = sl + 26, ll = fl + 50;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(sl, 1), memcpy(&g_font[sl + 2], "arab", 4), w16(sl + 6, 8);
    w16(sl + 8, 4), w16(sl + 10, 0);
    w16(sl + 12, 0), w16(sl + 14, 0xFFFF), w16(sl + 16, 4);
    for (uint32_t k = 0; k < 4; ++k) w16(sl + 18 + 2 * k, k);
    static const char* tags[4] = { "fina", "init", "isol", "medi" };
    static const uint32_t feature_lookup[4] = { 1, 3, 0, 2 };
    w16(fl, 4);
    for (uint32_t k = 0; k < 4; ++k) {
        memcpy(&g_font[fl + 2 + 6 * k], tags[k], 4);
        w16(fl + 6 + 6 * k, 26 + 6 * k);
        w16(fl + 26 + 6 * k + 2, 1), w16(fl + 26 + 6 * k + 4, feature_lookup[k]);
    }
    w16(ll, 4);
    size_t p = ll + 10;
    static const uint32_t both[2] = { 1, 2 }, beh[1] = { 1 }, isol[2] = { 10, 20 }, fina[2] = { 11, 21 },
                          medi[1] = { 12 }, init[1] = { 13 };
    const uint32_t* to[4] = { isol, fina, medi, init };
    for (uint32_t k = 0; k < 4; ++k) {
        w16(ll + 2 + 2 * k, (uint32_t)(p - ll));
        p = single2(lookup_head(p, 1, 0), k < 2 ? both : beh, to[k], k < 2 ? 2 : 1);
    }
    return p - at;
}

/* Ligatur aus zwei Glyphen: (first, second) → lig. */
static size_t put_lig2(size_t st, uint32_t first, uint32_t second, uint32_t lig) {
    w16(st, 1), w16(st + 2, 8), w16(st + 4, 1), w16(st + 6, 14);
    coverage1(st + 8, first);
    w16(st + 14, 1), w16(st + 16, 4);
    w16(st + 18, lig), w16(st + 20, 2), w16(st + 22, second);
    return st + 24;
}

/* GSUB für Devanagari (Glyphen wie in build): Skript 'dev2' mit
 * rphf: (Ra 2, Virama 5) → Reph 9 und half: (Ka 1, Virama 5) → halbes Ka 10. */
static size_t put_gsub_indic(size_t at) {
    const size_t sl = at + 10, fl = sl + 22, ll = fl + 26;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(sl, 1), memcpy(&g_font[sl + 2], "dev2", 4), w16(sl + 6, 8);
    w16(sl + 8, 4), w16(sl + 10, 0);
    w16(sl + 12, 0), w16(sl + 14, 0xFFFF), w16(sl + 16, 2), w16(sl + 18, 0), w16(sl + 20, 1);
    static const char* tags[2] = { "half", "rphf" };
    w16(fl, 2);
    for (uint32_t k = 0; k < 2; ++k) {
        memcpy(&g_font[fl + 2 + 6 * k], tags[k], 4);
        w16(fl + 6 + 6 * k, 14 + 6 * k);
        w16(fl + 14 + 6 * k + 2, 1), w16(fl + 14 + 6 * k + 4, k);
    }
    w16(ll, 2);
    size_t p = ll + 6;
    w16(ll + 2, (uint32_t)(p - ll));
    p = put_lig2(lookup_head(p, 4, 0), 1, 5, 10);
    w16(ll + 4, (uint32_t)(p - ll));
    p = put_lig2(lookup_head(p, 4, 0), 2, 5, 9);
    return p - at;
}

/* GSUB für Khmer (Glyphen wie in build): Skript 'khmr' mit
 * blwf: (Coeng 7, Ka 1) → Ka unten 11, clig: (Ka 1, I 3) → 12 und
 * pref: (Coeng 7, Ro 2) → Ro vor der Basis 10. */
static size_t put_gsub_khmer(size_t at) {
    const size_t sl = at + 10, fl = sl + 24, ll = fl + 38;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(sl, 1), memcpy(&g_font[sl + 2], "khmr", 4), w16(sl + 6, 8);
    w16(sl + 8, 4), w16(sl + 10, 0);
    w16(sl + 12, 0), w16(sl + 14, 0xFFFF), w16(sl + 16, 3), w16(sl + 18, 0), w16(sl + 20, 1), w16(sl + 22, 2);
    static const char* tags[3] = { "blwf", "clig", "pref" };
    w16(fl, 3);
    for (uint32_t k = 0; k < 3; ++k) {
        memcpy(&g_font[fl + 2 + 6 * k], tags[k], 4);
        w16(fl + 6 + 6 * k, 20 + 6 * k);
        w16(fl + 20 + 6 * k + 2, 1), w16(fl + 20 + 6 * k + 4, k);
    }
    static const uint32_t lig[3][3] = { { 7, 1, 11 }, { 1, 3, 12 }, { 7, 2, 10 } };
    w16(ll, 3);
    size_t p = ll + 8;
    for (uint32_t k = 0; k < 3; ++k) {
        w16(ll + 2 + 2 * k, (uint32_t)(p - ll));
        p = put_lig2(lookup_head(p, 4, 0), lig[k][0], lig[k][1], lig[k][2]);
    }
    return p - at;
}

/* GSUB für Myanmar: Skript 'mym2' mit blwf: (Virama 5, Ka 1) → Ka unten 9. */
static size_t put_gsub_myanmar(size_t at) {
    const size_t sl = at + 10, fl = sl + 20, ll = fl + 14;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(sl, 1), memcpy(&g_font[sl + 2], "mym2", 4), w16(sl + 6, 8);
    w16(sl + 8, 4), w16(sl + 10, 0);
    w16(sl + 12, 0), w16(sl + 14, 0xFFFF), w16(sl + 16, 1), w16(sl + 18, 0);
    w16(fl, 1), memcpy(&g_font[fl + 2], "blwf", 4), w16(fl + 6, 8);
    w16(fl + 8, 0), w16(fl + 10, 1), w16(fl + 12, 0);
    w16(ll, 1), w16(ll + 2, 4);
    const size_t p = put_lig2(lookup_head(ll + 4, 4, 0), 5, 1, 9);
    return p - at;
}

/* GSUB für USE: Skript 'bali' mit fina (Ka → 11), init (Ka → 10), pref ((Adeg 3, Ba 7) → 9),
 * rphf ((Ra 2, Adeg 3) → 8). */
static size_t put_gsub_use(size_t at) {
    const size_t sl = at + 10, fl = sl + 26, ll = fl + 50;
    w16(at, 1), w16(at + 4, (uint32_t)(sl - at)), w16(at + 6, (uint32_t)(fl - at)), w16(at + 8, (uint32_t)(ll - at));
    w16(sl, 1), memcpy(&g_font[sl + 2], "bali", 4), w16(sl + 6, 8);
    w16(sl + 8, 4), w16(sl + 10, 0);
    w16(sl + 12, 0), w16(sl + 14, 0xFFFF), w16(sl + 16, 4);
    for (uint32_t k = 0; k < 4; ++k) w16(sl + 18 + 2 * k, k);
    static const char* tags[4] = { "fina", "init", "pref", "rphf" };
    w16(fl, 4);
    for (uint32_t k = 0; k < 4; ++k) {
        memcpy(&g_font[fl + 2 + 6 * k], tags[k], 4);
        w16(fl + 6 + 6 * k, 26 + 6 * k);
        w16(fl + 26 + 6 * k + 2, 1), w16(fl + 26 + 6 * k + 4, k);
    }
    w16(ll, 4);
    size_t p = ll + 10;
    static const uint32_t ka[1] = { 1 }, ka_fina[1] = { 11 }, ka_init[1] = { 10 };
    w16(ll + 2, (uint32_t)(p - ll));
    p = single2(lookup_head(p, 1, 0), ka, ka_fina, 1);
    w16(ll + 4, (uint32_t)(p - ll));
    p = single2(lookup_head(p, 1, 0), ka, ka_init, 1);
    w16(ll + 6, (uint32_t)(p - ll));
    p = put_lig2(lookup_head(p, 4, 0), 3, 7, 9);
    w16(ll + 8, (uint32_t)(p - ll));
    p = put_lig2(lookup_head(p, 4, 0), 2, 3, 8);
    return p - at;
}

static size_t put_gdef(size_t at) {
    w16(at, 1), w16(at + 4, 12);
    w16(at + 12, 1), w16(at + 14, 1), w16(at + 16, 3), w16(at + 18, 1), w16(at + 20, 3), w16(at + 22, 1);
    return 24;
}

enum { FONT_TT = 0, FONT_CMAP12 = 1, FONT_GPOS = 2, FONT_CFF = 4, FONT_GSUB = 8, FONT_CFF2 = 16, FONT_GVAR = 32, FONT_NORM = 64, FONT_JOIN = 128,
       FONT_INDIC = 256, FONT_ARABFB = 512, FONT_KHMER = 1024,
       FONT_MYANMAR = 2048, FONT_USE = 4096 };

/* fvar: 'wght' 100 / 400 / 900 */
static size_t put_fvar(size_t p) {
    w16(p, 1), w16(p + 4, 16), w16(p + 6, 2), w16(p + 8, 1), w16(p + 10, 20), w16(p + 14, 8);
    memcpy(&g_font[p + 16], "wght", 4), w32(p + 20, 100u << 16), w32(p + 24, 400u << 16), w32(p + 28, 900u << 16);
    w16(p + 34, 256);
    return 36;
}

/* gvar für die glyf-Glyphen bei wght = 900 (Spitze 1):
 * Glyphe 1: nur Punkte 0, 3 und Phantom 5 (rechts) – Punkt 3 und Phantom +300, Punkt 2 folgt per Interpolation;
 * Glyphe 3 (zusammengesetzt): Versatz des Teils +100. */
static size_t put_gvar(size_t at) {
    w16(at, 1), w16(at + 4, 1), w16(at + 12, 4), w32(at + 16, 32);
    w16(at + 20, 0), w16(at + 22, 0), w16(at + 24, 12), w16(at + 26, 12), w16(at + 28, 20);
    size_t d = at + 32;
    static const uint8_t g1[23] = { 0, 1, 0, 10, 0, 13, 0xA0, 0, 0x40, 0, /* Kopf, Tupel: privat, eigene Spitze */
                                    3, 0x02, 0, 3, 2,                    /* Punkte 0, 3, 5 */
                                    0x42, 0, 0, 0x01, 0x2C, 0x01, 0x2C,   /* x: 0, 300, 300 */
                                    0x82 };                              /* y: 0, 0, 0 */
    memcpy(&g_font[d], g1, sizeof g1);
    d += 24;
    static const uint8_t g3[15] = { 0, 1, 0, 10, 0, 5, 0x80, 0, 0x40, 0, /* alle Punkte (1 Teil + 4 Phantome) */
                                    0x40, 0, 100, 0x83,                  /* x: 100, 0, 0, 0, 0 */
                                    0x84 };                              /* y: 0 × 5 */
    memcpy(&g_font[d], g3, sizeof g3);
    return 32 + 24 + 16;
}

static size_t build(int kind) {
    memset(g_font, 0, sizeof g_font);
    const bool with_cmap12 = (kind & FONT_CMAP12) != 0, cff2 = (kind & FONT_CFF2) != 0,
               cff = (kind & FONT_CFF) != 0 || cff2;
    table t[10];
    int nt = 0;
    size_t p = 12 + 16 * 10;
    /* cmap */
    table* tc = &t[nt++];
    tc->tag = "cmap", tc->at = p;
    w16(p + 2, with_cmap12 ? 2 : 1);
    w16(p + 4, 3), w16(p + 6, 1), w32(p + 8, with_cmap12 ? 20 : 12);
    if (with_cmap12) w16(p + 12, 3), w16(p + 14, 10), w32(p + 16, 68);
    size_t s = p + (with_cmap12 ? 20 : 12);
    static const uint16_t ends_std[4] = { 65, 67, 79, 0xFFFF }, deltas_std[4] = { (uint16_t)(1 - 65), (uint16_t)(3 - 67),
                                                                                    (uint16_t)(2 - 79), 1 };
    /* FONT_NORM: A → 1, Á (U+00C1) → 3, kombinierender Akut U+0301 → 2 */
    static const uint16_t ends_norm[4] = { 65, 0xC1, 0x301, 0xFFFF },
                          deltas_norm[4] = { (uint16_t)(1 - 65), (uint16_t)(3 - 0xC1), (uint16_t)(2 - 0x301), 1 };
    /* FONT_JOIN: Alef (U+0627) → 2, Beh (U+0628) → 1, Tatweel (U+0640) → 3, Kasra (U+0650) → 4,
     * Hamza oben (U+0654) → 5 */
    static const uint16_t ends_join[6] = { 0x627, 0x628, 0x640, 0x650, 0x654, 0xFFFF },
                          deltas_join[6] = { (uint16_t)(2 - 0x627), (uint16_t)(1 - 0x628), (uint16_t)(3 - 0x640),
                                             (uint16_t)(4 - 0x650), (uint16_t)(5 - 0x654), 1 };
    /* FONT_INDIC: Ka 1, Ra 2, Ssa 3, Matra i 4, Virama 5, Dotted Circle 6, A 7, Candra e 8 */
    static const uint16_t ends_indic[9] = { 0x905, 0x915, 0x930, 0x937, 0x93F, 0x945, 0x94D, 0x25CC, 0xFFFF },
                          deltas_indic[9] = { (uint16_t)(7 - 0x905), (uint16_t)(1 - 0x915), (uint16_t)(2 - 0x930),
                                              (uint16_t)(3 - 0x937), (uint16_t)(4 - 0x93F), (uint16_t)(8 - 0x945),
                                              (uint16_t)(5 - 0x94D), (uint16_t)(6 - 0x25CC), 1 };
    /* FONT_ARABFB (ohne GSUB, Präsentationsformen in der cmap): Alef 1, Beh 2, Lam 3, Fatha 4, Shadda 5,
     * Shadda + Fatha (U+FC60) 6, Alef fina (U+FE8E) 7, Beh isol 8, fina 9, init 10, Lam init (U+FEDF) 11,
     * Lam-Alef isol (U+FEFB) 12 */
    static const uint16_t ends_fb[13] = { 0x628, 0x644, 0x64E, 0x651, 0xFC60, 0xFE8E, 0xFE8F, 0xFE90, 0xFE91,
                                          0xFEDF, 0xFEFB, 0xFFFF, 0 },
                          starts_fb[13] = { 0x627, 0x644, 0x64E, 0x651, 0xFC60, 0xFE8E, 0xFE8F, 0xFE90, 0xFE91,
                                            0xFEDF, 0xFEFB, 0xFFFF, 0 },
                          deltas_fb[13] = { (uint16_t)(1 - 0x627), (uint16_t)(3 - 0x644), (uint16_t)(4 - 0x64E),
                                            (uint16_t)(5 - 0x651), (uint16_t)(6 - 0xFC60), (uint16_t)(7 - 0xFE8E),
                                            (uint16_t)(8 - 0xFE8F), (uint16_t)(9 - 0xFE90), (uint16_t)(10 - 0xFE91),
                                            (uint16_t)(11 - 0xFEDF), (uint16_t)(12 - 0xFEFB), 1, 0 };
    /* FONT_KHMER: Ka 1, Ro 2, I 3, Vokalzeichen E (links) 4, OE (geteilt) 5, Robat 6, Coeng 7, ZWJ 8,
     * Dotted Circle 9 */
    static const uint16_t ends_kh[10] = { 0x1780, 0x179A, 0x17B7, 0x17BE, 0x17C1, 0x17CC, 0x17D2, 0x200D, 0x25CC, 0xFFFF },
                          deltas_kh[10] = { (uint16_t)(1 - 0x1780), (uint16_t)(2 - 0x179A), (uint16_t)(3 - 0x17B7),
                                            (uint16_t)(5 - 0x17BE), (uint16_t)(4 - 0x17C1), (uint16_t)(6 - 0x17CC),
                                            (uint16_t)(7 - 0x17D2), (uint16_t)(8 - 0x200D), (uint16_t)(9 - 0x25CC), 1 };
    /* FONT_MYANMAR: Ka 1, Ga 2, Nga 3, Vokalzeichen E (links) 4, Virama 5, Asat 6, Medial Ra 7, Dotted Circle 8 */
    static const uint16_t ends_my[9] = { 0x1000, 0x1002, 0x1004, 0x1031, 0x1039, 0x103A, 0x103C, 0x25CC, 0xFFFF },
                          deltas_my[9] = { (uint16_t)(1 - 0x1000), (uint16_t)(2 - 0x1002), (uint16_t)(3 - 0x1004),
                                           (uint16_t)(4 - 0x1031), (uint16_t)(5 - 0x1039), (uint16_t)(6 - 0x103A),
                                           (uint16_t)(7 - 0x103C), (uint16_t)(8 - 0x25CC), 1 };
    /* FONT_USE (Balinesisch): Ka 1, Ra 2, Adeg (Virama) 3, Taling (links) 4, Dot Reph (U+0D4E, Repha) 5,
     * Dotted Circle 6, Ba 7 */
    static const uint16_t ends_use[8] = { 0x0D4E, 0x1B13, 0x1B29, 0x1B2D, 0x1B3E, 0x1B44, 0x25CC, 0xFFFF },
                          deltas_use[8] = { (uint16_t)(5 - 0x0D4E), (uint16_t)(1 - 0x1B13), (uint16_t)(7 - 0x1B29),
                                            (uint16_t)(2 - 0x1B2D), (uint16_t)(4 - 0x1B3E), (uint16_t)(3 - 0x1B44),
                                            (uint16_t)(6 - 0x25CC), 1 };
    const bool indic = (kind & FONT_INDIC) != 0, arabfb = (kind & FONT_ARABFB) != 0, khmer = (kind & FONT_KHMER) != 0,
               myanmar = (kind & FONT_MYANMAR) != 0, use = (kind & FONT_USE) != 0;
    const uint16_t* ends = (kind & FONT_NORM) ? ends_norm : (kind & FONT_JOIN) ? ends_join : indic ? ends_indic
                           : arabfb                                                        ? ends_fb
                           : khmer                                                         ? ends_kh
                           : myanmar                                                       ? ends_my
                           : use                                                           ? ends_use
                                                                                           : ends_std;
    const uint16_t* deltas = (kind & FONT_NORM) ? deltas_norm : (kind & FONT_JOIN) ? deltas_join
                             : indic                ? deltas_indic
                             : arabfb               ? deltas_fb
                             : khmer                ? deltas_kh
                             : myanmar              ? deltas_my
                             : use                  ? deltas_use
                                                    : deltas_std;
    const int nseg = indic ? 9 : (kind & FONT_JOIN) ? 6 : arabfb ? 12 : khmer ? 10 : myanmar ? 9 : use ? 8 : 4;
    w16(s, 4), w16(s + 2, 16 + 8 * (uint32_t)nseg), w16(s + 6, 2 * (uint32_t)nseg);
    for (int i = 0; i < nseg; ++i) {
        w16(s + 14 + 2 * (size_t)i, ends[i]);
        w16(s + 16 + 2 * (size_t)(nseg + i), arabfb ? starts_fb[i] : ends[i]);
        w16(s + 16 + 2 * (size_t)(2 * nseg + i), deltas[i]);
    }
    if (with_cmap12) {
        const size_t c = p + 68;
        static const uint32_t groups[4][3] = { { 65, 65, 1 }, { 67, 67, 3 }, { 79, 79, 2 }, { 0x1F600, 0x1F600, 1 } };
        w16(c, 12), w32(c + 4, 16 + 48), w32(c + 12, 4);
        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 3; ++k) w32(c + 16 + 12 * (size_t)i + 4 * (size_t)k, groups[i][k]);
        tc->len = 68 + 64;
    } else {
        tc->len = 12 + 16 + 8 * (size_t)nseg;
    }
    p += (tc->len + 3) & ~(size_t)3;
    size_t loca[5];
    if (cff2) {
        table* x = &t[nt++];
        x->tag = "CFF2", x->at = p, x->len = put_cff2(p);
        p += (x->len + 3) & ~(size_t)3;
        x = &t[nt++];
        x->tag = "fvar", x->at = p, x->len = put_fvar(p);
        p += 36;
        /* avar: 0,5 → 0,25 */
        x = &t[nt++];
        x->tag = "avar", x->at = p, x->len = 26;
        static const uint16_t seg[8] = { 0xC000, 0xC000, 0, 0, 0x2000, 0x1000, 0x4000, 0x4000 };
        w16(p, 1), w16(p + 6, 1), w16(p + 8, 4);
        for (int i = 0; i < 8; ++i) w16(p + 10 + 2 * (size_t)i, seg[i]);
        p += 28;
        /* HVAR: Breiten +300, +300, +150 bei voller Achse */
        x = &t[nt++];
        static const int16_t adv[4] = { 0, 300, 300, 150 };
        w16(p, 1), w32(p + 4, 20);
        x->tag = "HVAR", x->at = p, x->len = 20 + put_ivs(p + 20, adv, 4);
        p += (x->len + 3) & ~(size_t)3;
    } else if (cff) {
        table* x = &t[nt++];
        x->tag = "CFF ", x->at = p, x->len = put_cff(p);
        p += (x->len + 3) & ~(size_t)3;
    } else {
        table* x = &t[nt++];
        x->tag = "glyf", x->at = p, x->len = put_glyf(p, loca);
        p += (x->len + 3) & ~(size_t)3;
        if (kind & FONT_GVAR) {
            x = &t[nt++];
            x->tag = "fvar", x->at = p, x->len = put_fvar(p);
            p += 36;
            x = &t[nt++];
            x->tag = "gvar", x->at = p, x->len = put_gvar(p);
            p += (x->len + 3) & ~(size_t)3;
        }
    }
    if (kind & FONT_GPOS) {
        table* x = &t[nt++];
        x->tag = "GPOS", x->at = p, x->len = put_gpos(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (kind & FONT_JOIN) {
        table* x = &t[nt++];
        x->tag = "GSUB", x->at = p, x->len = put_gsub_join(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (indic) {
        table* x = &t[nt++];
        x->tag = "GSUB", x->at = p, x->len = put_gsub_indic(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (khmer) {
        table* x = &t[nt++];
        x->tag = "GSUB", x->at = p, x->len = put_gsub_khmer(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (myanmar) {
        table* x = &t[nt++];
        x->tag = "GSUB", x->at = p, x->len = put_gsub_myanmar(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (use) {
        table* x = &t[nt++];
        x->tag = "GSUB", x->at = p, x->len = put_gsub_use(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (kind & FONT_GSUB) {
        table* x = &t[nt++];
        x->tag = "GSUB", x->at = p, x->len = put_gsub(p);
        p += (x->len + 3) & ~(size_t)3;
        x = &t[nt++];
        x->tag = "GDEF", x->at = p, x->len = put_gdef(p);
        p += (x->len + 3) & ~(size_t)3;
    }
    /* head */
    table* th = &t[nt++];
    th->tag = "head", th->at = p, th->len = 54;
    w32(p, 0x00010000u), w32(p + 12, 0x5F0F3CF5u), w16(p + 18, 1000), w16(p + 40, 750), w16(p + 42, 500),
        w16(p + 50, 1);
    p += 56;
    /* hhea */
    table* hh = &t[nt++];
    hh->tag = "hhea", hh->at = p, hh->len = 36;
    w32(p, 0x00010000u), w16(p + 4, 800), w16(p + 6, (uint16_t)-200), w16(p + 34, 4);
    p += 36;
    /* hmtx */
    table* hm = &t[nt++];
    hm->tag = "hmtx", hm->at = p, hm->len = 16;
    for (int i = 0; i < 4; ++i) w16(p + 4 * (size_t)i, 600);
    p += 16;
    /* kern: Paar (1, 2) = −100 */
    table* tk = &t[nt++];
    tk->tag = "kern", tk->at = p, tk->len = 24;
    w16(p + 2, 1), w16(p + 6, 20), w16(p + 8, 1), w16(p + 10, 1), w16(p + 12, 6);
    w16(p + 18, 1), w16(p + 20, 2), w16(p + 22, (uint16_t)-100);
    p += 24;
    const int nglyphs = indic || arabfb || khmer || myanmar || use || (kind & FONT_JOIN) ? 16 : 4; /* Glyphen 4 … 15 leer */
    if (!cff) { /* loca (lang) */
        table* tl = &t[nt++];
        tl->tag = "loca", tl->at = p, tl->len = 4 * ((size_t)nglyphs + 1);
        for (int i = 0; i <= nglyphs; ++i) w32(p + 4 * (size_t)i, (uint32_t)loca[i < 4 ? i : 4]);
        p += tl->len;
    }
    /* maxp 0.5 */
    table* tm = &t[nt++];
    tm->tag = "maxp", tm->at = p, tm->len = 6;
    w32(p, 0x00005000u), w16(p + 4, (uint32_t)nglyphs);
    p += 8;
    /* Verzeichnis */
    if (cff) memcpy(g_font, "OTTO", 4);
    else w32(0, 0x00010000u);
    w16(4, (uint32_t)nt);
    for (int i = 0; i < nt; ++i) {
        const size_t r = 12 + 16 * (size_t)i;
        memcpy(&g_font[r], t[i].tag, 4);
        w32(r + 8, (uint32_t)t[i].at), w32(r + 12, (uint32_t)t[i].len);
    }
    return p;
}

/* ── Prüfungen ─────────────────────────────────────────────────────────── */

static void synthetic(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_TT);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const float s = T->scale_for_pixel_height(f, 20.0f);
    CHECK(absd(s - 0.02f) < 1e-7f);
    nhal_ttf_metrics m;
    T->metrics(f, s, &m);
    CHECK(absd(m.ascent - 16.0f) < 1e-4f && absd(m.descent + 4.0f) < 1e-4f && m.line_gap == 0.0f);
    CHECK(T->glyph_index(f, 'A') == 1 && T->glyph_index(f, 'O') == 2 && T->glyph_index(f, 'C') == 3);
    CHECK(T->glyph_index(f, 'B') == 0 && T->glyph_index(f, 0x1F600) == 0); /* nur cmap 4 */
    CHECK(absd(T->kerning(f, 1, 2, s) + 2.0f) < 1e-5f && T->kerning(f, 2, 1, s) == 0.0f);

    nhal_ttf_glyph_info gi;
    CHECK_OK(T->glyph_info(f, 1, s, &gi));
    CHECK(gi.x0 == 0 && gi.y0 == -10 && gi.x1 == 10 && gi.y1 == 0 && absd(gi.advance - 12.0f) < 1e-5f);
    CHECK(T->glyph_info(f, 99, s, &gi).code == NHAL_ERR_NOT_FOUND);
    CHECK_OK(T->glyph_info(f, 0, s, &gi));
    CHECK(gi.x1 == gi.x0); /* leer */

    uint8_t px[16 * 16];
    /* Quadrat genau auf Pixelgrenzen: alles voll */
    CHECK_OK(T->rasterize(f, 1, s, px, 10, 10, 10));
    int full = 0;
    for (int i = 0; i < 100; ++i) full += px[i] == 255;
    CHECK(full == 100);
    /* Halbe Pixel: rechte Spalte und oberste Zeile halb, Ecke ein Viertel */
    const float s2 = 0.021f;
    CHECK_OK(T->glyph_info(f, 1, s2, &gi));
    CHECK(gi.x1 - gi.x0 == 11 && gi.y1 - gi.y0 == 11);
    CHECK_OK(T->rasterize(f, 1, s2, px, 11, 11, 16));
    CHECK(abs(px[5 * 16 + 10] - 128) <= 1 && abs(px[0 * 16 + 5] - 128) <= 1 && abs(px[0 * 16 + 10] - 64) <= 1);
    CHECK(px[5 * 16 + 5] == 255);
    printf("truetype_test: Quadrat exakt, Kanten bei 10,5 px: Rand %d, Ecke %d\n", px[5 * 16 + 10], px[10]);
    /* Kreis aus vier Kontrollpunkten: Fläche 5/6 des Quadrats */
    CHECK_OK(T->rasterize(f, 2, s, px, 10, 10, 10));
    double sum = 0.0;
    for (int i = 0; i < 100; ++i) sum += px[i] / 255.0;
    CHECK(absd(sum - 100.0 * 5.0 / 6.0) < 0.8); /* Rest: Zerlegung der Kurven in Strecken */
    CHECK(px[0] < 64 && px[55] == 255 && abs(px[9] - px[0]) <= 1 && abs(px[90] - px[0]) <= 1); /* Ecken symmetrisch leer */
    printf("truetype_test: Kreis – Fläche %.2f von %.2f Pixeln\n", sum, 100.0 * 5.0 / 6.0);
    /* zusammengesetzt: Quadrat halb so groß, 10 px versetzt */
    CHECK_OK(T->glyph_info(f, 3, s, &gi));
    CHECK(gi.x0 == 10 && gi.x1 == 15 && gi.y0 == -5 && gi.y1 == 0);
    CHECK_OK(T->rasterize(f, 3, s, px, 5, 5, 5));
    full = 0;
    for (int i = 0; i < 25; ++i) full += px[i] == 255;
    CHECK(full == 25);

    /* Atlas */
    static uint8_t atlas[32 * 32 * 4];
    nhal_gfx2d_glyph glyphs[8];
    nhal_ttf_bake_desc bd = { 20.0f, NULL, 0, atlas, 32, 32, glyphs, 8 };
    nhal_ttf_bake_result br;
    CHECK_OK(T->bake(f, &bd, &br));
    CHECK(br.glyph_count == 3 && br.line_height == 20 && br.used_height <= 32);
    CHECK(glyphs[0].codepoint == 'A' && glyphs[1].codepoint == 'C' && glyphs[2].codepoint == 'O');
    CHECK(glyphs[0].w == 10 && glyphs[0].h == 10 && glyphs[0].offset_x == 0 && glyphs[0].offset_y == 6 &&
          glyphs[0].advance == 12);
    CHECK(glyphs[1].offset_x == 10 && glyphs[1].offset_y == 11);
    const nhal_gfx2d_glyph* a = &glyphs[0];
    const uint8_t* texel = &atlas[((size_t)(a->y + 4) * 32 + a->x + 4) * 4];
    CHECK(texel[0] == 255 && texel[3] == 255);
    CHECK(atlas[3] == 0); /* Rand frei */
    bd.glyph_capacity = 2;
    CHECK(T->bake(f, &bd, &br).code == NHAL_ERR_OUT_OF_MEMORY);
    bd.glyph_capacity = 8;
    bd.atlas_width = bd.atlas_height = 12;
    CHECK(T->bake(f, &bd, &br).code == NHAL_ERR_OUT_OF_MEMORY);
    const uint32_t only_o[2] = { 'O', 'x' };
    bd.atlas_width = bd.atlas_height = 32;
    bd.codepoints = only_o;
    bd.codepoint_count = 2;
    CHECK_OK(T->bake(f, &bd, &br));
    CHECK(br.glyph_count == 1 && glyphs[0].codepoint == 'O');
    T->destroy(f);
    printf("truetype_test: Maße, Kerning, zusammengesetzte Glyphe, Atlas geprüft\n");

    /* cmap 12 wird vor cmap 4 gewählt und reicht über 0xFFFF hinaus */
    g_size = build(FONT_CMAP12);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (f) {
        CHECK(T->glyph_index(f, 0x1F600) == 1 && T->glyph_index(f, 'C') == 3);
        T->destroy(f);
    }
}

/* Kerning aus GPOS hat Vorrang vor 'kern'; CFF-Umrisse wie die glyf-Glyphen. */
static void gpos_and_cff(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_GPOS);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (f) {
        const float s = 0.02f;
        CHECK(absd(T->kerning(f, 1, 2, s) + 3.0f) < 1e-5f); /* GPOS −150 statt kern −100 */
        CHECK(absd(T->kerning(f, 2, 1, s) - 0.8f) < 1e-5f && absd(T->kerning(f, 2, 3, s) + 0.6f) < 1e-5f);
        CHECK(T->kerning(f, 1, 3, s) == 0.0f && T->kerning(f, 3, 1, s) == 0.0f && T->kerning(f, 1, 99, s) == 0.0f);
        T->destroy(f);
        printf("truetype_test: GPOS-Kerning (Klassen, Extension mit Glyphenpaaren) vor 'kern'\n");
    }

    g_size = build(FONT_CFF);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const float s = T->scale_for_pixel_height(f, 20.0f);
    CHECK(T->glyph_index(f, 'A') == 1 && T->glyph_index(f, 'O') == 2 && T->glyph_index(f, 'C') == 3);
    CHECK(absd(T->kerning(f, 1, 2, s) + 2.0f) < 1e-5f);
    nhal_ttf_glyph_info gi;
    CHECK_OK(T->glyph_info(f, 1, s, &gi));
    CHECK(gi.x0 == 0 && gi.y0 == -10 && gi.x1 == 10 && gi.y1 == 0 && absd(gi.advance - 12.0f) < 1e-5f);
    CHECK_OK(T->glyph_info(f, 0, s, &gi));
    CHECK(gi.x1 == gi.x0);
    uint8_t px[16 * 16], px3[16 * 16];
    CHECK_OK(T->rasterize(f, 1, s, px, 10, 10, 10));
    int full = 0;
    for (int i = 0; i < 100; ++i) full += px[i] == 255;
    CHECK(full == 100);
    /* Kreis aus kubischen Kurven: Grenzen exakt über die Extrema, Fläche 5/6 von 12 × 12 */
    CHECK_OK(T->glyph_info(f, 2, s, &gi));
    CHECK(gi.x0 == 0 && gi.x1 == 12 && gi.y0 == -12 && gi.y1 == 0);
    CHECK_OK(T->rasterize(f, 2, s, px, 12, 12, 12));
    CHECK_OK(T->rasterize(f, 3, s, px3, 12, 12, 12));
    double sum = 0.0;
    int diff = 0;
    for (int i = 0; i < 144; ++i) {
        sum += px[i] / 255.0;
        diff = abs(px[i] - px3[i]) > diff ? abs(px[i] - px3[i]) : diff;
    }
    CHECK(absd(sum - 144.0 * 5.0 / 6.0) < 0.8 && diff <= 1);
    T->destroy(f);
    printf("truetype_test: CFF – Quadrat exakt, Kreis %.2f von %.2f Pixeln, rrcurveto = hvcurveto (±%d)\n", sum,
           144.0 * 5.0 / 6.0, diff);
}

/* Breite und rechte Kante (Schrifteinheiten bei scale 1) von Glyphe g. */
static bool box_is(const nhal_ttf_font* f, uint32_t g, int adv, int right) {
    nhal_ttf_glyph_info gi;
    if (T->glyph_info(f, g, 1.0f, &gi).code != NHAL_OK) return false;
    return absd(gi.advance - (float)adv) < 1e-3 && gi.x0 == 0 && gi.x1 == right && gi.y0 == -500 && gi.y1 == 0;
}

static void cff2(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_CFF2);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    nhal_ttf_axis ax[2];
    CHECK(T->axes(f, ax, 2) == 1 && ax[0].tag == NHAL_TTF_TAG('w', 'g', 'h', 't'));
    CHECK(ax[0].min == 100.0f && ax[0].def == 400.0f && ax[0].max == 900.0f);
    CHECK(box_is(f, 1, 600, 500) && box_is(f, 2, 600, 500) && box_is(f, 3, 600, 250)); /* Standard */
    const nhal_ttf_variation full = { NHAL_TTF_TAG('w', 'g', 'h', 't'), 900.0f };
    CHECK_OK(T->set_variation(f, &full, 1));
    CHECK(box_is(f, 1, 900, 800) && box_is(f, 2, 900, 800) && box_is(f, 3, 750, 400));
    const nhal_ttf_variation half[2] = { { NHAL_TTF_TAG('w', 'd', 't', 'h'), 50.0f },
                                         { NHAL_TTF_TAG('w', 'g', 'h', 't'), 650.0f } }; /* 0,5 → avar 0,25 */
    CHECK_OK(T->set_variation(f, half, 2));
    CHECK(box_is(f, 1, 675, 575) && box_is(f, 2, 675, 575) && box_is(f, 3, 638, 288));
    const nhal_ttf_variation light = { NHAL_TTF_TAG('w', 'g', 'h', 't'), 50.0f }; /* unter min: Region greift nicht */
    CHECK_OK(T->set_variation(f, &light, 1));
    CHECK(box_is(f, 1, 600, 500));
    uint8_t px[16 * 12];
    CHECK_OK(T->set_variation(f, &full, 1));
    CHECK_OK(T->rasterize(f, 1, 0.02f, px, 16, 10, 16)); /* 800 × 500 Einheiten = 16 × 10 Pixel */
    int covered = 0;
    for (int i = 0; i < 16 * 10; ++i) covered += px[i] == 255;
    CHECK(covered == 160);
    CHECK_OK(T->set_variation(f, NULL, 0));
    CHECK(box_is(f, 1, 600, 500));
    CHECK(T->set_variation(f, NULL, 1).code == NHAL_ERR_INVALID_ARGUMENT);
    T->destroy(f);
    g_size = build(FONT_TT);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (f) {
        CHECK(T->axes(f, NULL, 0) == 0);
        CHECK(T->set_variation(f, &full, 1).code == NHAL_ERR_UNSUPPORTED);
        CHECK_OK(T->set_variation(f, NULL, 0));
        T->destroy(f);
    }
    printf("truetype_test: CFF2 – blend (auch in Subroutine, zwei Werte, vsindex), avar 0,5 → 0,25, HVAR-Breiten\n");
}

/* Pixelgrenzen und Breite bei scale 1. */
static bool info_is(const nhal_ttf_font* f, uint32_t g, int adv, int x0, int x1, int y0) {
    nhal_ttf_glyph_info gi;
    if (T->glyph_info(f, g, 1.0f, &gi).code != NHAL_OK) return false;
    return absd(gi.advance - (float)adv) < 1e-3 && gi.x0 == x0 && gi.x1 == x1 && gi.y0 == y0;
}

static void gvar(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_GVAR);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    CHECK(T->axes(f, NULL, 0) == 1);
    CHECK(info_is(f, 1, 600, 0, 500, -500) && info_is(f, 3, 600, 500, 750, -250));
    const nhal_ttf_variation full = { NHAL_TTF_TAG('w', 'g', 'h', 't'), 900.0f };
    CHECK_OK(T->set_variation(f, &full, 1));
    CHECK(info_is(f, 1, 900, 0, 800, -500));          /* Punkt 2 interpoliert, Breite über Phantom */
    CHECK(info_is(f, 3, 600, 600, 1000, -250));       /* Teil variiert mit, Versatz +100 */
    CHECK(info_is(f, 2, 600, 0, 500, -500));          /* ohne Daten unverändert */
    uint8_t px[16 * 10];
    CHECK_OK(T->rasterize(f, 1, 0.02f, px, 16, 10, 16)); /* 800 × 500 = 16 × 10 Pixel */
    int covered = 0;
    for (int i = 0; i < 160; ++i) covered += px[i] == 255;
    CHECK(covered == 160);
    const nhal_ttf_variation half = { NHAL_TTF_TAG('w', 'g', 'h', 't'), 650.0f };
    CHECK_OK(T->set_variation(f, &half, 1));
    CHECK(info_is(f, 1, 750, 0, 650, -500) && info_is(f, 3, 600, 550, 875, -250));
    T->destroy(f);
    printf("truetype_test: gvar – Punktliste mit Interpolation, Phantom-Breite, zusammengesetzte Glyphe\n");
}

/* Formen mit gewählten Features; prüft Glyphen und Cluster. */
static bool shaped(const nhal_ttf_font* f, const char* text, const char* feature, const uint32_t* want_g,
                   const uint32_t* want_c, uint32_t want_n) {
    uint32_t cps[16], g[16], c[16], n = 0, count = 0;
    for (; text[count]; ++count) cps[count] = (unsigned char)text[count];
    uint32_t tag = 0;
    if (feature) tag = NHAL_TTF_TAG(feature[0], feature[1], feature[2], feature[3]);
    const nhal_ttf_shape_desc d = { sizeof d, 0, 0, &tag, 1 };
    if (T->shape(f, cps, count, feature ? &d : NULL, g, c, 16, &n).code != NHAL_OK || n != want_n) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (g[i] != want_g[i] || c[i] != want_c[i]) return false;
    return true;
}

static void gsub(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_GSUB);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    static const uint32_t g2[1] = { 2 }, c0[4] = { 0, 0, 2, 2 }, g12[2] = { 1, 2 }, c01[3] = { 0, 1, 1 },
                          g123[3] = { 1, 2, 3 }, c012[3] = { 0, 1, 2 }, g32[2] = { 3, 2 }, g33[2] = { 3, 3 },
                          g11[2] = { 1, 1 }, g1111[4] = { 1, 1, 1, 1 }, g111[3] = { 1, 1, 1 }, g132[3] = { 1, 3, 2 };
    CHECK(shaped(f, "AC", "liga", g2, c0, 1));          /* Ligatur, Cluster 0 */
    CHECK(shaped(f, "AAC", "liga", g12, c012, 2));      /* erst ab der zweiten A */
    CHECK(shaped(f, "AOC", "liga", g123, c012, 3));     /* Mark dazwischen: ohne Flag keine Ligatur */
    CHECK(shaped(f, "AOC", "dlig", g32, c0, 2));        /* mit Flag: Mark übersprungen, bleibt stehen, gleicher Cluster */
    CHECK(shaped(f, "CO", "calt", g12, c012, 2));       /* Kontext: C vor O → A */
    CHECK(shaped(f, "CC", "calt", g33, c012, 2));
    CHECK(shaped(f, "O", "ccmp", g11, c0, 2));          /* Mehrfach: beide aus Zeichen 0 */
    CHECK(shaped(f, "AC", "ss01", g33, c012, 2));       /* Extension */
    CHECK(shaped(f, "ACO", NULL, g1111, c0, 4));        /* Standard: liga, calt, ccmp nacheinander */
    CHECK(shaped(f, "CO", NULL, g111, c01, 3));
    uint32_t cps[3] = { 'O', 'O', 'O' }, g[8], n = 99;
    CHECK(T->shape(f, cps, 3, NULL, g, NULL, 5, &n).code == NHAL_ERR_OUT_OF_MEMORY); /* 6 Glyphen nötig */
    CHECK(T->shape(f, cps, 3, NULL, g, NULL, 2, &n).code == NHAL_ERR_OUT_OF_MEMORY && n == 0);
    CHECK(T->shape(f, cps, 3, NULL, NULL, NULL, 8, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->shape(NULL, cps, 3, NULL, g, NULL, 8, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_ttf_shape_desc bad = { 0, 0, 0, NULL, 0 };
    CHECK(T->shape(f, cps, 3, &bad, g, NULL, 8, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(T->shape(f, cps, 0, NULL, NULL, NULL, 0, &n));
    CHECK(n == 0);
    const nhal_ttf_shape_desc cyrl = { sizeof cyrl, NHAL_TTF_TAG('c', 'y', 'r', 'l'), 0, NULL, 0 };
    CHECK_OK(T->shape(f, cps, 1, &cyrl, g, NULL, 8, &n)); /* fehlt: erstes Sprachsystem */
    CHECK(n == 2);
    T->destroy(f);
    g_size = build(FONT_TT); /* ohne GSUB: nur cmap */
    CHECK_OK(T->load(g_font, g_size, &f));
    if (f) {
        CHECK(shaped(f, "ACO", NULL, g132, c012, 3));
        T->destroy(f);
    }
    printf("truetype_test: GSUB – Ligatur, Kontext, Mehrfach, Extension, Mark-Flag, Standard-Features\n");
}

static bool shaped_in(const nhal_ttf_font* f, uint32_t script, const uint32_t* cps, uint32_t count,
                      const uint32_t* want_g, const uint32_t* want_c, uint32_t want_n) {
    uint32_t g[16], c[16], n = 0;
    const nhal_ttf_shape_desc d = { sizeof d, script, 0, NULL, 0 };
    if (T->shape(f, cps, count, script ? &d : NULL, g, c, 16, &n).code != NHAL_OK || n != want_n) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (g[i] != want_g[i] || c[i] != want_c[i]) return false;
    return true;
}

static bool shaped_cp(const nhal_ttf_font* f, const uint32_t* cps, uint32_t count, const uint32_t* want_g,
                      const uint32_t* want_c, uint32_t want_n) {
    return shaped_in(f, 0, cps, count, want_g, want_c, want_n);
}

/* Verbindungsformen wie die Zustandsmaschine von HarfBuzz (Skript 'arab'). */
static void joining(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_JOIN);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const uint32_t arab = NHAL_TTF_TAG('a', 'r', 'a', 'b');
    static const uint32_t b1[1] = { 0x628 }, b2[2] = { 0x628, 0x628 }, b3[3] = { 0x628, 0x628, 0x628 },
                          ba[2] = { 0x628, 0x627 }, ab[2] = { 0x627, 0x628 }, bzwj[2] = { 0x628, 0x200D },
                          bzwnjb[3] = { 0x628, 0x200C, 0x628 }, btat[2] = { 0x628, 0x640 },
                          bfathab[3] = { 0x628, 0x64E, 0x628 }, bspb[3] = { 0x628, ' ', 0x628 };
    static const uint32_t g10[1] = { 10 }, g13_11[2] = { 13, 11 }, g13_12_11[3] = { 13, 12, 11 }, g13_21[2] = { 13, 21 },
                          g20_10[2] = { 20, 10 }, g13[1] = { 13 }, g10_10[2] = { 10, 10 }, g13_3[2] = { 13, 3 },
                          g13_0_11[3] = { 13, 0, 11 }, g10_0_10[3] = { 10, 0, 10 }, g1_1[2] = { 1, 1 },
                          c0[3] = { 0, 0, 0 }, c01[2] = { 0, 1 }, c012[3] = { 0, 1, 2 }, c02[2] = { 0, 2 }, c002[3] = { 0, 0, 2 };
    CHECK(shaped_in(f, arab, b1, 1, g10, c0, 1));               /* allein: isol */
    CHECK(shaped_in(f, arab, b2, 2, g13_11, c01, 2));           /* init, fina */
    CHECK(shaped_in(f, arab, b3, 3, g13_12_11, c012, 3));       /* init, medi, fina */
    CHECK(shaped_in(f, arab, ba, 2, g13_21, c01, 2));           /* Alef verbindet nach rechts */
    CHECK(shaped_in(f, arab, ab, 2, g20_10, c01, 2));           /* aber nicht nach links */
    CHECK(shaped_in(f, arab, bzwj, 2, g13, c0, 1));             /* ZWJ verbindet und fällt weg */
    CHECK(shaped_in(f, arab, bzwnjb, 3, g10_10, c01, 2));       /* ZWNJ trennt, sein Cluster geht an den Beh danach */
    CHECK(shaped_in(f, arab, btat, 2, g13_3, c01, 2));          /* Tatweel verbindet (keine fina-Glyphe) */
    CHECK(shaped_in(f, arab, bfathab, 3, g13_0_11, c002, 3));   /* Vokalzeichen ist durchsichtig, gehört zum Beh */
    CHECK(shaped_in(f, arab, bspb, 3, g10_0_10, c012, 3));      /* Leerzeichen trennt */
    CHECK(shaped_in(f, 0, b2, 2, g1_1, c01, 2));                /* ohne Skript 'arab': keine Formen */
    /* MCM: Hamza oben (Klasse 230) kommt vor die Kasra (Klasse 32) */
    static const uint32_t bkh[3] = { 0x628, 0x650, 0x654 }, g10_5_4[3] = { 10, 5, 4 }, g1_4_5[3] = { 1, 4, 5 };
    CHECK(shaped_in(f, arab, bkh, 3, g10_5_4, c0, 3));
    CHECK(shaped_in(f, 0, bkh, 3, g1_4_5, c0, 3)); /* ohne 'arab': nach Klasse geordnet */
    T->destroy(f);
    printf("truetype_test: Verbindungsformen – isol, init, medi, fina, Alef, ZWJ, ZWNJ, Tatweel, Vokalzeichen, MCM\n");
}

/* Indisch (Devanagari, neues Schema 'dev2'): Silben, linke Matra, Reph,
 * Halbform, ZWNJ, gebrochene Silben und Vokalfolgen mit Dotted Circle. */
static void indic(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_INDIC);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const uint32_t deva = NHAL_TTF_TAG('d', 'e', 'v', 'a');
    static const uint32_t ka_i[2] = { 0x915, 0x93F }, rk[3] = { 0x930, 0x94D, 0x915 }, kss[3] = { 0x915, 0x94D, 0x937 },
                          kzss[4] = { 0x915, 0x94D, 0x200C, 0x937 }, i[1] = { 0x93F }, ae[2] = { 0x905, 0x945 },
                          ka_i_ka[3] = { 0x915, 0x93F, 0x915 }, ra_ka_i[4] = { 0x930, 0x94D, 0x915, 0x93F };
    static const uint32_t g4_1[2] = { 4, 1 }, g1_9[2] = { 1, 9 }, g10_3[2] = { 10, 3 }, g1_5_3[3] = { 1, 5, 3 },
                          g4_6[2] = { 4, 6 }, g7_6_8[3] = { 7, 6, 8 }, g4_1_1[3] = { 4, 1, 1 },
                          g4_1_9[3] = { 4, 1, 9 }, c00[3] = { 0, 0, 0 }, c02[2] = { 0, 2 }, c003[3] = { 0, 0, 3 },
                          c002[3] = { 0, 0, 2 }, c0000[3] = { 0, 0, 0 };
    CHECK(shaped_in(f, deva, ka_i, 2, g4_1, c00, 2));       /* Matra i steht links */
    CHECK(shaped_in(f, deva, rk, 3, g1_9, c00, 2));       /* Ra + Virama wird Reph hinter der Basis */
    CHECK(shaped_in(f, deva, kss, 3, g10_3, c02, 2));     /* Halbform */
    CHECK(shaped_in(f, deva, kzss, 4, g1_5_3, c003, 3));  /* ZWNJ verhindert die Halbform und fällt weg */
    CHECK(shaped_in(f, deva, i, 1, g4_6, c00, 2));        /* gebrochen: Dotted Circle, Matra davor */
    CHECK(shaped_in(f, deva, ae, 2, g7_6_8, c00, 3));     /* A + Candra e: Dotted Circle dazwischen */
    CHECK(shaped_in(f, deva, ka_i_ka, 3, g4_1_1, c002, 3));   /* zwei Silben */
    CHECK(shaped_in(f, deva, ra_ka_i, 4, g4_1_9, c0000, 3));  /* Matra links, Reph rechts */
    T->destroy(f);
    printf("truetype_test: Indisch – Silben, linke Matra, Reph, Halbform, ZWNJ, Dotted Circle\n");
}

/* Khmer wie HarfBuzz: Coeng + Ro vor die Basis (pref), linkes Vokalzeichen
 * an den Anfang, geteilte Vokalzeichen, Unterformen (blwf), Robat,
 * gebrochene Silben mit Dotted Circle; ZWJ wird beim Abgleich von clig
 * übersprungen, ZWNJ nicht. */
static void khmer(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_KHMER);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const uint32_t khmr = NHAL_TTF_TAG('k', 'h', 'm', 'r');
    static const uint32_t ka_ro[3] = { 0x1780, 0x17D2, 0x179A }, ka_oe[2] = { 0x1780, 0x17BE },
                          ka_ka[3] = { 0x1780, 0x17D2, 0x1780 }, coeng_ka[2] = { 0x17D2, 0x1780 },
                          ka_zwj_i[3] = { 0x1780, 0x200D, 0x17B7 }, ka_zwnj_i[3] = { 0x1780, 0x200C, 0x17B7 },
                          ka_ro_oe[4] = { 0x1780, 0x17D2, 0x179A, 0x17BE }, ka_robat[2] = { 0x1780, 0x17CC },
                          robat[1] = { 0x17CC };
    static const uint32_t g10_1[2] = { 10, 1 }, g4_1_5[3] = { 4, 1, 5 }, g1_11[2] = { 1, 11 }, g9_11[2] = { 9, 11 },
                          g12[1] = { 12 }, g1_3[2] = { 1, 3 }, g4_10_1_5[4] = { 4, 10, 1, 5 }, g1_6[2] = { 1, 6 },
                          g9_6[2] = { 9, 6 }, c0[4] = { 0, 0, 0, 0 }, c01[2] = { 0, 1 };
    CHECK(shaped_in(f, khmr, ka_ro, 3, g10_1, c0, 2));          /* Coeng + Ro vor die Basis, pref */
    CHECK(shaped_in(f, khmr, ka_oe, 2, g4_1_5, c0, 3));         /* OE geteilt, linker Teil vorn */
    CHECK(shaped_in(f, khmr, ka_ka, 3, g1_11, c0, 2));          /* Unterform */
    CHECK(shaped_in(f, khmr, coeng_ka, 2, g9_11, c0, 2));       /* gebrochen: Dotted Circle als Basis */
    CHECK(shaped_in(f, khmr, ka_zwj_i, 3, g12, c0, 1));         /* clig überspringt ZWJ */
    CHECK(shaped_in(f, khmr, ka_zwnj_i, 3, g1_3, c01, 2));      /* ZWNJ trennt */
    CHECK(shaped_in(f, khmr, ka_ro_oe, 4, g4_10_1_5, c0, 4));   /* Vokal links vor Coeng + Ro */
    CHECK(shaped_in(f, khmr, ka_robat, 2, g1_6, c0, 2));        /* Robat gehört zur Silbe */
    CHECK(shaped_in(f, khmr, robat, 1, g9_6, c0, 2));           /* Robat allein: Dotted Circle */
    T->destroy(f);
    printf("truetype_test: Khmer – Coeng + Ro, linke und geteilte Vokale, Unterformen, Robat, Dotted Circle, Joiner\n");
}

/* Myanmar wie HarfBuzz (Schrift mit 'mym2'): linkes Vokalzeichen und Medial
 * Ra vor die Basis, Kinzi hinter die Basis, Unterform (blwf), gebrochene
 * Silbe mit Dotted Circle. */
static void myanmar(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_MYANMAR);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const uint32_t mymr = NHAL_TTF_TAG('m', 'y', 'm', 'r');
    static const uint32_t ka_e[2] = { 0x1000, 0x1031 }, ka_r[2] = { 0x1000, 0x103C }, ka_r_e[3] = { 0x1000, 0x103C, 0x1031 },
                          kinzi[4] = { 0x1004, 0x103A, 0x1039, 0x1002 }, ka_ka[3] = { 0x1000, 0x1039, 0x1000 },
                          e[1] = { 0x1031 };
    static const uint32_t g4_1[2] = { 4, 1 }, g7_1[2] = { 7, 1 }, g4_7_1[3] = { 4, 7, 1 }, g2_3_6_5[4] = { 2, 3, 6, 5 },
                          g1_9[2] = { 1, 9 }, g4_8[2] = { 4, 8 }, c0[4] = { 0, 0, 0, 0 };
    CHECK(shaped_in(f, mymr, ka_e, 2, g4_1, c0, 2));          /* E steht links */
    CHECK(shaped_in(f, mymr, ka_r, 2, g7_1, c0, 2));          /* Medial Ra vor der Basis */
    CHECK(shaped_in(f, mymr, ka_r_e, 3, g4_7_1, c0, 3));      /* E vor Medial Ra */
    CHECK(shaped_in(f, mymr, kinzi, 4, g2_3_6_5, c0, 4));     /* Kinzi hinter die Basis */
    CHECK(shaped_in(f, mymr, ka_ka, 3, g1_9, c0, 2));         /* Unterform */
    CHECK(shaped_in(f, mymr, e, 1, g4_8, c0, 2));             /* gebrochen: Dotted Circle */
    T->destroy(f);
    printf("truetype_test: Myanmar – linke Vokale, Medial Ra, Kinzi, Unterform, Dotted Circle\n");
}

/* USE wie HarfBuzz (Balinesisch): linkes Vokalzeichen an den Anfang, Repha
 * (aus der cmap und per rphf) hinter die Basis, pref-Form wie ein linkes
 * Vokalzeichen, Formen nach Silben (init/fina), Dotted Circle. */
static void use_engine(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_USE);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const uint32_t bali = NHAL_TTF_TAG('b', 'a', 'l', 'i');
    static const uint32_t ka_e[2] = { 0x1B13, 0x1B3E }, reph_ka[2] = { 0x0D4E, 0x1B13 },
                          ra_ka[3] = { 0x1B2D, 0x1B44, 0x1B13 }, ka_ba[3] = { 0x1B13, 0x1B44, 0x1B29 },
                          e[1] = { 0x1B3E }, ka_ka[2] = { 0x1B13, 0x1B13 };
    static const uint32_t g4_1[2] = { 4, 1 }, g1_5[2] = { 1, 5 }, g1_8[2] = { 1, 8 }, g9_1[2] = { 9, 1 },
                          g4_6[2] = { 4, 6 }, g10_11[2] = { 10, 11 }, c0[3] = { 0, 0, 0 }, c01[2] = { 0, 1 };
    CHECK(shaped_in(f, bali, ka_e, 2, g4_1, c0, 2));      /* Taling steht links */
    CHECK(shaped_in(f, bali, reph_ka, 2, g1_5, c0, 2));   /* Repha hinter die Basis */
    CHECK(shaped_in(f, bali, ra_ka, 3, g1_8, c0, 2));     /* rphf-Form wird Repha */
    CHECK(shaped_in(f, bali, ka_ba, 3, g9_1, c0, 2));     /* pref-Form an den Anfang */
    CHECK(shaped_in(f, bali, e, 1, g4_6, c0, 2));         /* gebrochen: Dotted Circle */
    CHECK(shaped_in(f, bali, ka_ka, 2, g10_11, c01, 2));  /* zwei Silben: init, fina */
    T->destroy(f);
    printf("truetype_test: USE – linke Vokale, Repha, rphf, pref, Formen nach Silben, Dotted Circle\n");
}

/* Arabisch ohne GSUB-Formen: Ersatzformen aus den Präsentationsformen der
 * cmap, Lam-Alef und Shadda + Fatha als Ligaturen (wie HarfBuzz). */
static void arabic_fallback(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_ARABFB);
    CHECK(g_size < sizeof g_font);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    const uint32_t arab = NHAL_TTF_TAG('a', 'r', 'a', 'b');
    static const uint32_t bb[2] = { 0x628, 0x628 }, b1[1] = { 0x628 }, la[2] = { 0x644, 0x627 },
                          bfs[3] = { 0x628, 0x64E, 0x651 };
    static const uint32_t g10_9[2] = { 10, 9 }, g8[1] = { 8 }, g12[1] = { 12 }, g8_6[2] = { 8, 6 }, g2_2[2] = { 2, 2 },
                          c01[2] = { 0, 1 }, c0[2] = { 0, 0 };
    CHECK(shaped_in(f, arab, bb, 2, g10_9, c01, 2));  /* init, fina */
    CHECK(shaped_in(f, arab, b1, 1, g8, c0, 1));      /* isol */
    CHECK(shaped_in(f, arab, la, 2, g12, c0, 1));     /* Lam init + Alef fina → Lam-Alef */
    CHECK(shaped_in(f, arab, bfs, 3, g8_6, c0, 2));   /* Shadda vor Fatha, dann Ligatur */
    CHECK(shaped_in(f, 0, bb, 2, g2_2, c01, 2));      /* ohne 'arab': keine Formen */
    T->destroy(f);
    printf("truetype_test: arabische Ersatzformen – Formen, Lam-Alef, Shadda-Ligatur\n");
}

/* Normalisierung vor GSUB: A → 1, Akut U+0301 → 2, Á → 3; U+0323 (Punkt
 * darunter, Klasse 220) und U+0341 (zerlegt sich in U+0301) fehlen. */
static void normalization(void) {
    nhal_ttf_font* f = NULL;
    g_size = build(FONT_NORM);
    CHECK_OK(T->load(g_font, g_size, &f));
    if (!f) return;
    static const uint32_t a_acute[2] = { 'A', 0x301 }, precomposed[1] = { 0xC1 }, tone[2] = { 'A', 0x341 },
                          lone[1] = { 0x341 }, below_acute[3] = { 'A', 0x323, 0x301 },
                          acute_below[3] = { 'A', 0x301, 0x323 }, missing[1] = { 0xC0 },
                          vs[3] = { 'A', 0x301, 0xFE00 }, mark_first[2] = { 0x301, 'A' };
    static const uint32_t g3[1] = { 3 }, c0[3] = { 0, 0, 0 }, g2[1] = { 2 }, g30[2] = { 3, 0 }, g0[1] = { 0 },
                          g21[2] = { 2, 1 }, c01[2] = { 0, 1 }, c03[2] = { 0, 3 }, g11[2] = { 1, 1 };
    CHECK(shaped_cp(f, a_acute, 2, g3, c0, 1));     /* A + Akut → Á, Cluster 0 */
    CHECK(shaped_cp(f, precomposed, 1, g3, c0, 1)); /* fertiges Á bleibt */
    CHECK(shaped_cp(f, tone, 2, g3, c0, 1));        /* U+0341 → U+0301, dann Á */
    CHECK(shaped_cp(f, lone, 1, g2, c0, 1));        /* allein: zerlegt, weil U+0341 fehlt */
    CHECK(shaped_cp(f, below_acute, 3, g30, c0, 2)); /* Punkt darunter blockiert nicht (220 < 230) */
    CHECK(shaped_cp(f, acute_below, 3, g30, c0, 2)); /* erst umgeordnet, dann wie oben */
    CHECK(shaped_cp(f, missing, 1, g0, c0, 1));     /* À: Teile fehlen, bleibt .notdef */
    CHECK(shaped_cp(f, vs, 3, g3, c0, 1));          /* Variationsselektor: nicht zerlegt, Á; fällt weg */
    CHECK(shaped_cp(f, mark_first, 2, g21, c01, 2)); /* Mark am Anfang: kein Starter davor */
    static const uint32_t zwj[4] = { 'A', 0x200D, 0xAD, 'A' }; /* ZWJ und weiches Trennzeichen fallen weg */
    CHECK(shaped_cp(f, zwj, 4, g11, c03, 2));
    uint32_t g[4], n = 0;
    CHECK(T->shape(f, tone, 2, NULL, g, NULL, 2, &n).code == NHAL_OK && n == 1 && g[0] == 3);
    static const uint32_t greek[1] = { 0x1FB7 }; /* ᾷ → α + ͂ + ͅ, vier Stufen tief; alle fehlen */
    CHECK(shaped_cp(f, greek, 1, g0, c0, 1));
    T->destroy(f);
    printf("truetype_test: Normalisierung – zusammensetzen, zerlegen, umordnen, blockieren; unsichtbare Zeichen fallen weg\n");
}

static void broken(void) {
    nhal_ttf_font* f = NULL;
    CHECK(T->load(NULL, 0, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f);
    CHECK(T->load("kein Font, nur Text", 19, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f);
    uint8_t otto[64] = { 'O', 'T', 'T', 'O' };
    CHECK(T->load(otto, sizeof otto, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f); /* ohne Tabellen */
    g_size = build(FONT_CFF);
    for (size_t r = 12; r < 12 + 16 * 10; r += 16) /* CFF-Daten unter dem Namen CFF2: Version falsch */
        if (!memcmp(&g_font[r], "CFF ", 4)) g_font[r + 3] = '2';
    CHECK(T->load(g_font, g_size, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f);
    g_size = build(FONT_TT);
    CHECK(T->load(g_font, 100, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f); /* abgeschnitten */

    /* Bytes verfälschen: laden, messen, rastern – darf nur Fehler liefern */
    static uint8_t copy[2048];
    uint8_t px[64 * 64];
    uint32_t seed = 12345u;
    int loaded = 0;
    static const int kinds[12] = { FONT_TT,    FONT_GPOS,  FONT_CFF,    FONT_GSUB,  FONT_CFF2,    FONT_GVAR,
                                   FONT_JOIN,  FONT_INDIC, FONT_ARABFB, FONT_KHMER, FONT_MYANMAR, FONT_USE };
    for (int round = 0; round < 4000; ++round) {
        g_size = build(kinds[round % 12]);
        memcpy(copy, g_font, g_size);
        const int flips = 1 + round % 6;
        for (int k = 0; k < flips; ++k) {
            seed = seed * 1664525u + 1013904223u;
            const size_t at = (seed >> 8) % g_size;
            seed = seed * 1664525u + 1013904223u;
            copy[at] = (uint8_t)(seed >> 24);
        }
        if (T->load(copy, g_size, &f).code != NHAL_OK) continue;
        ++loaded;
        if (round % 6 >= 4 && T->struct_size >= sizeof *T) { /* CFF2 und gvar an verschiedenen Achsenwerten */
            const nhal_ttf_variation v = { NHAL_TTF_TAG('w', 'g', 'h', 't'), (float)(100 + (round * 37) % 900) };
            (void)T->set_variation(f, &v, 1);
        }
        const float s = T->scale_for_pixel_height(f, 20.0f);
        for (uint32_t g = 0; g < 6; ++g) {
            nhal_ttf_glyph_info gi;
            if (T->glyph_info(f, g, s, &gi).code != NHAL_OK) continue;
            T->rasterize(f, g, s, px, 64, 64, 64);
            (void)T->kerning(f, g, g + 1, s);
        }
        (void)T->glyph_index(f, 'A');
        (void)T->glyph_index(f, 0x1F600);
        static const uint32_t text[6] = { 'A', 'C', 'O', 'C', 'O', 'A' };
        uint32_t sg[32], sc[32], sn = 0;
        if (T->struct_size >= sizeof *T) (void)T->shape(f, text, 6, NULL, sg, sc, 32, &sn);
        static const uint32_t arab_text[6] = { 0x628, 0x627, 0x200D, 0x628, 0x64E, 0xC1 }; /* Formen, ZWJ, Mark */
        const nhal_ttf_shape_desc arab = { sizeof arab, NHAL_TTF_TAG('a', 'r', 'a', 'b'), 0, NULL, 0 };
        if (T->struct_size >= sizeof *T) (void)T->shape(f, arab_text, 6, &arab, sg, sc, 32, &sn);
        static const uint32_t deva_text[9] = { 0x930, 0x94D, 0x915, 0x93F, 0x93F, 0x905, 0x945, 0x200C, 0x94D };
        const nhal_ttf_shape_desc deva = { sizeof deva, NHAL_TTF_TAG('d', 'e', 'v', 'a'), 0, NULL, 0 };
        if (T->struct_size >= sizeof *T) (void)T->shape(f, deva_text, 9, &deva, sg, sc, 32, &sn);
        static const uint32_t khmr_text[9] = { 0x17CC, 0x1780, 0x17D2, 0x179A, 0x17BE, 0x200D, 0x17D2, 0x17B7, 0x17C1 };
        const nhal_ttf_shape_desc khmr = { sizeof khmr, NHAL_TTF_TAG('k', 'h', 'm', 'r'), 0, NULL, 0 };
        if (T->struct_size >= sizeof *T) (void)T->shape(f, khmr_text, 9, &khmr, sg, sc, 32, &sn);
        static const uint32_t mymr_text[9] = { 0x1031, 0x1004, 0x103A, 0x1039, 0x1000, 0x103C, 0x1031, 0x1039, 0x00B2 };
        const nhal_ttf_shape_desc mymr = { sizeof mymr, NHAL_TTF_TAG('m', 'y', 'm', 'r'), 0, NULL, 0 };
        if (T->struct_size >= sizeof *T) (void)T->shape(f, mymr_text, 9, &mymr, sg, sc, 32, &sn);
        static const uint32_t bali_text[9] = { 0x1B3E, 0x1B2D, 0x1B44, 0x1B13, 0x0D4E, 0x1B13, 0x1B44, 0x1B29, 0x1A60 };
        const nhal_ttf_shape_desc bali = { sizeof bali, NHAL_TTF_TAG('b', 'a', 'l', 'i'), 0, NULL, 0 };
        if (T->struct_size >= sizeof *T) (void)T->shape(f, bali_text, 9, &bali, sg, sc, 32, &sn);
        T->destroy(f);
        f = NULL;
    }
    CHECK(loaded > 100);
    printf("truetype_test: 4000 verfälschte Dateien, %d davon geladen und gerastert\n", loaded);
}

static void real_font(void) {
#if !defined(__EMSCRIPTEN__) && !defined(NHAL_PLATFORM_XERNEL)
    const char* path = getenv("NHAL_TTF");
    if (!path || !path[0]) return;
    FILE* fp = fopen(path, "rb");
    if (!fp) {
        printf("truetype_test: %s nicht lesbar – übersprungen\n", path);
        return;
    }
    fseek(fp, 0, SEEK_END);
    const long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t* data = (uint8_t*)malloc((size_t)n);
    const bool ok = data && fread(data, 1, (size_t)n, fp) == (size_t)n;
    fclose(fp);
    nhal_ttf_font* f = NULL;
    if (!ok) {
        free(data);
        printf("truetype_test: %s nicht lesbar – übersprungen\n", path);
        return;
    }
    const nhal_status s = T->load(data, (size_t)n, &f);
    free(data);
    if (s.code != NHAL_OK) {
        printf("truetype_test: %s – %s\n", path, s.reason);
        return;
    }
    const char* var = getenv("NHAL_TTF_VAR"); /* Achsenwerte, z. B. "wght=700,wdth=80" */
    if (var && T->struct_size >= sizeof *T) {
        nhal_ttf_variation vs[8];
        uint32_t nv = 0;
        for (const char* c = var; nv < 8 && strlen(c) >= 6 && c[4] == '=';) {
            char* e = NULL;
            vs[nv].tag = NHAL_TTF_TAG(c[0], c[1], c[2], c[3]);
            vs[nv++].value = strtof(c + 5, &e);
            c = *e == ',' ? e + 1 : e;
        }
        CHECK_OK(T->set_variation(f, vs, nv));
    }
    const char* bounds = getenv("NHAL_TTF_BOUNDS"); /* je Glyphe: Breite und Pixelgrenzen bei scale 1 */
    FILE* bf = bounds ? fopen(bounds, "w") : NULL;
    if (bf) {
        nhal_ttf_glyph_info gi;
        for (uint32_t g = 0; g < 65536u && T->glyph_info(f, g, 1.0f, &gi).code == NHAL_OK; ++g)
            fprintf(bf, "%u %.0f %d %d %d %d\n", g, (double)gi.advance, gi.x0, gi.y0, gi.x1, gi.y1);
        fclose(bf);
    }
    static uint8_t atlas[512 * 512 * 4];
    nhal_gfx2d_glyph glyphs[256];
    const nhal_ttf_bake_desc bd = { 32.0f, NULL, 0, atlas, 512, 512, glyphs, 256 };
    nhal_ttf_bake_result br;
    CHECK_OK(T->bake(f, &bd, &br));
    int umlaut = -1;
    for (uint32_t i = 0; i < br.glyph_count; ++i)
        if (glyphs[i].codepoint == 0xC4u) umlaut = (int)i; /* Ä */
    CHECK(br.glyph_count > 150 && umlaut >= 0);
    if (umlaut >= 0) {
        const nhal_gfx2d_glyph* g = &glyphs[umlaut];
        unsigned cover = 0;
        for (int y = 0; y < g->h; ++y)
            for (int x = 0; x < g->w; ++x) cover += atlas[(((size_t)g->y + (size_t)y) * 512 + g->x + (size_t)x) * 4 + 3];
        CHECK(cover > 0 && g->h > (int)br.line_height / 3);
    }
    const uint32_t ga = T->glyph_index(f, 'A'), gv = T->glyph_index(f, 'V');
    printf("truetype_test: echte Schrift – %u Zeichen, Zeile %u px, Atlas %u Zeilen, Kerning A/V %.2f px\n",
           br.glyph_count, br.line_height, br.used_height, T->kerning(f, ga, gv, T->scale_for_pixel_height(f, 32.0f)));
    const char* text = getenv("NHAL_TTF_SHAPE"); /* Glyphen nach GSUB ausgeben (Abgleich mit anderen Shapern) */
    if (text && T->struct_size >= sizeof *T) {
        uint32_t cps[256], gl[512], cl[512], n = 0, count = 0;
        for (const unsigned char* c = (const unsigned char*)text; *c && count < 256;) { /* UTF-8 */
            uint32_t cp = *c++, extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
            cp &= extra ? (0x3Fu >> extra) : 0x7Fu;
            for (; extra && (*c & 0xC0) == 0x80; --extra) cp = cp << 6 | (*c++ & 0x3Fu);
            cps[count++] = cp;
        }
        CHECK_OK(T->shape(f, cps, count, NULL, gl, cl, 512, &n));
        printf("truetype_test: shape");
        for (uint32_t i = 0; i < n; ++i) printf(" %u=%u", gl[i], cl[i]);
        printf("\n");
    }
    const char* out = getenv("NHAL_TTF_DUMP");
    FILE* d = out ? fopen(out, "wb") : NULL;
    if (d) {
        fprintf(d, "P5\n512 %u\n255\n", br.used_height);
        for (size_t i = 0; i < (size_t)512 * br.used_height; ++i) fputc(atlas[i * 4 + 3], d);
        fclose(d);
    }
    T->destroy(f);
#endif
}

int main(void) {
    nhal_context* ctx = NULL;
    const nhal_request req[1] = { { NHAL_FEATURE_TEXT_TRUETYPE, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &ctx));
    T = nhal_get_text_truetype_v1(ctx);
    if (!T) return check_report("truetype_test");
    synthetic();
    gpos_and_cff();
    if (T->struct_size >= sizeof *T) cff2();
    if (T->struct_size >= sizeof *T) gvar();
    if (T->struct_size >= sizeof *T) gsub();
    if (T->struct_size >= sizeof *T) normalization();
    if (T->struct_size >= sizeof *T) joining();
    if (T->struct_size >= sizeof *T) indic();
    if (T->struct_size >= sizeof *T) arabic_fallback();
    if (T->struct_size >= sizeof *T) khmer();
    if (T->struct_size >= sizeof *T) myanmar();
    if (T->struct_size >= sizeof *T) use_engine();
    broken();
    real_font();
    nhal_shutdown(ctx);
    return check_report("truetype_test");
}
