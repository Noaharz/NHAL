/*
 * gfx2d.batch – plattformunabhängig auf der öffentlichen Tabelle von
 * gfx.device (Version 2). Sammelt Vertices und Indizes auf der CPU, lädt sie
 * in end() mit buffer_write hoch und zeichnet je Textur und Clip-Rechteck einen
 * indexierten Draw. Bildschirmabbildung über Push-Konstanten.
 */
#include "nhal/features/gfx2d/batch.h"
#include "common/gfx2d/font5x8.h"
#include "nhal/nhal_backend.h"

#include <math.h>
#include <string.h>

#define MAX_DRAWS 4096u
#define FONT_COLS 16u
#define CELL 8u

static const nhal_allocator* g_alloc;

/* ── Shader ────────────────────────────────────────────────────────────── */

static const char* k_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct C { float2 scale; float2 offset; };\n"
    "struct VIn { float2 pos [[attribute(0)]]; float2 uv [[attribute(1)]]; float4 color [[attribute(2)]]; };\n"
    "struct VOut { float4 pos [[position]]; float2 uv; float4 color; };\n"
    "vertex VOut v2d(VIn in [[stage_in]], constant C& c [[buffer(30)]]) {\n"
    "    VOut o; o.pos = float4(in.pos * c.scale + c.offset, 0.0, 1.0); o.uv = in.uv; o.color = in.color; return o;\n"
    "}\n"
    "fragment float4 f2d(VOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler s [[sampler(1)]]) {\n"
    "    return tex.sample(s, in.uv) * in.color;\n"
    "}\n";

static const char* k_wgsl =
    "struct C { scale: vec2<f32>, offset: vec2<f32> };\n"
    "@group(3) @binding(0) var<uniform> c: C;\n"
    "@group(0) @binding(0) var tex: texture_2d<f32>;\n"
    "@group(0) @binding(1) var smp: sampler;\n"
    "struct VOut { @builtin(position) pos: vec4<f32>, @location(0) uv: vec2<f32>, @location(1) color: vec4<f32> };\n"
    "@vertex fn v2d(@location(0) pos: vec2<f32>, @location(1) uv: vec2<f32>, @location(2) color: vec4<f32>) -> VOut {\n"
    "    var o: VOut; o.pos = vec4<f32>(pos * c.scale + c.offset, 0.0, 1.0); o.uv = uv; o.color = color; return o;\n"
    "}\n"
    "@fragment fn f2d(v: VOut) -> @location(0) vec4<f32> { return textureSample(tex, smp, v.uv) * v.color; }\n";

static const char* k_hlsl =
    "cbuffer C : register(b0, space3) { float2 scale; float2 offset; };\n"
    "Texture2D tex : register(t0);\n"
    "SamplerState smp : register(s1);\n"
    "struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 color : TEXCOORD1; };\n"
    "VOut v2d(float2 pos : TEXCOORD0, float2 uv : TEXCOORD1, float4 color : TEXCOORD2) {\n"
    "    VOut o; o.pos = float4(pos * scale + offset, 0.0, 1.0); o.uv = uv; o.color = color; return o;\n"
    "}\n"
    "float4 f2d(VOut v) : SV_Target { return tex.Sample(smp, v.uv) * v.color; }\n";

static const char* k_glsl =
    "layout(push_constant) uniform C { vec2 scale; vec2 offset; } c;\n"
    "#ifdef NHAL_ENTRY_v2d\n"
    "layout(location = 0) in vec2 pos;\n"
    "layout(location = 1) in vec2 uv;\n"
    "layout(location = 2) in vec4 color;\n"
    "layout(location = 0) out vec2 v_uv;\n"
    "layout(location = 1) out vec4 v_color;\n"
    "void v2d() { gl_Position = vec4(pos * c.scale + c.offset, 0.0, 1.0); v_uv = uv; v_color = color; }\n"
    "#endif\n"
    "#ifdef NHAL_ENTRY_f2d\n"
    "layout(location = 0) in vec2 v_uv;\n"
    "layout(location = 1) in vec4 v_color;\n"
    "layout(set = 0, binding = 0) uniform texture2D tex;\n"
    "layout(set = 0, binding = 1) uniform sampler smp;\n"
    "layout(location = 0) out vec4 o;\n"
    "void f2d() { o = texture(sampler2D(tex, smp), v_uv) * v_color; }\n"
    "#endif\n";

/* ── Strukturen ────────────────────────────────────────────────────────── */

typedef struct draw {
    nhal_gfx_texture* texture;
    uint32_t first, count;
    uint32_t clip[4]; /* x, y, w, h in Pixeln */
} draw;

struct nhal_gfx2d_font {
    nhal_gfx_texture* atlas;
    float atlas_w, atlas_h;
    nhal_gfx2d_glyph* glyphs; /* nach codepoint sortiert */
    uint32_t count;
    uint32_t line_height;
    size_t bytes;
};

struct nhal_gfx2d_batch {
    const nhal_gfx_device_v2* G;
    nhal_gfx2d_desc desc;
    nhal_gfx_shader* shader;
    nhal_gfx_pipeline* pipeline;
    nhal_gfx_sampler* sampler;
    nhal_gfx_texture* white;
    nhal_gfx_texture* font_texture;
    nhal_gfx2d_font builtin;
    nhal_gfx2d_glyph builtin_glyphs[NHAL_FONT5X8_COUNT];
    nhal_gfx_buffer *vbuf, *ibuf;
    nhal_gfx2d_vertex* vertices;
    uint32_t* indices;
    draw* draws;
    uint32_t nv, ni, nd;
    uint32_t width, height;
    uint32_t clip[4];
    bool overflow;
};

/* ── Hilfen ────────────────────────────────────────────────────────────── */

static void* zalloc(size_t size) {
    void* p = g_alloc->alloc(g_alloc->user, size, 16);
    if (p) memset(p, 0, size);
    return p;
}

static void zfree(void* p, size_t size) {
    if (p) g_alloc->free(g_alloc->user, p, size);
}

static void full_clip(nhal_gfx2d_batch* b) {
    b->clip[0] = b->clip[1] = 0;
    b->clip[2] = b->width;
    b->clip[3] = b->height;
}

/* Platz für n Vertices und m Indizes mit Textur t; liefert den ersten Vertex-Index oder UINT32_MAX. */
static uint32_t reserve(nhal_gfx2d_batch* b, nhal_gfx_texture* t, uint32_t n, uint32_t m) {
    if (!t) t = b->white;
    if (b->nv + n > b->desc.max_vertices || b->ni + m > b->desc.max_indices) {
        b->overflow = true;
        return UINT32_MAX;
    }
    draw* last = b->nd ? &b->draws[b->nd - 1] : NULL;
    if (!last || last->texture != t || memcmp(last->clip, b->clip, sizeof b->clip) != 0) {
        if (b->nd == MAX_DRAWS) {
            b->overflow = true;
            return UINT32_MAX;
        }
        last = &b->draws[b->nd++];
        last->texture = t;
        last->first = b->ni;
        last->count = 0;
        memcpy(last->clip, b->clip, sizeof b->clip);
    }
    last->count += m;
    const uint32_t base = b->nv;
    b->nv += n;
    return base;
}

static void quad(nhal_gfx2d_batch* b, nhal_gfx_texture* t, const float xy[8], float u0, float v0, float u1, float v1,
                 uint32_t color) {
    if (!b->clip[2] || !b->clip[3]) return;
    const uint32_t base = reserve(b, t, 4, 6);
    if (base == UINT32_MAX) return;
    nhal_gfx2d_vertex* v = &b->vertices[base];
    v[0] = (nhal_gfx2d_vertex){ xy[0], xy[1], u0, v0, color };
    v[1] = (nhal_gfx2d_vertex){ xy[2], xy[3], u1, v0, color };
    v[2] = (nhal_gfx2d_vertex){ xy[4], xy[5], u1, v1, color };
    v[3] = (nhal_gfx2d_vertex){ xy[6], xy[7], u0, v1, color };
    uint32_t* i = &b->indices[b->ni];
    i[0] = base;
    i[1] = base + 1u;
    i[2] = base + 2u;
    i[3] = base;
    i[4] = base + 2u;
    i[5] = base + 3u;
    b->ni += 6;
}

static void axis_quad(nhal_gfx2d_batch* b, nhal_gfx_texture* t, float x, float y, float w, float h, float u0, float v0,
                      float u1, float v1, uint32_t color) {
    const float xy[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
    quad(b, t, xy, u0, v0, u1, v1, color);
}

/* UTF-8 dekodieren; ungültige Bytes werden zu U+FFFD. */
static uint32_t next_cp(const char** s) {
    const unsigned char* p = (const unsigned char*)*s;
    uint32_t cp = p[0];
    int n = 0;
    if (cp < 0x80) {
        n = 1;
    } else if ((cp & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
        cp = (cp & 0x1F) << 6 | (p[1] & 0x3F);
        n = 2;
    } else if ((cp & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        cp = (cp & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F);
        n = 3;
    } else if ((cp & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        cp = (cp & 0x07) << 18 | (uint32_t)(p[1] & 0x3F) << 12 | (uint32_t)(p[2] & 0x3F) << 6 | (p[3] & 0x3F);
        n = 4;
    } else {
        cp = 0xFFFD;
        n = 1;
    }
    *s += n;
    return cp;
}

static const nhal_gfx2d_glyph* find_glyph(const nhal_gfx2d_font* f, uint32_t cp) {
    uint32_t lo = 0, hi = f->count;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        if (f->glyphs[mid].codepoint < cp) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo < f->count && f->glyphs[lo].codepoint == cp ? &f->glyphs[lo] : NULL;
}

static void sort_glyphs(nhal_gfx2d_glyph* g, uint32_t n) {
    for (uint32_t i = 1; i < n; ++i) {
        const nhal_gfx2d_glyph x = g[i];
        uint32_t j = i;
        for (; j > 0 && g[j - 1].codepoint > x.codepoint; --j) g[j] = g[j - 1];
        g[j] = x;
    }
}

/* ── Anlegen ───────────────────────────────────────────────────────────── */

static nhal_status make_builtin_font(nhal_gfx2d_batch* b) {
    const nhal_gfx_device_v2* G = b->G;
    const uint32_t rows = (uint32_t)((NHAL_FONT5X8_COUNT + FONT_COLS - 1u) / FONT_COLS);
    const uint32_t w = FONT_COLS * CELL, h = rows * CELL;
    const size_t bytes = (size_t)w * h * 4u;
    uint8_t* px = (uint8_t*)zalloc(bytes);
    if (!px) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Schrift");
    for (uint32_t i = 0; i < NHAL_FONT5X8_COUNT; ++i) {
        const uint32_t cx = (i % FONT_COLS) * CELL, cy = (i / FONT_COLS) * CELL;
        for (uint32_t r = 0; r < 8; ++r) {
            for (uint32_t c = 0; c < 5; ++c) {
                uint8_t* p = &px[((cy + r) * w + cx + c) * 4u];
                p[0] = p[1] = p[2] = 255;
                p[3] = nhal_font5x8[i].rows[r][c] == '#' ? 255 : 0;
            }
        }
        b->builtin_glyphs[i] = (nhal_gfx2d_glyph){ nhal_font5x8[i].codepoint, (uint16_t)cx, (uint16_t)cy, 5, 8, 0, 0, 6 };
    }
    const nhal_gfx_texture_desc td = { w, h, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST, 1, 1, 1, NHAL_GFX_DIM_2D };
    nhal_status s = G->texture_create(&td, &b->font_texture);
    if (!s.code) s = G->texture_write(b->font_texture, px, w * 4u);
    zfree(px, bytes);
    if (s.code) return s;
    sort_glyphs(b->builtin_glyphs, (uint32_t)NHAL_FONT5X8_COUNT);
    b->builtin = (nhal_gfx2d_font){ b->font_texture, (float)w, (float)h, b->builtin_glyphs,
                                    (uint32_t)NHAL_FONT5X8_COUNT, 9, 0 };
    return nhal_status_ok();
}

static void batch_destroy(nhal_gfx2d_batch* b) {
    if (!b) return;
    const nhal_gfx_device_v2* G = b->G;
    G->pipeline_destroy(b->pipeline);
    G->shader_destroy(b->shader);
    G->sampler_destroy(b->sampler);
    G->texture_destroy(b->white);
    G->texture_destroy(b->font_texture);
    G->buffer_destroy(b->vbuf);
    G->buffer_destroy(b->ibuf);
    zfree(b->vertices, (size_t)b->desc.max_vertices * sizeof(nhal_gfx2d_vertex));
    zfree(b->indices, (size_t)b->desc.max_indices * sizeof(uint32_t));
    zfree(b->draws, MAX_DRAWS * sizeof(draw));
    zfree(b, sizeof *b);
}

static nhal_status batch_create(const nhal_gfx_device_v2* G, const nhal_gfx2d_desc* d, nhal_gfx2d_batch** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!G || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gerät oder Beschreibung fehlt");
    nhal_status s = G->ready();
    if (s.code) return s;
    nhal_gfx2d_batch* b = (nhal_gfx2d_batch*)zalloc(sizeof *b);
    if (!b) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Batch");
    b->G = G;
    b->desc = *d;
    if (!b->desc.max_vertices) b->desc.max_vertices = 65536u;
    if (!b->desc.max_indices) b->desc.max_indices = 98304u;
    b->vertices = (nhal_gfx2d_vertex*)zalloc((size_t)b->desc.max_vertices * sizeof(nhal_gfx2d_vertex));
    b->indices = (uint32_t*)zalloc((size_t)b->desc.max_indices * sizeof(uint32_t));
    b->draws = (draw*)zalloc(MAX_DRAWS * sizeof(draw));
    if (!b->vertices || !b->indices || !b->draws) {
        batch_destroy(b);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Batch-Puffer");
    }

    const nhal_gfx_shader_desc sd = { k_msl, k_wgsl, k_hlsl, NULL, 0, k_glsl };
    const nhal_gfx_vertex_buffer_layout vl = {
        sizeof(nhal_gfx2d_vertex), false, 3,
        { { NHAL_GFX_VERTEX_FLOAT32X2, 0, 0 }, { NHAL_GFX_VERTEX_FLOAT32X2, 8, 1 }, { NHAL_GFX_VERTEX_UNORM8X4, 16, 2 } },
    };
    const nhal_gfx_binding_desc bind[2] = {
        { 0, NHAL_GFX_BIND_SAMPLED_TEXTURE, NHAL_GFX_STAGE_FRAGMENT, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D },
        { 1, NHAL_GFX_BIND_SAMPLER, NHAL_GFX_STAGE_FRAGMENT, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
    };
    nhal_gfx_render_pipeline_desc pd;
    memset(&pd, 0, sizeof pd);
    pd.vertex_entry = "v2d";
    pd.fragment_entry = "f2d";
    pd.vertex_buffer_count = 1;
    pd.vertex_buffers = &vl;
    pd.binding_count = 2;
    pd.bindings = bind;
    pd.constants_size = 16;
    pd.color_count = 1;
    pd.colors[0] = (nhal_gfx_color_target){ d->color_format, NHAL_GFX_BLEND_ALPHA, 0 };
    pd.sample_count = d->sample_count;
    const nhal_gfx_sampler_desc smp = { d->filter, NHAL_GFX_ADDRESS_CLAMP, NHAL_GFX_MIP_NONE, false, NHAL_GFX_COMPARE_LESS, 0 };
    const nhal_gfx_buffer_desc vb = { (uint64_t)b->desc.max_vertices * sizeof(nhal_gfx2d_vertex),
                                      NHAL_GFX_BUFFER_VERTEX | NHAL_GFX_BUFFER_COPY_DST };
    const nhal_gfx_buffer_desc ib = { (uint64_t)b->desc.max_indices * 4u, NHAL_GFX_BUFFER_INDEX | NHAL_GFX_BUFFER_COPY_DST };
    const nhal_gfx_texture_desc wd = { 1, 1, NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST, 1, 1, 1, NHAL_GFX_DIM_2D };
    const uint32_t white = NHAL_GFX2D_WHITE;
    if ((s = G->shader_create(&sd, &b->shader)).code == NHAL_OK) {
        pd.shader = b->shader;
        s = G->render_pipeline_create(&pd, &b->pipeline);
    }
    if (!s.code) s = G->sampler_create(&smp, &b->sampler);
    if (!s.code) s = G->buffer_create(&vb, NULL, &b->vbuf);
    if (!s.code) s = G->buffer_create(&ib, NULL, &b->ibuf);
    if (!s.code) s = G->texture_create(&wd, &b->white);
    if (!s.code) s = G->texture_write(b->white, &white, 4);
    if (!s.code) s = make_builtin_font(b);
    if (s.code) {
        batch_destroy(b);
        return s;
    }
    *out = b;
    return nhal_status_ok();
}

/* ── Frame ─────────────────────────────────────────────────────────────── */

static void batch_begin(nhal_gfx2d_batch* b, uint32_t width, uint32_t height) {
    if (!b) return;
    b->nv = b->ni = b->nd = 0;
    b->overflow = false;
    b->width = width;
    b->height = height;
    full_clip(b);
}

static nhal_status batch_end(nhal_gfx2d_batch* b, nhal_gfx_pass* pass) {
    if (!b || !pass) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Batch oder Pass fehlt");
    if (!b->width || !b->height) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "begin() fehlt oder Bild ohne Fläche");
    const nhal_gfx_device_v2* G = b->G;
    if (b->nd) {
        nhal_status s = G->buffer_write(b->vbuf, 0, b->vertices, (uint64_t)b->nv * sizeof(nhal_gfx2d_vertex));
        if (!s.code) s = G->buffer_write(b->ibuf, 0, b->indices, (uint64_t)b->ni * 4u);
        if (s.code) return s;
        const float c[4] = { 2.0f / (float)b->width, -2.0f / (float)b->height, -1.0f, 1.0f };
        G->pass_set_pipeline(pass, b->pipeline);
        G->pass_set_constants(pass, c, sizeof c);
        G->pass_set_vertex_buffer(pass, 0, b->vbuf, 0);
        G->pass_set_index_buffer(pass, b->ibuf, NHAL_GFX_INDEX_UINT32, 0);
        G->pass_set_sampler(pass, 1, b->sampler);
        for (uint32_t i = 0; i < b->nd; ++i) {
            const draw* d = &b->draws[i];
            G->pass_set_texture(pass, 0, d->texture);
            G->pass_set_scissor(pass, d->clip[0], d->clip[1], d->clip[2], d->clip[3]);
            G->pass_draw_indexed(pass, d->count, 1, d->first, 0, 0);
        }
        G->pass_set_scissor(pass, 0, 0, b->width, b->height);
    }
    const bool overflow = b->overflow;
    b->nv = b->ni = b->nd = 0;
    b->overflow = false;
    return overflow ? nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Batch voll – überzählige Elemente verworfen (max_vertices/max_indices)")
                    : nhal_status_ok();
}

static void batch_set_clip(nhal_gfx2d_batch* b, const nhal_gfx2d_rect* r) {
    if (!b) return;
    if (!r) {
        full_clip(b);
        return;
    }
    float x0 = floorf(r->x), y0 = floorf(r->y), x1 = ceilf(r->x + r->w), y1 = ceilf(r->y + r->h);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (float)b->width) x1 = (float)b->width;
    if (y1 > (float)b->height) y1 = (float)b->height;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    b->clip[0] = (uint32_t)x0;
    b->clip[1] = (uint32_t)y0;
    b->clip[2] = (uint32_t)(x1 - x0);
    b->clip[3] = (uint32_t)(y1 - y0);
}

/* ── Formen ────────────────────────────────────────────────────────────── */

static void batch_rect(nhal_gfx2d_batch* b, float x, float y, float w, float h, uint32_t color) {
    if (b) axis_quad(b, NULL, x, y, w, h, 0, 0, 1, 1, color);
}

static void batch_sprite(nhal_gfx2d_batch* b, nhal_gfx_texture* t, const nhal_gfx2d_sprite* s) {
    if (!b || !s) return;
    float u0 = s->uv.x, v0 = s->uv.y, u1 = s->uv.x + s->uv.w, v1 = s->uv.y + s->uv.h;
    if (s->uv.w == 0.0f && s->uv.h == 0.0f) {
        u0 = v0 = 0.0f;
        u1 = v1 = 1.0f;
    }
    const uint32_t color = s->color ? s->color : NHAL_GFX2D_WHITE;
    if (s->rotation == 0.0f) {
        axis_quad(b, t, s->x, s->y, s->w, s->h, u0, v0, u1, v1, color);
        return;
    }
    const float px = s->x + s->origin_x * s->w, py = s->y + s->origin_y * s->h;
    const float cs = cosf(s->rotation), sn = sinf(s->rotation);
    const float lx[4] = { s->x - px, s->x + s->w - px, s->x + s->w - px, s->x - px };
    const float ly[4] = { s->y - py, s->y - py, s->y + s->h - py, s->y + s->h - py };
    float xy[8];
    for (int i = 0; i < 4; ++i) { /* y zeigt nach unten: positiver Winkel dreht im Uhrzeigersinn */
        xy[2 * i] = px + lx[i] * cs - ly[i] * sn;
        xy[2 * i + 1] = py + lx[i] * sn + ly[i] * cs;
    }
    quad(b, t, xy, u0, v0, u1, v1, color);
}

static void batch_tilemap(nhal_gfx2d_batch* b, const nhal_gfx2d_tilemap* m) {
    if (!b || !m || !m->tiles || !m->atlas_columns || !m->atlas_rows || !(m->tile_width > 0.0f) ||
        !(m->tile_height > 0.0f))
        return;
    const float cx0 = (float)b->clip[0], cy0 = (float)b->clip[1];
    const float cx1 = cx0 + (float)b->clip[2], cy1 = cy0 + (float)b->clip[3];
    float fc0 = floorf((cx0 - m->x) / m->tile_width), fr0 = floorf((cy0 - m->y) / m->tile_height);
    float fc1 = ceilf((cx1 - m->x) / m->tile_width), fr1 = ceilf((cy1 - m->y) / m->tile_height);
    if (fc0 < 0) fc0 = 0;
    if (fr0 < 0) fr0 = 0;
    if (fc1 > (float)m->map_width) fc1 = (float)m->map_width;
    if (fr1 > (float)m->map_height) fr1 = (float)m->map_height;
    const uint32_t color = m->color ? m->color : NHAL_GFX2D_WHITE;
    const float tu = 1.0f / (float)m->atlas_columns, tv = 1.0f / (float)m->atlas_rows;
    const uint32_t tiles = m->atlas_columns * m->atlas_rows;
    for (uint32_t r = (uint32_t)fr0; (float)r < fr1; ++r) {
        for (uint32_t c = (uint32_t)fc0; (float)c < fc1; ++c) {
            const uint16_t t = m->tiles[r * m->map_width + c];
            if (t == 0xFFFFu || t >= tiles) continue;
            const float u = (float)(t % m->atlas_columns) * tu, v = (float)(t / m->atlas_columns) * tv;
            axis_quad(b, m->atlas, m->x + (float)c * m->tile_width, m->y + (float)r * m->tile_height, m->tile_width,
                      m->tile_height, u, v, u + tu, v + tv, color);
        }
    }
}

static void batch_triangles(nhal_gfx2d_batch* b, nhal_gfx_texture* t, const nhal_gfx2d_vertex* v, uint32_t nv,
                            const uint32_t* idx, uint32_t ni) {
    if (!b || !v || !idx || !nv || !ni || !b->clip[2] || !b->clip[3]) return;
    for (uint32_t i = 0; i < ni; ++i) {
        if (idx[i] >= nv) {
            b->overflow = true; /* ungültiger Index: ganzen Aufruf verwerfen */
            return;
        }
    }
    const uint32_t base = reserve(b, t, nv, ni);
    if (base == UINT32_MAX) return;
    memcpy(&b->vertices[base], v, (size_t)nv * sizeof *v);
    for (uint32_t i = 0; i < ni; ++i) b->indices[b->ni + i] = base + idx[i];
    b->ni += ni;
}

/* ── Text ──────────────────────────────────────────────────────────────── */

static const nhal_gfx2d_font* batch_font_builtin(nhal_gfx2d_batch* b) { return b ? &b->builtin : NULL; }

static nhal_status batch_font_create(nhal_gfx2d_batch* b, const nhal_gfx2d_font_desc* d, nhal_gfx2d_font** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!b || !d || !d->atlas || !d->glyphs || !d->glyph_count || !d->atlas_width || !d->atlas_height || !d->line_height)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Atlas, Größe, Glyphen oder Zeilenhöhe fehlen");
    for (uint32_t i = 0; i < d->glyph_count; ++i) {
        const nhal_gfx2d_glyph* g = &d->glyphs[i];
        if ((uint32_t)g->x + g->w > d->atlas_width || (uint32_t)g->y + g->h > d->atlas_height)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Glyphe liegt außerhalb des Atlas");
    }
    const size_t gbytes = (size_t)d->glyph_count * sizeof(nhal_gfx2d_glyph);
    nhal_gfx2d_font* f = (nhal_gfx2d_font*)zalloc(sizeof *f);
    nhal_gfx2d_glyph* g = (nhal_gfx2d_glyph*)zalloc(gbytes);
    if (!f || !g) {
        zfree(f, sizeof *f);
        zfree(g, gbytes);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Schrift");
    }
    memcpy(g, d->glyphs, gbytes);
    sort_glyphs(g, d->glyph_count);
    *f = (nhal_gfx2d_font){ d->atlas, (float)d->atlas_width, (float)d->atlas_height, g, d->glyph_count, d->line_height, gbytes };
    *out = f;
    return nhal_status_ok();
}

static void batch_font_destroy(nhal_gfx2d_batch* b, nhal_gfx2d_font* f) {
    (void)b;
    if (!f || !f->bytes) return; /* die eingebaute Schrift gehört dem Batch */
    zfree(f->glyphs, f->bytes);
    zfree(f, sizeof *f);
}

static float run_text(nhal_gfx2d_batch* b, const nhal_gfx2d_font* f, float x, float y, float scale, uint32_t color,
                      const char* s, bool draw_it, float* height) {
    if (!b || !f || !s) return 0.0f;
    if (!(scale > 0.0f)) scale = 1.0f;
    const uint32_t col = color ? color : NHAL_GFX2D_WHITE;
    const nhal_gfx2d_glyph* fallback = find_glyph(f, '?');
    float pen = x, widest = 0.0f, lines = 1.0f;
    while (*s) {
        const uint32_t cp = next_cp(&s);
        if (cp == '\n') {
            if (pen - x > widest) widest = pen - x;
            pen = x;
            y += (float)f->line_height * scale;
            lines += 1.0f;
            continue;
        }
        const nhal_gfx2d_glyph* g = find_glyph(f, cp);
        if (!g) g = fallback;
        if (!g) continue;
        if (draw_it && g->w && g->h) {
            axis_quad(b, f->atlas, pen + (float)g->offset_x * scale, y + (float)g->offset_y * scale, (float)g->w * scale,
                      (float)g->h * scale, (float)g->x / f->atlas_w, (float)g->y / f->atlas_h,
                      (float)(g->x + g->w) / f->atlas_w, (float)(g->y + g->h) / f->atlas_h, col);
        }
        pen += (float)g->advance * scale;
    }
    if (pen - x > widest) widest = pen - x;
    if (height) *height = lines * (float)f->line_height * scale;
    return widest;
}

static float batch_text(nhal_gfx2d_batch* b, const nhal_gfx2d_font* f, float x, float y, float scale, uint32_t color,
                        const char* s) {
    return run_text(b, f, x, y, scale, color, s, true, NULL);
}

static float batch_measure(nhal_gfx2d_batch* b, const nhal_gfx2d_font* f, float scale, const char* s, float* height) {
    if (height) *height = 0.0f;
    return run_text(b, f, 0, 0, scale, 0, s, false, height);
}

/* ── Feature ───────────────────────────────────────────────────────────── */

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_gfx2d_batch_v1 table = {
    sizeof(nhal_gfx2d_batch_v1),
    batch_create, batch_destroy, batch_begin, batch_end,
    batch_set_clip, batch_rect, batch_sprite, batch_tilemap, batch_triangles,
    batch_font_builtin, batch_font_create, batch_font_destroy, batch_text, batch_measure,
};

const nhal_feature_impl nhal_impl_gfx2d_batch = { 1u, feature_init, feature_shutdown, &table };
