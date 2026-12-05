/*
 * text.truetype: Der Test baut sich eine kleine TrueType-Datei selbst
 * (Quadrat, Kreis nur aus Kontrollpunkten, zusammengesetzte Glyphe mit
 * Skalierung, Kerning, cmap Format 4 bzw. 12), dazu eine Fassung mit GPOS und
 * eine OpenType-Schrift mit CFF-Umrissen, und prüft Maße, Rasterung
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

enum { FONT_TT = 0, FONT_CMAP12 = 1, FONT_GPOS = 2, FONT_CFF = 4 };

static size_t build(int kind) {
    memset(g_font, 0, sizeof g_font);
    const bool with_cmap12 = (kind & FONT_CMAP12) != 0, cff = (kind & FONT_CFF) != 0;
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
    static const uint16_t ends[4] = { 65, 67, 79, 0xFFFF }, deltas[4] = { (uint16_t)(1 - 65), (uint16_t)(3 - 67),
                                                                            (uint16_t)(2 - 79), 1 };
    w16(s, 4), w16(s + 2, 48), w16(s + 6, 8);
    for (int i = 0; i < 4; ++i) {
        w16(s + 14 + 2 * i, ends[i]);
        w16(s + 24 + 2 * i, ends[i]);
        w16(s + 32 + 2 * i, deltas[i]);
    }
    if (with_cmap12) {
        const size_t c = p + 68;
        static const uint32_t groups[4][3] = { { 65, 65, 1 }, { 67, 67, 3 }, { 79, 79, 2 }, { 0x1F600, 0x1F600, 1 } };
        w16(c, 12), w32(c + 4, 16 + 48), w32(c + 12, 4);
        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 3; ++k) w32(c + 16 + 12 * (size_t)i + 4 * (size_t)k, groups[i][k]);
        tc->len = 68 + 64;
    } else {
        tc->len = 12 + 48;
    }
    p += (tc->len + 3) & ~(size_t)3;
    size_t loca[5];
    if (cff) {
        table* x = &t[nt++];
        x->tag = "CFF ", x->at = p, x->len = put_cff(p);
        p += (x->len + 3) & ~(size_t)3;
    } else {
        table* x = &t[nt++];
        x->tag = "glyf", x->at = p, x->len = put_glyf(p, loca);
        p += (x->len + 3) & ~(size_t)3;
    }
    if (kind & FONT_GPOS) {
        table* x = &t[nt++];
        x->tag = "GPOS", x->at = p, x->len = put_gpos(p);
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
    if (!cff) { /* loca (lang) */
        table* tl = &t[nt++];
        tl->tag = "loca", tl->at = p, tl->len = 20;
        for (int i = 0; i < 5; ++i) w32(p + 4 * (size_t)i, (uint32_t)loca[i]);
        p += 20;
    }
    /* maxp 0.5 */
    table* tm = &t[nt++];
    tm->tag = "maxp", tm->at = p, tm->len = 6;
    w32(p, 0x00005000u), w16(p + 4, 4);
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

static void broken(void) {
    nhal_ttf_font* f = NULL;
    CHECK(T->load(NULL, 0, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f);
    CHECK(T->load("kein Font, nur Text", 19, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f);
    uint8_t otto[64] = { 'O', 'T', 'T', 'O' };
    CHECK(T->load(otto, sizeof otto, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f); /* ohne Tabellen */
    g_size = build(FONT_CFF);
    for (size_t r = 12; r < 12 + 16 * 10; r += 16) /* CFF2 (variabel) wird abgelehnt */
        if (!memcmp(&g_font[r], "CFF ", 4)) g_font[r + 3] = '2';
    CHECK(T->load(g_font, g_size, &f).code == NHAL_ERR_UNSUPPORTED && !f);
    g_size = build(FONT_TT);
    CHECK(T->load(g_font, 100, &f).code == NHAL_ERR_INVALID_ARGUMENT && !f); /* abgeschnitten */

    /* Bytes verfälschen: laden, messen, rastern – darf nur Fehler liefern */
    static uint8_t copy[2048];
    uint8_t px[64 * 64];
    uint32_t seed = 12345u;
    int loaded = 0;
    static const int kinds[3] = { FONT_TT, FONT_GPOS, FONT_CFF };
    for (int round = 0; round < 3000; ++round) {
        g_size = build(kinds[round % 3]);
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
        const float s = T->scale_for_pixel_height(f, 20.0f);
        for (uint32_t g = 0; g < 6; ++g) {
            nhal_ttf_glyph_info gi;
            if (T->glyph_info(f, g, s, &gi).code != NHAL_OK) continue;
            T->rasterize(f, g, s, px, 64, 64, 64);
            (void)T->kerning(f, g, g + 1, s);
        }
        (void)T->glyph_index(f, 'A');
        (void)T->glyph_index(f, 0x1F600);
        T->destroy(f);
        f = NULL;
    }
    CHECK(loaded > 100);
    printf("truetype_test: 3000 verfälschte Dateien, %d davon geladen und gerastert\n", loaded);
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
    broken();
    real_font();
    nhal_shutdown(ctx);
    return check_report("truetype_test");
}
