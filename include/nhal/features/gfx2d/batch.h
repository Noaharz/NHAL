/*
 * gfx2d.batch, Version 1: 2D-Zeichnen auf gfx.device – Sprites, Rechtecke,
 * Tilemaps, Text und freie Dreiecke (Gerät für Immediate-Mode-UIs).
 *
 * Plattformunabhängig: nutzt nur gfx.device (Version 2) und bringt seine
 * Shader selbst mit (MSL und WGSL). Läuft überall, wo gfx.device läuft.
 *
 * Koordinaten: Pixel, Ursprung oben links, y nach unten. Die Bildgröße kommt
 * mit begin(). Farben: 0xAABBGGRR (Byte 0 = Rot), mit der Textur multipliziert;
 * Mischen mit normalem Alpha (nicht vormultipliziert).
 *
 * Ablauf pro Frame:
 *   begin(b, width, height)
 *   sprite/rect/tilemap/text/triangles …   // sammelt nur auf der CPU
 *   end(b, pass)                            // lädt hoch und zeichnet in den Pass
 * Der Pass hat genau ein Farbziel im Format und mit der sample_count aus
 * create(), ohne Tiefe. end() schreibt die Daten sofort mit buffer_write;
 * die Befehlsliste mit diesem Pass muss vor dem nächsten end() desselben
 * Batches abgeschickt werden. Für mehrere Passes pro Frame mehrere Batches.
 *
 * Reihenfolge: Was zuerst aufgerufen wird, liegt unten. Ein Wechsel von Textur
 * oder Clip-Rechteck beginnt einen neuen Draw; gleiche Textur hintereinander
 * wird zusammengefasst.
 *
 * Text: font_builtin() liefert eine eingebaute 5×8-Bitmap-Schrift (ASCII,
 * deutsche Umlaute, ß, °, €), die mit ganzzahligem scale scharf bleibt.
 * Eigene Bitmap-Schriften über font_create() mit Glyphen-Tabelle. Text ist
 * UTF-8; fehlende Zeichen werden als '?' gezeichnet. TrueType-Schriften:
 * text.truetype bake() liefert Atlas und Glyphen für font_create().
 *
 * UI-Gerät: triangles() nimmt Vertices und Indizes, wie sie Immediate-Mode-
 * UIs (z. B. Dear ImGui) liefern, mit Textur und Clip-Rechteck je Aufruf.
 *
 * Kapazität: max_vertices/max_indices aus create(). Was nicht mehr passt,
 * wird verworfen; end() meldet das mit NHAL_ERR_OUT_OF_MEMORY und zeichnet den Rest.
 */
#ifndef NHAL_FEATURES_GFX2D_BATCH_H
#define NHAL_FEATURES_GFX2D_BATCH_H

#include "nhal/features/gfx/device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_gfx2d_batch nhal_gfx2d_batch;
typedef struct nhal_gfx2d_font nhal_gfx2d_font;

#define NHAL_GFX2D_WHITE 0xFFFFFFFFu

typedef struct nhal_gfx2d_vertex {
    float x, y;     /* Pixel */
    float u, v;     /* 0..1 */
    uint32_t color; /* 0xAABBGGRR */
} nhal_gfx2d_vertex;

typedef struct nhal_gfx2d_rect {
    float x, y, w, h;
} nhal_gfx2d_rect;

typedef struct nhal_gfx2d_desc {
    nhal_gfx_format color_format; /* Format des Farbziels */
    uint32_t sample_count;        /* 0/1 oder 4 */
    nhal_gfx_filter filter;       /* NEAREST für Pixel-Grafik */
    uint32_t max_vertices;        /* 0 = 65536 */
    uint32_t max_indices;         /* 0 = 98304 */
} nhal_gfx2d_desc;

typedef struct nhal_gfx2d_sprite {
    float x, y, w, h;          /* Zielrechteck (vor der Drehung) */
    nhal_gfx2d_rect uv;        /* Ausschnitt der Textur in 0..1; w = h = 0: ganze Textur */
    float rotation;            /* Bogenmaß, im Uhrzeigersinn */
    float origin_x, origin_y;  /* Drehpunkt relativ zum Rechteck, 0..1 (0,5 = Mitte) */
    uint32_t color;            /* 0 = weiß */
} nhal_gfx2d_sprite;

typedef struct nhal_gfx2d_tilemap {
    nhal_gfx_texture* atlas;
    uint32_t atlas_columns, atlas_rows; /* Kacheln im Atlas */
    const uint16_t* tiles;              /* map_width × map_height, zeilenweise; 0xFFFF = leer */
    uint32_t map_width, map_height;
    float x, y;                         /* linke obere Ecke der Karte in Pixeln */
    float tile_width, tile_height;      /* Größe einer Kachel auf dem Bild */
    uint32_t color;                     /* 0 = weiß */
} nhal_gfx2d_tilemap;

typedef struct nhal_gfx2d_glyph {
    uint32_t codepoint;
    uint16_t x, y, w, h;        /* Ausschnitt im Atlas, Pixel */
    int16_t offset_x, offset_y; /* Versatz vom Stift zur linken oberen Ecke */
    uint16_t advance;           /* Vorschub in Pixeln */
} nhal_gfx2d_glyph;

typedef struct nhal_gfx2d_font_desc {
    nhal_gfx_texture* atlas; /* Usage SAMPLED, z. B. weiße Glyphen mit Alpha */
    uint32_t atlas_width, atlas_height;
    const nhal_gfx2d_glyph* glyphs; /* wird kopiert */
    uint32_t glyph_count;
    uint32_t line_height;
} nhal_gfx2d_font_desc;

typedef struct nhal_gfx2d_batch_v1 {
    uint32_t struct_size;
    /* device: die Tabelle aus nhal_get_gfx_device_v2; muss ready() sein. */
    nhal_status (*create)(const nhal_gfx_device_v2* device, const nhal_gfx2d_desc* desc, nhal_gfx2d_batch** out);
    void (*destroy)(nhal_gfx2d_batch* batch);

    void (*begin)(nhal_gfx2d_batch* batch, uint32_t width, uint32_t height);
    nhal_status (*end)(nhal_gfx2d_batch* batch, nhal_gfx_pass* pass);

    /* Clip-Rechteck für alle folgenden Aufrufe (Pixel); NULL = ganzes Bild. */
    void (*set_clip)(nhal_gfx2d_batch* batch, const nhal_gfx2d_rect* clip);
    void (*rect)(nhal_gfx2d_batch* batch, float x, float y, float w, float h, uint32_t color);
    /* texture NULL = weiß (wie rect). */
    void (*sprite)(nhal_gfx2d_batch* batch, nhal_gfx_texture* texture, const nhal_gfx2d_sprite* sprite);
    /* Zeichnet nur Kacheln, die im Bild bzw. im Clip-Rechteck liegen. */
    void (*tilemap)(nhal_gfx2d_batch* batch, const nhal_gfx2d_tilemap* map);
    void (*triangles)(nhal_gfx2d_batch* batch, nhal_gfx_texture* texture, const nhal_gfx2d_vertex* vertices,
                      uint32_t vertex_count, const uint32_t* indices, uint32_t index_count);

    const nhal_gfx2d_font* (*font_builtin)(nhal_gfx2d_batch* batch);
    nhal_status (*font_create)(nhal_gfx2d_batch* batch, const nhal_gfx2d_font_desc* desc, nhal_gfx2d_font** out);
    void (*font_destroy)(nhal_gfx2d_batch* batch, nhal_gfx2d_font* font);
    /* Zeichnet UTF-8-Text ab (x, y) = linke obere Ecke; '\n' beginnt eine neue Zeile.
     * Liefert die Breite der längsten Zeile in Pixeln. */
    float (*text)(nhal_gfx2d_batch* batch, const nhal_gfx2d_font* font, float x, float y, float scale,
                  uint32_t color, const char* utf8);
    /* Misst wie text(), ohne zu zeichnen; height bekommt die Höhe (darf NULL sein). */
    float (*measure)(nhal_gfx2d_batch* batch, const nhal_gfx2d_font* font, float scale, const char* utf8,
                     float* height);
} nhal_gfx2d_batch_v1;

static inline const nhal_gfx2d_batch_v1* nhal_get_gfx2d_batch_v1(const nhal_context* ctx) {
    return (const nhal_gfx2d_batch_v1*)nhal_get(ctx, NHAL_FEATURE_GFX2D_BATCH, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX2D_BATCH_H */
