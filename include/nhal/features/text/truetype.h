/*
 * text.truetype, Version 1: TrueType- und OpenType-Schriften lesen und
 * rastern (CPU).
 *
 * Semantik (gleich auf allen Plattformen):
 *   - load() kopiert die Datei (.ttf, .otf oder die erste Schrift einer .ttc).
 *     Unterstützt: Umrisse aus 'glyf' (einfach und zusammengesetzt, z. B.
 *     Umlaute aus Grundbuchstabe + Punkten) oder 'CFF ' (Type-2-Charstrings
 *     mit Subroutinen, auch CID-Schriften wie Hiragino), Zeichentabellen
 *     'cmap' Format 4 und 12 (Untertabelle in der Reihenfolge von HarfBuzz;
 *     Symbol-Tabellen (3,0) finden U+0000–00FF auch unter U+F0xx), Abstände aus 'hmtx', Kerning aus 'GPOS'
 *     (Feature 'kern', Paare und Klassenpaare, XAdvance der ersten Glyphe)
 *     oder, ohne GPOS-Kerning, aus 'kern' (Format 0), dazu 'CFF2' (variable
 *     OpenType-Schriften, siehe Variationen). Nicht unterstützt: Hinting wird
 *     ignoriert, ebenso die seac-Form von endchar (Akzent fehlt) und andere
 *     GPOS-Positionierungen.
 *   - Die Datei gilt als nicht vertrauenswürdig: Jeder Lesezugriff wird
 *     geprüft; kaputte Schriften geben Fehler oder leere Glyphen, nie einen
 *     Zugriff außerhalb der Daten.
 *   - Pixel: x nach rechts, y nach unten, Ursprung auf der Grundlinie am Stift.
 *     scale rechnet Schrifteinheiten in Pixel um (scale_for_pixel_height).
 *   - Rastern mit Kantenglättung: exakte Flächenabdeckung je Pixel (0–255),
 *     Kurven werden mit höchstens 0,025 Pixel Abweichung zerlegt; Nonzero-
 *     Füllung über die Summe der Umlaufrichtungen.
 *   - Kein libm, keine globalen Zustände; Schriften sind nach load() nur
 *     lesend und dürfen von mehreren Threads gleichzeitig benutzt werden.
 *
 * shape() (neu, hinten an der Tabelle; vorher struct_size prüfen) macht aus
 * Zeichen Glyphen und wendet die Ersetzungen aus 'GSUB' an: einfache,
 * mehrfache, alternative (die erste), Ligaturen und Kontext-Regeln (auch
 * verkettet, alle drei Formate, Extension-Lookups); Lookup-Flags mit den
 * Glyphenklassen aus 'GDEF' (Basis, Ligatur, Mark, Mark-Klassen und
 * Mark-Filter). Standard-Features: ccmp, locl, rlig, rclt, calt, clig, liga
 * im Sprachsystem 'latn' (sonst DFLT, sonst das erste).
 * Vorher wird normalisiert wie bei HarfBuzz: Einzelne Zeichen bleiben, wenn
 * die Schrift sie hat, sonst werden sie kanonisch zerlegt (soweit die Schrift
 * die Teile hat); Basis + Marks werden ganz zerlegt, die Marks nach
 * Kombinationsklasse geordnet (mit den Umstellungen von HarfBuzz für
 * Hebräisch, Arabisch, Telugu, Thai und Tibetisch) und wieder zusammengesetzt,
 * wo die Schrift die fertige Glyphe hat (z. B. e + U+0301 → é). Unsichtbare
 * Zeichen (Default_Ignorable_Code_Point: Variationsselektoren, ZWJ, ZWNJ,
 * weiches Trennzeichen …) fallen nach GSUB weg, wenn GSUB sie nicht ersetzt
 * hat (wie HarfBuzz mit REMOVE_DEFAULT_IGNORABLES).
 * Verbindungsschriften (script 'arab', 'syrc', 'nko ', 'mong', 'phag', 'mand',
 * 'mani', 'phlp', 'adlm', 'rohg', 'sogd', 'chrs'): Die Formen (isol, fina,
 * fin2, fin3, medi, med2, init) kommen aus der Verbindungsart (Joining_Type)
 * wie bei HarfBuzz – Vokalzeichen sind durchsichtig, ZWJ und Tatweel
 * verbinden, ZWNJ trennt – und jedes Form-Feature wirkt nur auf Glyphen
 * dieser Form; Marks, die den Buchstaben verändern (MCM wie Hamza U+0654),
 * kommen wie bei HarfBuzz an den Anfang ihrer Mark-Folge. Reihenfolge der
 * Features dann: ccmp/locl, die Formen einzeln, rlig, rclt/calt, dann der
 * Rest (clig, liga, mset). Hat eine Schrift für 'arab' keine der Formen
 * init/medi/fina/isol, kommen wie bei HarfBuzz Ersatzformen aus den
 * Präsentationsformen der cmap (U+FB50–U+FEFF) samt Lam-Alef, üblichen
 * Zwei-Buchstaben-Ligaturen und Shadda + Vokalzeichen. Die Formen-Features
 * gelten immer, auch wenn desc.features eine eigene Liste nennt. Ausgabe
 * bleibt in logischer Reihenfolge; Bidi und Spiegelung (Klammern) macht der
 * Aufrufer.
 * Indische Schriften (script 'deva', 'beng', 'guru', 'gujr', 'orya', 'taml',
 * 'telu', 'knda', 'mlym' oder die '2'-Tags): wie der Indic-Shaper von
 * HarfBuzz – Silben nach Kategorie (Indic_Syllabic_Category und
 * Indic_Positional_Category aus ICU), Basis-Konsonant, Reph, linke Matras,
 * Halb- und untere Formen (Masken für rphf, pref, blwf, abvf, half, pstf,
 * init), Features in Stufen (nukt … cjct einzeln, dann init, pres, abvs,
 * blws, psts, haln und der Rest), Dotted Circle (U+25CC, wenn die Schrift
 * ihn hat) für gebrochene Silben und für Vokalfolgen, die wie ein anderer
 * Vokal aussehen. Das neue Schema ('dev2' …) hat Vorrang, sonst gilt das
 * alte ('deva' …) mit seinen Abweichungen.
 * Khmer (script 'khmr'): wie der Khmer-Shaper von HarfBuzz – Silben,
 * Coeng + Ro wandert vor die Basis (pref, danach cfar), linke Vokalzeichen an
 * den Anfang, geteilte Vokalzeichen (U+17BE … U+17C5) werden zerlegt, Masken
 * für blwf, abvf, pstf, Dotted Circle für gebrochene Silben; Stufen: locl,
 * ccmp und die Grund-Features je Silbe, dann pres, abvs, blws, psts und der
 * Rest (clig statt liga).
 * Myanmar (script 'mymr', Schrift mit 'mym2'): wie der Myanmar-Shaper von
 * HarfBuzz – Silben, Kinzi (Ra + Asat + Virama) hinter die Basis, Medial Ra
 * und linke Vokalzeichen davor, Positionen der Vokale und Medials, Dotted
 * Circle für gebrochene Silben; Stufen: locl und ccmp je Silbe, rphf, pref,
 * blwf, pstf einzeln je Silbe, dann pres, abvs, blws, psts und der Rest.
 * Schriften nur mit 'mymr' laufen wie bei HarfBuzz ohne eigenen Shaper.
 * Eingefügte Dotted Circles haben bis zur ersten Ersetzung keine
 * Glyphenklasse (wie HarfBuzz).
 * Übrige südostasiatische und weitere Schriften (Balinesisch, Javanisch,
 * Sundanesisch, Tibetisch, Mongolisch, N'Ko, Adlam, Chakma, Sharada, Tai Tham
 * und die anderen Schriften, die HarfBuzz mit der Universal Shaping Engine
 * formt): wie USE von HarfBuzz – Kategorien aus Indic_Syllabic_Category,
 * Indic_Positional_Category, Joining_Type und Unicode-Daten (ICU), Silben,
 * Stufen locl … akhn, rphf (Repha), pref (wie ein linkes Vokalzeichen),
 * rkrf … cjct je Silbe, Umordnung, Formen (isol, init, medi, fina nach
 * Silben bzw. wie Arabisch bei verbindenden Schriften), dann abvs … psts
 * und der Rest; Dotted Circle für gebrochene Silben. Führt die Schrift die
 * Schrift nur unter 'DFLT' oder 'latn', gilt wie bei HarfBuzz kein Shaper.
 * Microsofts Zusatzliste für Kategorien, die sich nicht aus Unicode ableiten
 * lassen, fehlt: Marks ohne syllabische Kategorie gelten als
 * Konsonanten-Modifikatoren, Buchstaben ohne Kategorie als Sonstiges; die
 * Vokal-Einschränkungen (Dotted Circle zwischen Vokalfolgen) gibt es nur für
 * die neun indischen Schriften.
 * Richtungs-Features wie HarfBuzz: ltra und ltrm bei LTR, rtla bei RTL.
 * Unsichtbare Zeichen beim Abgleich wie HarfBuzz: Kontext überspringt ZWJ
 * immer, ZWNJ und die Eingabe je nach Feature (Shaper-Features behandeln
 * Joiner selbst); andere unsichtbare Zeichen werden übersprungen, wenn sie
 * nicht selbst passen; CGJ nur, wo er keine Umordnung von Marks verhindert.
 * Nicht unterstützt: Rückwärts-Verkettung (Typ 8, nur in Nastaliq-Schriften
 * üblich), 'morx'. Ohne Glyphenklassen
 * in GDEF gelten wie bei HarfBuzz Zeichen der Kategorie Mn als Marks.
 * clusters[k] ist der Index des Zeichens, aus dem Glyphe k entstand; wie bei
 * HarfBuzz (Standard-Stufe) gehören Marks, Hauttöne, Regionalindikator-Paare,
 * ZWJ + Piktogramm und Tags zum Cluster des Zeichens davor, und Ligaturen
 * sowie Umordnungen legen Cluster zusammen (das kleinste gilt, die Folge
 * bleibt monoton); der Cluster eines entfernten unsichtbaren Zeichens geht
 * an den Nachbarn in Schreibrichtung. Positionen kommen weiter aus glyph_info() und kerning().
 *
 * Variationen (neu, hinten an der Tabelle): axes() nennt die Achsen aus
 * 'fvar' (z. B. 'wght' 100–900), set_variation() wählt Werte in Nutzer-
 * Einheiten; fehlende Achsen bleiben auf dem Standard, Werte werden auf den
 * Bereich begrenzt, 'avar' wird angewandt. Wirkt auf CFF2-Umrisse (blend),
 * TrueType-Umrisse ('gvar' mit Punktlisten, Interpolation der übrigen Punkte,
 * Versatz zusammengesetzter Teile) und Breiten ('HVAR', sonst die
 * Phantompunkte aus 'gvar'). Bei variierten TrueType-Glyphen kommen die
 * Grenzen in glyph_info() aus den Kontrollpunkten. Ohne 'fvar' liefert
 * set_variation NHAL_ERR_UNSUPPORTED. set_variation ändert die Schrift und
 * darf nicht gleichzeitig mit anderen Aufrufen auf derselben Schrift laufen.
 * Zusammengesetzte Glyphen mit Punkt-Anbindung (statt Versatz) werden richtig
 * zusammengesetzt.
 *
 * bake() packt Zeichen in einen RGBA-Atlas (weiß, Alpha = Abdeckung) und
 * füllt nhal_gfx2d_glyph – passend für gfx2d.batch font_create() und damit
 * auch für ui.basic set_font().
 */
#ifndef NHAL_FEATURES_TEXT_TRUETYPE_H
#define NHAL_FEATURES_TEXT_TRUETYPE_H

#include "nhal/features/gfx2d/batch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_ttf_font nhal_ttf_font;

typedef struct nhal_ttf_metrics {
    float ascent;   /* über der Grundlinie, Pixel (positiv) */
    float descent;  /* unter der Grundlinie, Pixel (negativ) */
    float line_gap; /* zusätzlicher Zeilenabstand */
} nhal_ttf_metrics;

typedef struct nhal_ttf_glyph_info {
    float advance;      /* Vorschub in Pixeln */
    float left_bearing; /* Abstand Stift → Umriss in Pixeln */
    int32_t x0, y0;     /* Pixelrechteck des Umrisses relativ zum Stift */
    int32_t x1, y1;     /* (exklusiv); leer bei x1 == x0, z. B. Leerzeichen */
} nhal_ttf_glyph_info;

typedef struct nhal_ttf_bake_desc {
    float pixel_height;            /* ascent − descent in Pixeln */
    const uint32_t* codepoints;    /* NULL = ASCII 32–126, Latin-1 160–255 und € */
    uint32_t codepoint_count;
    uint8_t* atlas_rgba;           /* atlas_width × atlas_height × 4 Bytes */
    uint32_t atlas_width, atlas_height;
    nhal_gfx2d_glyph* glyphs;      /* Platz für glyph_capacity Einträge */
    uint32_t glyph_capacity;
} nhal_ttf_bake_desc;

typedef struct nhal_ttf_bake_result {
    uint32_t glyph_count; /* belegte Einträge; Zeichen ohne Glyphe fehlen */
    uint32_t line_height; /* für nhal_gfx2d_font_desc */
    uint32_t used_height; /* belegte Zeilen im Atlas */
} nhal_ttf_bake_result;

#define NHAL_TTF_TAG(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | ((uint32_t)(uint8_t)(c) << 8) | (uint32_t)(uint8_t)(d))

typedef struct nhal_ttf_shape_desc {
    uint32_t struct_size;
    uint32_t script;          /* NHAL_TTF_TAG('l','a','t','n'); 0 = 'latn'; 'arab', 'deva' usw. wählen den Shaper */
    uint32_t language;        /* 0 = Standard-Sprachsystem der Schrift */
    const uint32_t* features; /* NULL = Standard (siehe oben); sonst genau diese */
    uint32_t feature_count;
} nhal_ttf_shape_desc;

typedef struct nhal_ttf_axis {
    uint32_t tag; /* NHAL_TTF_TAG('w','g','h','t') */
    float min, def, max;
} nhal_ttf_axis;

typedef struct nhal_ttf_variation {
    uint32_t tag;
    float value; /* Nutzer-Einheiten wie in axes() */
} nhal_ttf_variation;

typedef struct nhal_text_truetype_v1 {
    uint32_t struct_size;
    nhal_status (*load)(const void* data, size_t size, nhal_ttf_font** out);
    void (*destroy)(nhal_ttf_font* font);

    /* scale, bei dem ascent − descent genau pixel_height Pixel hoch ist. */
    float (*scale_for_pixel_height)(const nhal_ttf_font* font, float pixel_height);
    void (*metrics)(const nhal_ttf_font* font, float scale, nhal_ttf_metrics* out);
    /* 0 = Zeichen fehlt (Glyphe .notdef). */
    uint32_t (*glyph_index)(const nhal_ttf_font* font, uint32_t codepoint);
    nhal_status (*glyph_info)(const nhal_ttf_font* font, uint32_t glyph, float scale, nhal_ttf_glyph_info* out);
    /* Korrektur zwischen zwei Glyphen in Pixeln (meist ≤ 0); 0 ohne Eintrag. */
    float (*kerning)(const nhal_ttf_font* font, uint32_t left, uint32_t right, float scale);
    /* Abdeckung 0–255 nach dst; dst[0] ist Pixel (x0, y0) aus glyph_info.
     * width/height dürfen kleiner sein (wird abgeschnitten); stride in Bytes. */
    nhal_status (*rasterize)(const nhal_ttf_font* font, uint32_t glyph, float scale, uint8_t* dst, uint32_t width,
                             uint32_t height, uint32_t stride);
    /* Atlas packen; NHAL_ERR_OUT_OF_MEMORY, wenn Atlas oder glyphs nicht reichen. */
    nhal_status (*bake)(const nhal_ttf_font* font, const nhal_ttf_bake_desc* desc, nhal_ttf_bake_result* out);

    /* Shaping (neu): count Zeichen → *glyph_count Glyphen (höchstens capacity;
     * capacity ≥ count). desc und clusters dürfen NULL sein; codepoints darf
     * sich nicht mit glyphs oder clusters überschneiden.
     * NHAL_ERR_OUT_OF_MEMORY, wenn Zerlegungen oder Mehrfach-Ersetzungen nicht
     * hineinpassen. */
    nhal_status (*shape)(const nhal_ttf_font* font, const uint32_t* codepoints, uint32_t count,
                         const nhal_ttf_shape_desc* desc, uint32_t* glyphs, uint32_t* clusters, uint32_t capacity,
                         uint32_t* glyph_count);

    /* Variationen (neu): Zahl der Achsen; schreibt höchstens capacity nach out (darf NULL sein). */
    uint32_t (*axes)(const nhal_ttf_font* font, nhal_ttf_axis* out, uint32_t capacity);
    /* count 0 = zurück zum Standard. Unbekannte Tags werden ignoriert. */
    nhal_status (*set_variation)(nhal_ttf_font* font, const nhal_ttf_variation* values, uint32_t count);
} nhal_text_truetype_v1;

static inline const nhal_text_truetype_v1* nhal_get_text_truetype_v1(const nhal_context* ctx) {
    return (const nhal_text_truetype_v1*)nhal_get(ctx, NHAL_FEATURE_TEXT_TRUETYPE, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_TEXT_TRUETYPE_H */
