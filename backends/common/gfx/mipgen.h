/*
 * Mip-Stufen erzeugen (commands_generate_mipmaps) – gemeinsam für alle
 * gfx.device-Backends, nur über die eigenen Funktionen des Backends.
 *
 * Jede Stufe n entsteht aus Stufe n−1: Views auf beide (je ein Layer), ein
 * Render-Pass auf Stufe n, ein bildfüllendes Dreieck, das Stufe n−1 linear
 * abtastet. Pipelines gibt es je Farbformat einmal (Cache).
 */
#ifndef NHAL_BACKEND_GFX_MIPGEN_H
#define NHAL_BACKEND_GFX_MIPGEN_H

#include "common/gfx/validate.h"

/* Funktionen des Backends, die der Erzeuger braucht. */
typedef struct nhal_gfx_mipgen_ops {
    nhal_status (*shader_create)(const nhal_gfx_shader_desc*, nhal_gfx_shader**);
    void (*shader_destroy)(nhal_gfx_shader*);
    nhal_status (*sampler_create)(const nhal_gfx_sampler_desc*, nhal_gfx_sampler**);
    void (*sampler_destroy)(nhal_gfx_sampler*);
    nhal_status (*render_pipeline_create)(const nhal_gfx_render_pipeline_desc*, nhal_gfx_pipeline**);
    void (*pipeline_destroy)(nhal_gfx_pipeline*);
    nhal_status (*texture_view_create)(nhal_gfx_texture*, const nhal_gfx_view_desc*, nhal_gfx_texture**);
    void (*texture_destroy)(nhal_gfx_texture*);
    nhal_gfx_pass* (*render_pass_begin)(nhal_gfx_commands*, const nhal_gfx_render_pass_desc*);
    void (*pass_set_pipeline)(nhal_gfx_pass*, nhal_gfx_pipeline*);
    void (*pass_set_texture)(nhal_gfx_pass*, uint32_t, nhal_gfx_texture*);
    void (*pass_set_sampler)(nhal_gfx_pass*, uint32_t, nhal_gfx_sampler*);
    void (*pass_draw)(nhal_gfx_pass*, uint32_t, uint32_t, uint32_t, uint32_t);
    void (*pass_end)(nhal_gfx_pass*);
} nhal_gfx_mipgen_ops;

#define NHAL_GFX_MIPGEN_FORMATS 8u

typedef struct nhal_gfx_mipgen {
    nhal_gfx_shader* shader;
    nhal_gfx_sampler* sampler;
    nhal_gfx_format formats[NHAL_GFX_MIPGEN_FORMATS];
    nhal_gfx_pipeline* pipelines[NHAL_GFX_MIPGEN_FORMATS];
} nhal_gfx_mipgen;

static const char* const nhal_gfx_mipgen_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct VOut { float4 pos [[position]]; float2 uv; };\n"
    "vertex VOut mip_vs(uint i [[vertex_id]]) {\n"
    "    float2 p = float2(float((i << 1) & 2), float(i & 2));\n"
    "    VOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); o.uv = float2(p.x, 1.0 - p.y); return o;\n"
    "}\n"
    "fragment float4 mip_fs(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(1)]]) {\n"
    "    return t.sample(s, in.uv);\n"
    "}\n";

static const char* const nhal_gfx_mipgen_wgsl =
    "@group(0) @binding(0) var t: texture_2d<f32>;\n"
    "@group(0) @binding(1) var s: sampler;\n"
    "struct VOut { @builtin(position) pos: vec4<f32>, @location(0) uv: vec2<f32> };\n"
    "@vertex fn mip_vs(@builtin(vertex_index) i: u32) -> VOut {\n"
    "    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));\n"
    "    var o: VOut; o.pos = vec4<f32>(p * 2.0 - 1.0, 0.0, 1.0); o.uv = vec2<f32>(p.x, 1.0 - p.y); return o;\n"
    "}\n"
    "@fragment fn mip_fs(v: VOut) -> @location(0) vec4<f32> { return textureSample(t, s, v.uv); }\n";

static const char* const nhal_gfx_mipgen_hlsl =
    "Texture2D t : register(t0);\n"
    "SamplerState s : register(s1);\n"
    "struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VOut mip_vs(uint i : SV_VertexID) {\n"
    "    float2 p = float2(float((i << 1) & 2), float(i & 2));\n"
    "    VOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); o.uv = float2(p.x, 1.0 - p.y); return o;\n"
    "}\n"
    "float4 mip_fs(VOut v) : SV_Target { return t.Sample(s, v.uv); }\n";

static const char* const nhal_gfx_mipgen_glsl =
    "#ifdef NHAL_ENTRY_mip_vs\n"
    "layout(location = 0) out vec2 uv;\n"
    "void mip_vs() {\n"
    "    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); uv = vec2(p.x, 1.0 - p.y);\n"
    "}\n"
    "#endif\n"
    "#ifdef NHAL_ENTRY_mip_fs\n"
    "layout(set = 0, binding = 0) uniform texture2D t;\n"
    "layout(set = 0, binding = 1) uniform sampler s;\n"
    "layout(location = 0) in vec2 uv;\n"
    "layout(location = 0) out vec4 o;\n"
    "void mip_fs() { o = texture(sampler2D(t, s), uv); }\n"
    "#endif\n";

static nhal_status nhal_gfx_mipgen_pipeline(nhal_gfx_mipgen* m, const nhal_gfx_mipgen_ops* ops, nhal_gfx_format f,
                                           nhal_gfx_pipeline** out) {
    for (uint32_t i = 0; i < NHAL_GFX_MIPGEN_FORMATS; ++i) {
        if (m->pipelines[i] && m->formats[i] == f) {
            *out = m->pipelines[i];
            return nhal_status_ok();
        }
    }
    nhal_status s = nhal_status_ok();
    if (!m->shader) {
        const nhal_gfx_shader_desc sd = { nhal_gfx_mipgen_msl, nhal_gfx_mipgen_wgsl, nhal_gfx_mipgen_hlsl, NULL, 0,
                                          nhal_gfx_mipgen_glsl };
        if ((s = ops->shader_create(&sd, &m->shader)).code) return s;
    }
    if (!m->sampler) {
        nhal_gfx_sampler_desc smp;
        memset(&smp, 0, sizeof smp);
        smp.filter = NHAL_GFX_FILTER_LINEAR;
        if ((s = ops->sampler_create(&smp, &m->sampler)).code) return s;
    }
    nhal_gfx_binding_desc b[2];
    memset(b, 0, sizeof b);
    b[0].slot = 0;
    b[0].kind = NHAL_GFX_BIND_SAMPLED_TEXTURE;
    b[0].stages = NHAL_GFX_STAGE_FRAGMENT;
    b[0].dimension = NHAL_GFX_DIM_2D;
    b[1].slot = 1;
    b[1].kind = NHAL_GFX_BIND_SAMPLER;
    b[1].stages = NHAL_GFX_STAGE_FRAGMENT;
    nhal_gfx_render_pipeline_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.shader = m->shader;
    rp.vertex_entry = "mip_vs";
    rp.fragment_entry = "mip_fs";
    rp.binding_count = 2;
    rp.bindings = b;
    rp.color_count = 1;
    rp.colors[0].format = f;
    nhal_gfx_pipeline* p = NULL;
    if ((s = ops->render_pipeline_create(&rp, &p)).code) return s;
    uint32_t slot = 0;
    for (uint32_t i = 0; i < NHAL_GFX_MIPGEN_FORMATS; ++i) {
        if (!m->pipelines[i]) {
            slot = i;
            break;
        }
        slot = i; /* voll: den letzten ersetzen */
    }
    if (m->pipelines[slot]) ops->pipeline_destroy(m->pipelines[slot]);
    m->pipelines[slot] = p;
    m->formats[slot] = f;
    *out = p;
    return nhal_status_ok();
}

/* Erzeugt Stufen 1.. aus Stufe 0 für alle Layer. Fehler meldet der Aufrufer in die Liste. */
static nhal_status nhal_gfx_mipgen_run(nhal_gfx_mipgen* m, const nhal_gfx_mipgen_ops* ops, nhal_gfx_commands* c,
                                       nhal_gfx_texture* t, const nhal_gfx_sub* sub, nhal_gfx_format format,
                                       uint32_t usage, uint32_t samples) {
    if (sub->view || !sub->mips) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mip-Stufen nur für Texturen, nicht für Views");
    if (!nhal_gfx_is_color(format) || samples > 1u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mip-Stufen nur für Farbtexturen ohne MSAA");
    if ((usage & (NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_RENDER_TARGET)) !=
        (NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_RENDER_TARGET))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Mip-Stufen erzeugen braucht Usage SAMPLED und RENDER_TARGET");
    if (sub->mips < 2u) return nhal_status_ok();
    nhal_gfx_pipeline* pl = NULL;
    nhal_status s = nhal_gfx_mipgen_pipeline(m, ops, format, &pl);
    if (s.code) return s;
    for (uint32_t layer = 0; layer < sub->layers; ++layer) {
        for (uint32_t mip = 1; mip < sub->mips; ++mip) {
            nhal_gfx_texture *src = NULL, *dst = NULL;
            const nhal_gfx_view_desc vs = { NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D, mip - 1u, 1, layer, 1 };
            const nhal_gfx_view_desc vd = { NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D, mip, 1, layer, 1 };
            if ((s = ops->texture_view_create(t, &vs, &src)).code) return s;
            if ((s = ops->texture_view_create(t, &vd, &dst)).code) {
                ops->texture_destroy(src);
                return s;
            }
            nhal_gfx_render_pass_desc rp;
            memset(&rp, 0, sizeof rp);
            rp.color_count = 1;
            rp.colors[0].texture = dst;
            rp.colors[0].load = NHAL_GFX_LOAD_CLEAR;
            nhal_gfx_pass* p = ops->render_pass_begin(c, &rp);
            if (p) {
                ops->pass_set_pipeline(p, pl);
                ops->pass_set_texture(p, 0, src);
                ops->pass_set_sampler(p, 1, m->sampler);
                ops->pass_draw(p, 3, 1, 0, 0);
                ops->pass_end(p);
            }
            /* Die Backends geben Views erst frei, wenn die GPU fertig ist. */
            ops->texture_destroy(src);
            ops->texture_destroy(dst);
            if (!p) return nhal_status_ok(); /* Fehler steht schon in der Liste */
        }
    }
    return nhal_status_ok();
}

static void nhal_gfx_mipgen_free(nhal_gfx_mipgen* m, const nhal_gfx_mipgen_ops* ops) {
    for (uint32_t i = 0; i < NHAL_GFX_MIPGEN_FORMATS; ++i) {
        if (m->pipelines[i]) ops->pipeline_destroy(m->pipelines[i]);
    }
    if (m->sampler) ops->sampler_destroy(m->sampler);
    if (m->shader) ops->shader_destroy(m->shader);
    memset(m, 0, sizeof *m);
}

#endif /* NHAL_BACKEND_GFX_MIPGEN_H */
