/*
 * Gemeinsame Prüfungen für gfx.*-Backends.
 *
 * Damit gelten auf allen Plattformen dieselben Regeln (Ausrichtung, Usage-
 * Flags, Bindungen), auch wo die native API großzügiger wäre. Eine App, die
 * auf macOS läuft, scheitert so nicht erst im Browser.
 */
#ifndef NHAL_BACKEND_GFX_VALIDATE_H
#define NHAL_BACKEND_GFX_VALIDATE_H

#include "nhal/features/gfx/device.h"
#include "nhal/nhal_backend.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define NHAL_GFX_UNIFORM_ALIGN 256u
#define NHAL_GFX_STORAGE_ALIGN 256u
#define NHAL_GFX_ROW_ALIGN 256u

/* Alle Stufen, die eine Bindung sehen darf (Mesh-Stufen kommen aus gfx.mesh_shader). */
#define NHAL_GFX_STAGE_ALL_ (NHAL_GFX_STAGE_VERTEX | NHAL_GFX_STAGE_FRAGMENT | NHAL_GFX_STAGE_COMPUTE | \
                             NHAL_GFX_STAGE_OBJECT | NHAL_GFX_STAGE_MESH)

/* Was in einem Pass auf einem Slot liegt. */
typedef enum nhal_gfx_slot_kind {
    NHAL_GFX_SLOT_EMPTY = 0,
    NHAL_GFX_SLOT_BUFFER,
    NHAL_GFX_SLOT_TEXTURE,
    NHAL_GFX_SLOT_SAMPLER,
    NHAL_GFX_SLOT_ACCEL /* TLAS aus gfx.raytracing */
} nhal_gfx_slot_kind;

typedef struct nhal_gfx_slot {
    nhal_gfx_slot_kind kind;
    uint32_t usage;           /* Puffer- bzw. Textur-Usage */
    nhal_gfx_format format;   /* Texturen */
    uint64_t offset;          /* Puffer */
    nhal_gfx_dimension dimension; /* Texturen: Dimension der View (2D, 2D_ARRAY, CUBE) */
    uint32_t mip_count;       /* Texturen: Stufen der View */
    bool compare;             /* Sampler: Vergleichs-Sampler */
} nhal_gfx_slot;

/* Aufbau einer Textur bzw. View; jedes Backend führt ihn in seiner Textur mit. */
typedef struct nhal_gfx_sub {
    uint32_t width0, height0; /* Stufe 0 der Textur */
    uint32_t mips, layers;    /* der ganzen Textur */
    nhal_gfx_dimension dim;   /* der Textur: 2D, 2D_ARRAY oder CUBE */
    uint32_t base_mip, mip_count, base_layer, layer_count; /* Ausschnitt (bei der Textur selbst: alles) */
    nhal_gfx_dimension view_dim; /* Dimension des Ausschnitts */
    bool view;
} nhal_gfx_sub;

static inline uint32_t nhal_gfx_mip_size(uint32_t size0, uint32_t mip) {
    const uint32_t s = mip < 32u ? size0 >> mip : 0u;
    return s ? s : 1u;
}

static inline nhal_gfx_slot nhal_gfx_slot_texture(uint32_t usage, nhal_gfx_format format, const nhal_gfx_sub* sub) {
    nhal_gfx_slot s;
    memset(&s, 0, sizeof s);
    s.kind = NHAL_GFX_SLOT_TEXTURE;
    s.usage = usage;
    s.format = format;
    s.dimension = sub->view_dim;
    s.mip_count = sub->mip_count;
    return s;
}

static inline nhal_gfx_slot nhal_gfx_slot_buffer(uint32_t usage, uint64_t offset) {
    nhal_gfx_slot s;
    memset(&s, 0, sizeof s);
    s.kind = NHAL_GFX_SLOT_BUFFER;
    s.usage = usage;
    s.offset = offset;
    return s;
}

static inline nhal_gfx_slot nhal_gfx_slot_accel(void) {
    nhal_gfx_slot s;
    memset(&s, 0, sizeof s);
    s.kind = NHAL_GFX_SLOT_ACCEL;
    return s;
}

static inline nhal_gfx_slot nhal_gfx_slot_sampler(bool compare) {
    nhal_gfx_slot s;
    memset(&s, 0, sizeof s);
    s.kind = NHAL_GFX_SLOT_SAMPLER;
    s.compare = compare;
    return s;
}

/* Anisotropie aus der Sampler-Beschreibung: 1 = aus, sonst 2–16. 0 = ungültig (nicht linear). */
static inline uint32_t nhal_gfx_sampler_anisotropy(const nhal_gfx_sampler_desc* d) {
    if (d->max_anisotropy <= 1u) return 1u;
    if (d->filter != NHAL_GFX_FILTER_LINEAR || d->mip_filter != NHAL_GFX_MIP_LINEAR) return 0u;
    return d->max_anisotropy > 16u ? 16u : d->max_anisotropy;
}

/* Kopie der Bindungsbeschreibung, die jede Pipeline mitführt. */
typedef struct nhal_gfx_layout {
    uint32_t count;
    nhal_gfx_binding_desc bindings[NHAL_GFX_MAX_BINDINGS];
} nhal_gfx_layout;

static inline uint32_t nhal_gfx_format_bytes(nhal_gfx_format f) {
    switch (f) {
    case NHAL_GFX_FORMAT_R8_UNORM: return 1;
    case NHAL_GFX_FORMAT_RGBA8_UNORM:
    case NHAL_GFX_FORMAT_RGBA8_SRGB:
    case NHAL_GFX_FORMAT_BGRA8_UNORM:
    case NHAL_GFX_FORMAT_BGRA8_SRGB:
    case NHAL_GFX_FORMAT_R32_FLOAT:
    case NHAL_GFX_FORMAT_DEPTH32_FLOAT:
    case NHAL_GFX_FORMAT_DEPTH24_STENCIL8: return 4;
    case NHAL_GFX_FORMAT_DEPTH16_UNORM:
    case NHAL_GFX_FORMAT_R16_FLOAT: return 2;
    case NHAL_GFX_FORMAT_RG16_FLOAT: return 4;
    case NHAL_GFX_FORMAT_RG32_FLOAT:
    case NHAL_GFX_FORMAT_RGBA16_FLOAT:
    case NHAL_GFX_FORMAT_RGBA16_UNORM: return 8;
    case NHAL_GFX_FORMAT_RGBA32_FLOAT: return 16;
    default: return 0;
    }
}

static inline bool nhal_gfx_is_depth(nhal_gfx_format f) {
    return f == NHAL_GFX_FORMAT_DEPTH32_FLOAT || f == NHAL_GFX_FORMAT_DEPTH16_UNORM ||
           f == NHAL_GFX_FORMAT_DEPTH24_STENCIL8;
}
static inline bool nhal_gfx_has_stencil(nhal_gfx_format f) { return f == NHAL_GFX_FORMAT_DEPTH24_STENCIL8; }

/* Surface-Konfiguration prüfen (ohne Größe, die prüft jedes Backend selbst).
 * *cs bekommt den Farbraum; Felder hinter struct_size gelten als Standard. */
static inline nhal_status nhal_gfx_check_surface_config(const nhal_gfx_surface_config* c, nhal_gfx_color_space* cs) {
    *cs = NHAL_GFX_COLOR_SPACE_SRGB;
    if (c->struct_size < offsetof(nhal_gfx_surface_config, depth_format) + sizeof c->depth_format)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "config.struct_size fehlt oder ist zu klein");
    if (c->depth_format != NHAL_GFX_FORMAT_NONE && !nhal_gfx_is_depth(c->depth_format))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "depth_format: NONE oder ein Tiefenformat");
    if (c->struct_size >= offsetof(nhal_gfx_surface_config, color_space) + sizeof c->color_space) *cs = c->color_space;
    if (*cs != NHAL_GFX_COLOR_SPACE_SRGB && *cs != NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "color_space unbekannt");
    if (*cs == NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR && c->srgb)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "EXTENDED_LINEAR ist schon linear: srgb muss false sein");
    return nhal_status_ok();
}

/* sRGB-/UNORM-Gegenstück, sonst NONE. */
static inline nhal_gfx_format nhal_gfx_srgb_partner(nhal_gfx_format f) {
    switch (f) {
    case NHAL_GFX_FORMAT_RGBA8_UNORM: return NHAL_GFX_FORMAT_RGBA8_SRGB;
    case NHAL_GFX_FORMAT_RGBA8_SRGB: return NHAL_GFX_FORMAT_RGBA8_UNORM;
    case NHAL_GFX_FORMAT_BGRA8_UNORM: return NHAL_GFX_FORMAT_BGRA8_SRGB;
    case NHAL_GFX_FORMAT_BGRA8_SRGB: return NHAL_GFX_FORMAT_BGRA8_UNORM;
    default: return NHAL_GFX_FORMAT_NONE;
    }
}
static inline bool nhal_gfx_is_color(nhal_gfx_format f) { return nhal_gfx_format_bytes(f) && !nhal_gfx_is_depth(f); }

/* Bytes, die die Farbziele je Pixel im Kachelspeicher belegen – nach der
 * Regel von WebGPU (maxColorAttachmentBytesPerSample): jedes Ziel auf seine
 * Ausrichtung gerundet, 8-Bit-Formate mit vier Kanälen zählen 8. */
static inline uint32_t nhal_gfx_color_bytes(uint32_t count, const nhal_gfx_format* formats) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t cost, align;
        switch (formats[i]) {
        case NHAL_GFX_FORMAT_R8_UNORM: cost = 1; align = 1; break;
        case NHAL_GFX_FORMAT_R16_FLOAT: cost = 2; align = 2; break;
        case NHAL_GFX_FORMAT_RG16_FLOAT: cost = 4; align = 2; break;
        case NHAL_GFX_FORMAT_R32_FLOAT: cost = 4; align = 4; break;
        case NHAL_GFX_FORMAT_RGBA8_UNORM:
        case NHAL_GFX_FORMAT_RGBA8_SRGB:
        case NHAL_GFX_FORMAT_BGRA8_UNORM:
        case NHAL_GFX_FORMAT_BGRA8_SRGB: cost = 8; align = 1; break;
        case NHAL_GFX_FORMAT_RGBA16_FLOAT:
        case NHAL_GFX_FORMAT_RGBA16_UNORM: cost = 8; align = 2; break;
        case NHAL_GFX_FORMAT_RG32_FLOAT: cost = 8; align = 4; break;
        case NHAL_GFX_FORMAT_RGBA32_FLOAT: cost = 16; align = 4; break;
        default: cost = 0; align = 1; break;
        }
        total = (total + align - 1u) / align * align + cost;
    }
    return total;
}

static inline bool nhal_gfx_is_storage_format(nhal_gfx_format f) {
    return f == NHAL_GFX_FORMAT_RGBA8_UNORM || f == NHAL_GFX_FORMAT_R32_FLOAT || f == NHAL_GFX_FORMAT_RGBA16_FLOAT ||
           f == NHAL_GFX_FORMAT_RGBA32_FLOAT || f == NHAL_GFX_FORMAT_RG32_FLOAT;
}

/* format_support() der Backends: filter32 = 32-Bit-Float filterbar,
 * unorm16 = RGBA16_UNORM vorhanden (Web nur mit Adapter-Feature). */
static inline uint32_t nhal_gfx_format_support_of(nhal_gfx_format f, bool filter32, bool unorm16) {
    if (!nhal_gfx_format_bytes(f)) return 0;
    if (nhal_gfx_is_depth(f)) return NHAL_GFX_FORMAT_SUPPORT_SAMPLED | NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET;
    if (f == NHAL_GFX_FORMAT_RGBA16_UNORM && !unorm16) return 0;
    const bool f32 = f == NHAL_GFX_FORMAT_R32_FLOAT || f == NHAL_GFX_FORMAT_RG32_FLOAT || f == NHAL_GFX_FORMAT_RGBA32_FLOAT;
    uint32_t r = NHAL_GFX_FORMAT_SUPPORT_SAMPLED | NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET;
    if (!f32 || filter32) r |= NHAL_GFX_FORMAT_SUPPORT_FILTER;
    if (!f32) r |= NHAL_GFX_FORMAT_SUPPORT_BLEND;
    if (nhal_gfx_is_storage_format(f)) r |= NHAL_GFX_FORMAT_SUPPORT_STORAGE;
    return r;
}

static inline bool nhal_gfx_is_buffer_binding(nhal_gfx_binding_kind k) {
    return k == NHAL_GFX_BIND_UNIFORM_BUFFER || k == NHAL_GFX_BIND_STORAGE_BUFFER ||
           k == NHAL_GFX_BIND_READ_STORAGE_BUFFER || k == NHAL_GFX_BIND_ACCELERATION_STRUCTURE;
}
static inline bool nhal_gfx_is_sampler_binding(nhal_gfx_binding_kind k) {
    return k == NHAL_GFX_BIND_SAMPLER || k == NHAL_GFX_BIND_COMPARISON_SAMPLER;
}

static inline nhal_status nhal_gfx_check_buffer_desc(const nhal_gfx_buffer_desc* d) {
    if (!d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pufferbeschreibung fehlt");
    if (d->size == 0 || d->size % 4u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffergröße muss ein Vielfaches von 4 und > 0 sein");
    if (!d->usage || (d->usage & ~0x1FFu)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Puffer-Usage");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_check_range(uint64_t buffer_size, uint64_t offset, uint64_t size) {
    if (offset % 4u || size % 4u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Offset und Größe müssen Vielfache von 4 sein");
    if (size == 0 || offset > buffer_size || size > buffer_size - offset)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bereich liegt außerhalb des Puffers");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_check_texture_desc(const nhal_gfx_texture_desc* d, uint32_t max_size) {
    if (!d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Texturbeschreibung fehlt");
    if (!nhal_gfx_format_bytes(d->format)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiges Texturformat");
    if (!d->width || !d->height || d->width > max_size || d->height > max_size)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Texturgröße 0 oder über info().max_texture_size");
    if (!d->usage || (d->usage & ~0x1Fu)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Textur-Usage");
    if (nhal_gfx_is_depth(d->format) && (d->usage & (NHAL_GFX_TEXTURE_STORAGE | NHAL_GFX_TEXTURE_COPY_DST)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Tiefentexturen gehen nicht als Storage oder Kopierziel");
    if (d->format == NHAL_GFX_FORMAT_DEPTH24_STENCIL8 && (d->usage & NHAL_GFX_TEXTURE_COPY_SRC))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "DEPTH24_STENCIL8 lässt sich nicht kopieren (WebGPU)");
    if (d->dimension > NHAL_GFX_DIM_CUBE) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Dimension");
    const uint32_t layers = d->array_layers ? d->array_layers : (d->dimension == NHAL_GFX_DIM_CUBE ? 6u : 1u);
    if (d->dimension == NHAL_GFX_DIM_CUBE && (layers != 6u || d->width != d->height))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Cubemaps sind quadratisch und haben 6 Layer");
    if (d->dimension <= NHAL_GFX_DIM_2D && layers != 1u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mehrere Layer brauchen dimension 2D_ARRAY");
    if (layers > NHAL_GFX_MAX_ARRAY_LAYERS) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mehr als 256 Layer");
    uint32_t most = 1, edge = d->width > d->height ? d->width : d->height;
    while (edge >>= 1) ++most;
    if (d->mip_levels > most)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "mip_levels über 1 + log2 der größten Kante");
    if ((d->usage & NHAL_GFX_TEXTURE_STORAGE) && !nhal_gfx_is_storage_format(d->format))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Format geht nicht als Storage-Textur");
    if (d->sample_count > 1u) {
        if (d->sample_count != 4u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "sample_count: 1 oder 4");
        if (d->usage != NHAL_GFX_TEXTURE_RENDER_TARGET)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "MSAA-Texturen sind nur RENDER_TARGET (Ergebnis über resolve)");
        if (d->mip_levels > 1u || layers > 1u)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "MSAA-Texturen haben eine Stufe und einen Layer");
    }
    return nhal_status_ok();
}

/* Aufbau einer neuen Textur (nach nhal_gfx_check_texture_desc). */
static inline nhal_gfx_sub nhal_gfx_sub_of(const nhal_gfx_texture_desc* d) {
    nhal_gfx_sub s;
    memset(&s, 0, sizeof s);
    s.width0 = d->width;
    s.height0 = d->height;
    s.mips = d->mip_levels ? d->mip_levels : 1u;
    s.dim = d->dimension == NHAL_GFX_DIM_DEFAULT ? NHAL_GFX_DIM_2D : d->dimension;
    s.layers = d->array_layers ? d->array_layers : (s.dim == NHAL_GFX_DIM_CUBE ? 6u : 1u);
    s.mip_count = s.mips;
    s.layer_count = s.layers;
    s.view_dim = s.dim;
    return s;
}

/* Prüft eine View auf parent (keine View, kein MSAA) und füllt ihren Aufbau. */
static inline nhal_status nhal_gfx_check_view(const nhal_gfx_sub* parent, nhal_gfx_format parent_format,
                                              uint32_t parent_samples, const nhal_gfx_view_desc* d,
                                              nhal_gfx_format* format, nhal_gfx_sub* out) {
    if (!d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "View-Beschreibung fehlt");
    if (parent->view) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Views nur von Texturen, nicht von Views");
    if (parent_samples > 1u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Views von MSAA-Texturen");
    if (d->format != NHAL_GFX_FORMAT_NONE && d->format != parent_format &&
        d->format != nhal_gfx_srgb_partner(parent_format))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "View-Format: wie die Textur oder ihr sRGB-/UNORM-Gegenstück");
    if (d->dimension > NHAL_GFX_DIM_CUBE) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Dimension");
    if (d->base_mip >= parent->mips || d->base_layer >= parent->layers)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "base_mip oder base_layer außerhalb der Textur");
    const uint32_t mips = d->mip_count ? d->mip_count : parent->mips - d->base_mip;
    const uint32_t layers = d->layer_count ? d->layer_count : parent->layers - d->base_layer;
    if (mips > parent->mips - d->base_mip || layers > parent->layers - d->base_layer)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "View reicht über die Stufen oder Layer der Textur hinaus");
    nhal_gfx_dimension dim = d->dimension;
    if (dim == NHAL_GFX_DIM_DEFAULT) dim = layers == 1u ? NHAL_GFX_DIM_2D : (layers == parent->layers ? parent->dim : NHAL_GFX_DIM_2D_ARRAY);
    if (dim == NHAL_GFX_DIM_2D && layers != 1u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "2D-View braucht genau einen Layer");
    if (dim == NHAL_GFX_DIM_CUBE && (layers != 6u || parent->dim != NHAL_GFX_DIM_CUBE))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Cube-View braucht 6 Layer einer CUBE-Textur");
    *out = *parent;
    out->base_mip = d->base_mip;
    out->mip_count = mips;
    out->base_layer = d->base_layer;
    out->layer_count = layers;
    out->view_dim = dim;
    out->view = true;
    *format = d->format == NHAL_GFX_FORMAT_NONE ? parent_format : d->format;
    return nhal_status_ok();
}

/* texture_write_level: Stufe und Layer gültig, bytes_per_row passt; *w, *h = Größe der Stufe. */
static inline nhal_status nhal_gfx_check_write_level(const nhal_gfx_sub* sub, nhal_gfx_format format, uint32_t usage,
                                                     uint32_t mip, uint32_t layer, const void* data,
                                                     uint32_t bytes_per_row, uint32_t* w, uint32_t* h) {
    if (!data) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Daten fehlen");
    if (sub->view) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "In die Textur schreiben, nicht in eine View");
    if (!(usage & NHAL_GFX_TEXTURE_COPY_DST))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schreiben braucht Usage COPY_DST");
    if (mip >= sub->mips || layer >= sub->layers)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Stufe oder Layer außerhalb der Textur");
    *w = nhal_gfx_mip_size(sub->width0, mip);
    *h = nhal_gfx_mip_size(sub->height0, mip);
    const uint32_t bpp = nhal_gfx_format_bytes(format);
    if (bytes_per_row < *w * bpp || bytes_per_row % bpp)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "bytes_per_row zu klein oder nicht durch Pixelgröße teilbar");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_copy_layout(const nhal_gfx_binding_desc* b, uint32_t n, nhal_gfx_layout* out) {
    if (n > NHAL_GFX_MAX_BINDINGS) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Bindungen");
    if (n && !b) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "bindings ist NULL");
    uint32_t used = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (b[i].slot >= NHAL_GFX_MAX_BINDINGS)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bindungs-Slot über NHAL_GFX_MAX_BINDINGS");
        if (used & (1u << b[i].slot)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bindungs-Slot doppelt");
        used |= 1u << b[i].slot;
        if (b[i].kind < NHAL_GFX_BIND_UNIFORM_BUFFER || b[i].kind > NHAL_GFX_BIND_COMPARISON_SAMPLER)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Bindungsart");
        if (nhal_gfx_is_buffer_binding(b[i].kind) && b[i].slot >= NHAL_GFX_MAX_BUFFER_SLOTS)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer-Slot über NHAL_GFX_MAX_BUFFER_SLOTS (0..25)");
        if (nhal_gfx_is_sampler_binding(b[i].kind) && b[i].slot >= NHAL_GFX_MAX_SAMPLER_SLOTS)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Sampler-Slot über NHAL_GFX_MAX_SAMPLER_SLOTS (0..15)");
        if (b[i].dimension > NHAL_GFX_DIM_CUBE ||
            (b[i].dimension > NHAL_GFX_DIM_2D && b[i].kind != NHAL_GFX_BIND_SAMPLED_TEXTURE &&
             b[i].kind != NHAL_GFX_BIND_DEPTH_TEXTURE))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "dimension nur für SAMPLED_TEXTURE und DEPTH_TEXTURE");
        if (!b[i].stages || (b[i].stages & ~(uint32_t)NHAL_GFX_STAGE_ALL_))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bindung ohne gültige Shader-Stufe");
        if (b[i].kind == NHAL_GFX_BIND_STORAGE_TEXTURE && !nhal_gfx_is_color(b[i].storage_format))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Storage-Textur ohne storage_format");
        if ((b[i].stages & NHAL_GFX_STAGE_VERTEX) &&
            (b[i].kind == NHAL_GFX_BIND_STORAGE_BUFFER || b[i].kind == NHAL_GFX_BIND_STORAGE_TEXTURE))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT,
                                     "Vertex-Shader dürfen nicht schreiben (nur READ_STORAGE_BUFFER)");
    }
    out->count = n;
    if (n) memcpy(out->bindings, b, n * sizeof *b);
    for (uint32_t i = 0; i < n; ++i) /* DEFAULT = 2D, damit gleiche Layouts gleich aussehen */
        if (out->bindings[i].dimension == NHAL_GFX_DIM_DEFAULT) out->bindings[i].dimension = NHAL_GFX_DIM_2D;
    for (uint32_t i = 1; i < n; ++i) { /* nach Slot sortiert, damit gleiche Layouts gleich aussehen */
        const nhal_gfx_binding_desc x = out->bindings[i];
        uint32_t j = i;
        for (; j > 0 && out->bindings[j - 1].slot > x.slot; --j) out->bindings[j] = out->bindings[j - 1];
        out->bindings[j] = x;
    }
    return nhal_status_ok();
}

static inline bool nhal_gfx_layout_equal(const nhal_gfx_layout* a, const nhal_gfx_layout* b) {
    if (a->count != b->count) return false;
    for (uint32_t i = 0; i < a->count; ++i) {
        const nhal_gfx_binding_desc* x = &a->bindings[i];
        const nhal_gfx_binding_desc* y = &b->bindings[i];
        if (x->slot != y->slot || x->kind != y->kind || x->stages != y->stages || x->dimension != y->dimension ||
            (x->kind == NHAL_GFX_BIND_STORAGE_TEXTURE && x->storage_format != y->storage_format))
            return false;
    }
    return true;
}

static inline nhal_status nhal_gfx_check_vertex_layouts(const nhal_gfx_vertex_buffer_layout* v, uint32_t n) {
    if (n > NHAL_GFX_MAX_VERTEX_BUFFERS) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Vertex-Puffer");
    if (n && !v) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "vertex_buffers ist NULL");
    uint32_t locations = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (!v[i].stride || v[i].stride % 4u || v[i].stride > 2048u)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vertex-Stride muss 4..2048 und durch 4 teilbar sein");
        if (v[i].attribute_count > NHAL_GFX_MAX_VERTEX_ATTRIBUTES)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Vertex-Attribute");
        for (uint32_t a = 0; a < v[i].attribute_count; ++a) {
            const nhal_gfx_vertex_attribute* at = &v[i].attributes[a];
            if (at->format < NHAL_GFX_VERTEX_FLOAT32 || at->format > NHAL_GFX_VERTEX_UINT32)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiges Vertex-Format");
            if (at->location >= 16u || (locations & (1u << at->location)))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vertex-Location ungültig oder doppelt");
            locations |= 1u << at->location;
            if (at->offset % 4u || at->offset >= v[i].stride)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vertex-Offset ungültig");
        }
    }
    return nhal_status_ok();
}

/* Slot für pass_set_buffer/_texture/_sampler und TLAS: Bereich je Art. */
static inline nhal_status nhal_gfx_check_buffer_slot(uint32_t slot) {
    return slot < NHAL_GFX_MAX_BUFFER_SLOTS ? nhal_status_ok()
                                            : nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer-Slot über NHAL_GFX_MAX_BUFFER_SLOTS (0..25)");
}
static inline nhal_status nhal_gfx_check_sampler_slot(uint32_t slot) {
    return slot < NHAL_GFX_MAX_SAMPLER_SLOTS ? nhal_status_ok()
                                             : nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Sampler-Slot über NHAL_GFX_MAX_SAMPLER_SLOTS (0..15)");
}

/* Form der Ziele eines Render-Passes; jede Render-Pipeline führt dieselbe mit. */
typedef struct nhal_gfx_pass_shape {
    uint32_t color_count;
    nhal_gfx_format colors[NHAL_GFX_MAX_COLOR_TARGETS];
    nhal_gfx_format depth;
    uint32_t samples; /* 1 oder 4 */
} nhal_gfx_pass_shape;

static inline bool nhal_gfx_shape_equal(const nhal_gfx_pass_shape* a, const nhal_gfx_pass_shape* b) {
    if (a->color_count != b->color_count || a->depth != b->depth || a->samples != b->samples) return false;
    for (uint32_t i = 0; i < a->color_count; ++i) {
        if (a->colors[i] != b->colors[i]) return false;
    }
    return true;
}

static inline uint32_t nhal_gfx_samples(uint32_t sample_count) { return sample_count > 1u ? sample_count : 1u; }

/* Farbziele passen in max_color_bytes_per_sample des Geräts? */
static inline nhal_status nhal_gfx_check_color_bytes(const nhal_gfx_pass_shape* shape, uint32_t limit) {
    if (nhal_gfx_color_bytes(shape->color_count, shape->colors) > limit)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED,
                                 "Farbziele belegen zusammen mehr Bytes je Pixel als info().max_color_bytes_per_sample");
    return nhal_status_ok();
}

/* Farbziele, Tiefe und Pipeline-Zustand einer Render- oder Mesh-Pipeline. */
static inline nhal_status nhal_gfx_check_targets(uint32_t color_count, const nhal_gfx_color_target* colors,
                                                 nhal_gfx_format depth, const char* fragment, bool depth_test,
                                                 nhal_gfx_compare compare, uint32_t sample_count,
                                                 nhal_gfx_pass_shape* out) {
    if (color_count > NHAL_GFX_MAX_COLOR_TARGETS)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mehr als NHAL_GFX_MAX_COLOR_TARGETS Farbziele");
    if (color_count && !fragment) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Farbziele ohne fragment_entry");
    for (uint32_t i = 0; i < color_count; ++i) {
        if (!nhal_gfx_is_color(colors[i].format))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Farbziel ohne gültiges Farbformat");
        if (colors[i].blend > NHAL_GFX_BLEND_ADD)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Blend-Art");
        if (colors[i].write_mask > NHAL_GFX_WRITE_ALL)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Schreibmaske");
    }
    if (depth != NHAL_GFX_FORMAT_NONE && !nhal_gfx_is_depth(depth))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "depth_format muss NONE oder ein Tiefenformat sein");
    if (!color_count && depth == NHAL_GFX_FORMAT_NONE)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pipeline ohne Farb- und Tiefenziel");
    if (depth_test && compare > NHAL_GFX_COMPARE_NEVER)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Tiefenvergleich");
    if (sample_count > 1u && sample_count != 4u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "sample_count: 1 oder 4");
    memset(out, 0, sizeof *out);
    out->color_count = color_count;
    for (uint32_t i = 0; i < color_count; ++i) out->colors[i] = colors[i].format;
    out->depth = depth;
    out->samples = nhal_gfx_samples(sample_count);
    return nhal_status_ok();
}

/* Stencil und Depth-Bias einer Render-Pipeline. */
static inline nhal_status nhal_gfx_check_stencil_bias(const nhal_gfx_render_pipeline_desc* d) {
    if (d->stencil_test) {
        if (!nhal_gfx_has_stencil(d->depth_format))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "stencil_test braucht depth_format DEPTH24_STENCIL8");
        const nhal_gfx_stencil_face* f[2] = { &d->stencil_front, &d->stencil_back };
        for (int i = 0; i < 2; ++i) {
            if (f[i]->compare > NHAL_GFX_COMPARE_NEVER || f[i]->fail_op > NHAL_GFX_STENCIL_DECREMENT_WRAP ||
                f[i]->depth_fail_op > NHAL_GFX_STENCIL_DECREMENT_WRAP || f[i]->pass_op > NHAL_GFX_STENCIL_DECREMENT_WRAP)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Stencil-Vergleich oder -Operation");
        }
        if (d->stencil_read_mask > 0xFFu || d->stencil_write_mask > 0xFFu)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Stencil-Masken: höchstens 0xFF");
    }
    if ((d->depth_bias || d->depth_bias_slope != 0.0f || d->depth_bias_clamp != 0.0f)) {
        if (d->depth_format == NHAL_GFX_FORMAT_NONE)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Depth-Bias ohne depth_format");
        if (d->topology != NHAL_GFX_TRIANGLES && d->topology != NHAL_GFX_TRIANGLE_STRIP)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Depth-Bias nur für Dreiecke");
    }
    return nhal_status_ok();
}

static inline uint32_t nhal_gfx_stencil_mask(uint32_t m) { return m ? m : 0xFFu; }

/* Alle Bindungen einer Pipeline: Slot-Bindungen (Gruppe 0) und Gruppen-Layouts. */
typedef struct nhal_gfx_pipeline_layout {
    nhal_gfx_layout slots;
    nhal_gfx_layout groups[NHAL_GFX_MAX_GROUPS];
    uint32_t group_mask; /* Bit g: groups[g] wird benutzt */
    uint32_t constants_size;
} nhal_gfx_pipeline_layout;

/* groups[g] zeigt auf das Layout der Gruppe g oder ist NULL. */
static inline nhal_status nhal_gfx_make_pipeline_layout(const nhal_gfx_binding_desc* bindings, uint32_t binding_count,
                                                        const nhal_gfx_layout* const groups[NHAL_GFX_MAX_GROUPS],
                                                        uint32_t constants_size, uint32_t allowed_stages,
                                                        const char* stage_error, nhal_gfx_pipeline_layout* out) {
    memset(out, 0, sizeof *out);
    nhal_status s = nhal_gfx_copy_layout(bindings, binding_count, &out->slots);
    if (s.code) return s;
    if (binding_count && groups[0])
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Slot-Bindungen belegen Gruppe 0 – groups[0] muss NULL sein");
    if (constants_size % 4u || constants_size > NHAL_GFX_MAX_CONSTANTS)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "constants_size: Vielfaches von 4, höchstens 128");
    out->constants_size = constants_size;
    uint32_t used = 0;
    for (uint32_t g = 0; g <= NHAL_GFX_MAX_GROUPS; ++g) {
        const nhal_gfx_layout* l = g == NHAL_GFX_MAX_GROUPS ? &out->slots : groups[g];
        if (!l) continue;
        if (g < NHAL_GFX_MAX_GROUPS) {
            out->groups[g] = *l;
            out->group_mask |= 1u << g;
        }
        for (uint32_t i = 0; i < l->count; ++i) {
            const uint32_t bit = 1u << l->bindings[i].slot;
            if (used & bit)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Slot kommt in der Pipeline doppelt vor (über alle Gruppen)");
            used |= bit;
            if (l->bindings[i].stages & ~allowed_stages) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, stage_error);
        }
    }
    return nhal_status_ok();
}
/* Vor draw/dispatch: Passt das Gebundene zur Pipeline? */
static inline nhal_status nhal_gfx_check_bound(const nhal_gfx_layout* l, const nhal_gfx_slot* slots) {
    for (uint32_t i = 0; i < l->count; ++i) {
        const nhal_gfx_binding_desc* b = &l->bindings[i];
        const nhal_gfx_slot* s = &slots[b->slot];
        switch (b->kind) {
        case NHAL_GFX_BIND_UNIFORM_BUFFER:
            if (s->kind != NHAL_GFX_SLOT_BUFFER || !(s->usage & NHAL_GFX_BUFFER_UNIFORM))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Uniform-Slot ohne Puffer mit Usage UNIFORM");
            if (s->offset % NHAL_GFX_UNIFORM_ALIGN)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Uniform-Offset muss ein Vielfaches von 256 sein");
            break;
        case NHAL_GFX_BIND_STORAGE_BUFFER:
        case NHAL_GFX_BIND_READ_STORAGE_BUFFER:
            if (s->kind != NHAL_GFX_SLOT_BUFFER || !(s->usage & NHAL_GFX_BUFFER_STORAGE))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Storage-Slot ohne Puffer mit Usage STORAGE");
            if (s->offset % NHAL_GFX_STORAGE_ALIGN)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Storage-Offset muss ein Vielfaches von 256 sein");
            break;
        case NHAL_GFX_BIND_SAMPLED_TEXTURE:
            if (s->kind != NHAL_GFX_SLOT_TEXTURE || !(s->usage & NHAL_GFX_TEXTURE_SAMPLED) || nhal_gfx_is_depth(s->format))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur-Slot ohne Farbtextur mit Usage SAMPLED");
            if (s->dimension != b->dimension)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur-Slot: Dimension der View passt nicht zur Bindung");
            break;
        case NHAL_GFX_BIND_DEPTH_TEXTURE:
            if (s->kind != NHAL_GFX_SLOT_TEXTURE || !(s->usage & NHAL_GFX_TEXTURE_SAMPLED) || !nhal_gfx_is_depth(s->format))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Tiefen-Slot ohne Tiefentextur mit Usage SAMPLED");
            if (s->dimension != b->dimension)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Tiefen-Slot: Dimension der View passt nicht zur Bindung");
            break;
        case NHAL_GFX_BIND_STORAGE_TEXTURE:
            if (s->kind != NHAL_GFX_SLOT_TEXTURE || !(s->usage & NHAL_GFX_TEXTURE_STORAGE) ||
                s->format != b->storage_format)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT,
                                         "Storage-Textur-Slot ohne Textur mit Usage STORAGE im passenden Format");
            if (s->dimension != NHAL_GFX_DIM_2D || s->mip_count != 1u)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Storage-Textur: genau eine Stufe eines Layers (View)");
            break;
        case NHAL_GFX_BIND_SAMPLER:
            if (s->kind != NHAL_GFX_SLOT_SAMPLER || s->compare)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Sampler-Slot ohne Sampler (oder mit Vergleichs-Sampler)");
            break;
        case NHAL_GFX_BIND_COMPARISON_SAMPLER:
            if (s->kind != NHAL_GFX_SLOT_SAMPLER || !s->compare)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vergleichs-Slot ohne Sampler mit compare_enable");
            break;
        case NHAL_GFX_BIND_ACCELERATION_STRUCTURE:
            if (s->kind != NHAL_GFX_SLOT_ACCEL)
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "TLAS-Slot ohne TLAS (gfx.raytracing pass_set_tlas)");
            break;
        }
    }
    return nhal_status_ok();
}

/* Gruppe anlegen: Das Backend trägt jede Ressource in slots[] ein (Art, Usage,
 * Format, Offset); hier wird geprüft, dass Einträge und Layout zusammenpassen. */
static inline nhal_status nhal_gfx_check_group(const nhal_gfx_layout* l, const nhal_gfx_group_entry* e, uint32_t n,
                                               const nhal_gfx_slot* slots) {
    for (uint32_t k = 0; k < l->count; ++k) {
        if (l->bindings[k].kind == NHAL_GFX_BIND_ACCELERATION_STRUCTURE)
            return nhal_status_error(NHAL_ERR_UNSUPPORTED, "TLAS gibt es nur als Slot-Bindung, nicht in Gruppen");
    }
    if (n != l->count) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gruppe braucht genau einen Eintrag pro Bindung");
    if (n && !e) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "entries ist NULL");
    uint32_t seen = 0;
    for (uint32_t i = 0; i < n; ++i) {
        bool in_layout = false;
        for (uint32_t k = 0; k < l->count; ++k) in_layout |= l->bindings[k].slot == e[i].slot;
        if (e[i].slot >= NHAL_GFX_MAX_BINDINGS || !in_layout || (seen & (1u << e[i].slot)))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gruppen-Eintrag mit fremdem oder doppeltem Slot");
        seen |= 1u << e[i].slot;
    }
    return nhal_gfx_check_bound(l, slots);
}

/* Vor draw/dispatch: Gruppen und Push-Konstanten passen zur Pipeline? */
static inline nhal_status nhal_gfx_check_groups_bound(const nhal_gfx_pipeline_layout* pl,
                                                      const nhal_gfx_layout* const bound[NHAL_GFX_MAX_GROUPS],
                                                      uint32_t constants_set) {
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) {
        if (!(pl->group_mask & (1u << g))) continue;
        if (!bound[g]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pipeline braucht eine Gruppe, die nicht gesetzt ist");
        if (!nhal_gfx_layout_equal(bound[g], &pl->groups[g]))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gesetzte Gruppe hat ein anderes Layout als die Pipeline");
    }
    if (constants_set < pl->constants_size)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Push-Konstanten fehlen oder sind kürzer als constants_size");
    return nhal_status_ok();
}

/* Was ein Backend über eine Textur weiß – für die Prüfung eines Render-Passes. */
typedef struct nhal_gfx_tex_info {
    bool present;
    uint32_t width, height, samples, usage; /* Größe der ersten Stufe der View */
    nhal_gfx_format format;
    bool single; /* genau eine Stufe und ein Layer */
} nhal_gfx_tex_info;

static inline nhal_gfx_tex_info nhal_gfx_tex_info_of(const nhal_gfx_sub* sub, uint32_t samples, uint32_t usage,
                                                     nhal_gfx_format format) {
    nhal_gfx_tex_info t;
    t.present = true;
    t.width = nhal_gfx_mip_size(sub->width0, sub->base_mip);
    t.height = nhal_gfx_mip_size(sub->height0, sub->base_mip);
    t.samples = samples;
    t.usage = usage;
    t.format = format;
    t.single = sub->mip_count == 1u && sub->layer_count == 1u;
    return t;
}

/* Prüft die Ziele eines Render-Passes; out bekommt Form und Größe. */
static inline nhal_status nhal_gfx_check_render_pass(const nhal_gfx_render_pass_desc* d,
                                                     const nhal_gfx_tex_info color[NHAL_GFX_MAX_COLOR_TARGETS],
                                                     const nhal_gfx_tex_info resolve[NHAL_GFX_MAX_COLOR_TARGETS],
                                                     const nhal_gfx_tex_info* depth, nhal_gfx_pass_shape* out,
                                                     uint32_t* width, uint32_t* height) {
    if (!d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Render-Pass ohne Beschreibung");
    if (d->color_count > NHAL_GFX_MAX_COLOR_TARGETS)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mehr als NHAL_GFX_MAX_COLOR_TARGETS Farbziele");
    if (!d->color_count && !depth->present) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Render-Pass ohne Ziel");
    memset(out, 0, sizeof *out);
    uint32_t w = 0, h = 0, samples = 0;
    for (uint32_t i = 0; i <= d->color_count; ++i) {
        const nhal_gfx_tex_info* t = i < d->color_count ? &color[i] : depth;
        if (!t->present) {
            if (i < d->color_count) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Farbziel ohne Textur");
            continue;
        }
        const bool is_depth = i == d->color_count;
        if (!(t->usage & NHAL_GFX_TEXTURE_RENDER_TARGET) || nhal_gfx_is_depth(t->format) != is_depth)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel braucht Usage RENDER_TARGET und das passende Format");
        if (!t->single)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel braucht genau eine Stufe und einen Layer (View)");
        if (!w) {
            w = t->width;
            h = t->height;
            samples = t->samples;
        } else if (t->width != w || t->height != h) {
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziele des Passes sind verschieden groß");
        } else if (t->samples != samples) {
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziele des Passes haben verschiedene sample_count");
        }
        if (!is_depth) out->colors[i] = t->format;
    }
    for (uint32_t i = 0; i < d->color_count; ++i) {
        const nhal_gfx_tex_info* r = &resolve[i];
        if (!r->present) continue;
        if (samples == 1u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "resolve nur bei MSAA-Zielen");
        if (r->samples != 1u || !(r->usage & NHAL_GFX_TEXTURE_RENDER_TARGET) || r->format != color[i].format ||
            r->width != w || r->height != h || !r->single)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT,
                                     "resolve braucht eine RENDER_TARGET-Textur ohne MSAA, gleich groß, gleiches Format");
    }
    out->color_count = d->color_count;
    out->depth = depth->present ? depth->format : NHAL_GFX_FORMAT_NONE;
    out->samples = samples;
    *width = w;
    *height = h;
    return nhal_status_ok();
}

/* Tiefen-/Stencil-Resolve des Passes; support = depth_resolve_support() des Backends. */
static inline nhal_status nhal_gfx_check_depth_resolve(const nhal_gfx_render_pass_desc* d, const nhal_gfx_tex_info* depth,
                                                       const nhal_gfx_tex_info* res, uint32_t support) {
    const nhal_gfx_resolve_mode dm = d->depth_resolve_mode, sm = d->stencil_resolve_mode;
    if ((unsigned)dm > NHAL_GFX_RESOLVE_MAX || (unsigned)sm > NHAL_GFX_RESOLVE_MAX)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Resolve-Modus");
    if (!res->present) {
        if (dm || sm) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Resolve-Modus ohne depth_resolve");
        return nhal_status_ok();
    }
    if (!support) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Tiefen-Resolve gibt es hier nicht (depth_resolve_support)");
    if (!depth->present || depth->samples <= 1u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "depth_resolve nur bei MSAA-Tiefe");
    if (res->samples != 1u || !(res->usage & NHAL_GFX_TEXTURE_RENDER_TARGET) || res->format != depth->format ||
        res->width != depth->width || res->height != depth->height || !res->single)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT,
                                 "depth_resolve braucht eine RENDER_TARGET-Textur ohne MSAA, gleich groß, gleiches Format");
    const bool stencil = nhal_gfx_has_stencil(depth->format);
    if (sm && !stencil) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "stencil_resolve_mode ohne Stencil-Format");
    if (!dm && !sm) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "depth_resolve ohne Modus");
    if ((dm && !(support & NHAL_GFX_DEPTH_RESOLVE(dm))) || (sm && !(support & NHAL_GFX_STENCIL_RESOLVE(sm))))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Resolve-Modus hier nicht vorhanden (depth_resolve_support)");
    if (stencil && dm != sm && !(support & NHAL_GFX_RESOLVE_INDEPENDENT))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Tiefe und Stencil brauchen hier denselben Modus");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_check_query_set_desc(const nhal_gfx_query_set_desc* d, bool timestamps) {
    if (!d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Beschreibung fehlt");
    if (d->type != NHAL_GFX_QUERY_OCCLUSION && d->type != NHAL_GFX_QUERY_TIMESTAMP)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Abfrageart");
    if (!d->count || d->count > NHAL_GFX_MAX_QUERIES)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "count: 1..NHAL_GFX_MAX_QUERIES");
    if (d->type == NHAL_GFX_QUERY_TIMESTAMP && !timestamps)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Zeitstempel-Abfragen gibt es hier nicht (info().timestamp_queries)");
    return nhal_status_ok();
}

/* set_desc: Beschreibung des Sets aus pass_timestamps (oder NULL ohne Set). */
static inline nhal_status nhal_gfx_check_timestamps(const nhal_gfx_pass_timestamps* t,
                                                    const nhal_gfx_query_set_desc* set_desc) {
    if (!t->set) return nhal_status_ok();
    if (set_desc->type != NHAL_GFX_QUERY_TIMESTAMP)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "timestamps braucht ein TIMESTAMP-Set");
    if (t->begin_index >= set_desc->count || t->end_index >= set_desc->count || t->begin_index == t->end_index)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zeitstempel-Index außerhalb des Sets oder doppelt");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_check_resolve(const nhal_gfx_query_set_desc* set, uint32_t first, uint32_t count,
                                                 uint64_t dst_size, uint32_t dst_usage, uint64_t dst_offset) {
    if (!count || first >= set->count || count > set->count - first)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Abfragebereich außerhalb des Sets");
    if (!(dst_usage & NHAL_GFX_BUFFER_QUERY_RESOLVE))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel braucht Usage QUERY_RESOLVE");
    if (dst_offset % 256u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel-Offset muss ein Vielfaches von 256 sein");
    if (dst_offset > dst_size || (uint64_t)count * 8u > dst_size - dst_offset)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zielpuffer zu klein");
    return nhal_status_ok();
}

/* bytes: 16 (draw), 20 (draw_indexed), 12 (dispatch). */
static inline nhal_status nhal_gfx_check_indirect(uint64_t size, uint32_t usage, uint64_t offset, uint64_t bytes) {
    if (!(usage & NHAL_GFX_BUFFER_INDIRECT))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Indirect braucht einen Puffer mit Usage INDIRECT");
    if (offset % 4u || offset > size || bytes > size - offset)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Indirect-Offset ungültig oder Puffer zu klein");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_check_scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t tw,
                                                 uint32_t th) {
    if ((uint64_t)x + w > tw || (uint64_t)y + h > th)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Scissor liegt nicht im Ziel");
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_check_constants(const void* data, uint32_t size) {
    if (!data || !size || size % 4u || size > NHAL_GFX_MAX_CONSTANTS)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Push-Konstanten: Daten fehlen oder Größe nicht 4..128 in 4er-Schritten");
    return nhal_status_ok();
}

/* ── Fences ── Ein Fence merkt sich die Seriennummer der Liste, an der er hing. */
struct nhal_gfx_fence {
    uint64_t serial; /* 0 = nie abgeschickt */
};

typedef struct nhal_gfx_fence_list {
    nhal_gfx_fence* fences[NHAL_GFX_MAX_FENCES];
    uint32_t count;
} nhal_gfx_fence_list;

/* false = schon NHAL_GFX_MAX_FENCES an der Liste. */
static inline bool nhal_gfx_fence_add(nhal_gfx_fence_list* l, nhal_gfx_fence* f) {
    if (l->count >= NHAL_GFX_MAX_FENCES) return false;
    l->fences[l->count++] = f;
    return true;
}

/* Nach submit(): serial 0 = fehlgeschlagen (Fences bleiben unerreicht). */
static inline void nhal_gfx_fence_signal(nhal_gfx_fence_list* l, uint64_t serial) {
    for (uint32_t i = 0; i < l->count; ++i) l->fences[i]->serial = serial;
    l->count = 0;
}

static inline nhal_status nhal_gfx_fence_status(const nhal_gfx_fence* f, uint64_t completed) {
    if (!f || !f->serial) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Fence hing an keiner abgeschickten Liste");
    return completed >= f->serial ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Fence noch nicht erreicht");
}

/* ── Gruppen-Pools ── Der Pool merkt sich seine Gruppen; das Backend gibt sie frei. */
struct nhal_gfx_group_pool {
    uint32_t capacity, count;
    nhal_gfx_group** groups;
};

static inline nhal_status nhal_gfx_pool_create(const nhal_allocator* a, const nhal_gfx_group_pool_desc* d,
                                               nhal_gfx_group_pool** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!d || !d->max_groups || d->max_groups > 65536u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "max_groups: 1..65536");
    nhal_gfx_group_pool* p = (nhal_gfx_group_pool*)a->alloc(a->user, sizeof *p, _Alignof(nhal_gfx_group_pool));
    nhal_gfx_group** g = (nhal_gfx_group**)a->alloc(a->user, d->max_groups * sizeof *g, _Alignof(nhal_gfx_group*));
    if (!p || !g) {
        if (p) a->free(a->user, p, sizeof *p);
        if (g) a->free(a->user, g, d->max_groups * sizeof *g);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Gruppen-Pool");
    }
    p->capacity = d->max_groups;
    p->count = 0;
    p->groups = g;
    *out = p;
    return nhal_status_ok();
}

static inline nhal_status nhal_gfx_pool_room(const nhal_gfx_group_pool* p) {
    if (p && p->count >= p->capacity) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Gruppen-Pool ist voll");
    return nhal_status_ok();
}

static inline void nhal_gfx_pool_add(nhal_gfx_group_pool* p, nhal_gfx_group* g) { p->groups[p->count++] = g; }

/* Gibt alle Gruppen über free_group frei (das Backend-Freigeben ohne Pool-Prüfung). */
static inline void nhal_gfx_pool_reset(nhal_gfx_group_pool* p, void (*free_group)(nhal_gfx_group*)) {
    if (!p) return;
    for (uint32_t i = 0; i < p->count; ++i) free_group(p->groups[i]);
    p->count = 0;
}

static inline void nhal_gfx_pool_destroy(const nhal_allocator* a, nhal_gfx_group_pool* p,
                                         void (*free_group)(nhal_gfx_group*)) {
    if (!p) return;
    nhal_gfx_pool_reset(p, free_group);
    a->free(a->user, p->groups, p->capacity * sizeof *p->groups);
    a->free(a->user, p, sizeof *p);
}

/* Kleiner Ring für asynchrone Fehlermeldungen (ohne Sperre – die setzt das Backend). */
#define NHAL_GFX_ERROR_RING 8u
#define NHAL_GFX_ERROR_LEN 256u

typedef struct nhal_gfx_error_ring {
    char text[NHAL_GFX_ERROR_RING][NHAL_GFX_ERROR_LEN];
    uint32_t head, count;
} nhal_gfx_error_ring;

static inline void nhal_gfx_error_push(nhal_gfx_error_ring* r, const char* msg) {
    uint32_t idx;
    if (r->count == NHAL_GFX_ERROR_RING) { /* voll: älteste verwerfen */
        idx = r->head;
        r->head = (r->head + 1u) % NHAL_GFX_ERROR_RING;
    } else {
        idx = (r->head + r->count) % NHAL_GFX_ERROR_RING;
        ++r->count;
    }
    snprintf(r->text[idx], NHAL_GFX_ERROR_LEN, "%s", msg ? msg : "?"); /* kürzt, immer mit Abschluss */
}

static inline bool nhal_gfx_error_take(nhal_gfx_error_ring* r, char* buf, size_t cap) {
    if (!r->count) return false;
    if (buf && cap) {
        strncpy(buf, r->text[r->head], cap - 1u);
        buf[cap - 1u] = '\0';
    }
    r->head = (r->head + 1u) % NHAL_GFX_ERROR_RING;
    --r->count;
    return true;
}

#endif /* NHAL_BACKEND_GFX_VALIDATE_H */
