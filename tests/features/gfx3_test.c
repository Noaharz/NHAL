/*
 * gfx.device v2, Erweiterungen: Mip-Stufen, Array-Layer und Cubemaps
 * (texture_write_level, Views als Bindung, Render-Ziel und Kopierquelle),
 * sRGB-View, Stencil, Tiefentextur mit Vergleichs-Sampler und Depth-Bias,
 * manuelle Barrieren im Compute-Pass, Fences und Gruppen-Pools, anisotrope
 * Filterung (Stufe 0 weiß, alle anderen schwarz; Abtasten mit Gradienten
 * 8:1 – isotrop landet es auf Stufe 3, anisotrop nahe Stufe 0), Resolve von
 * MSAA-Tiefe und -Stencil (Kante mitten durch Spalte 4: MIN sieht die
 * Fläche, MAX den Hintergrund; geprüft über Tiefen- und Stencil-Test). Dazu die
 * Prüfungen, die vor der GPU greifen. Alles wird zurückgelesen und geprüft.
 *
 * Zustandsmaschine wie gfx2_test, weil im Browser Gerät, Lesen und
 * Fortschritt erst in der Ereignisschleife ankommen.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx/device.h"
#include "check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

/* ── Shader ────────────────────────────────────────────────────────────── */

/* Render: band zeichnet ein Rechteck x0..x1 (NDC) über die volle Höhe in Tiefe z. */
static const char* k_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct P { float4 color; float4 rect; };\n"
    "struct VOut { float4 pos [[position]]; };\n"
    "constant float2 kq[6] = { float2(0, 0), float2(1, 0), float2(1, 1), float2(0, 0), float2(1, 1), float2(0, 1) };\n"
    "vertex VOut band(uint i [[vertex_id]], constant P& p [[buffer(30)]]) {\n"
    "    float2 c = kq[i]; VOut o;\n"
    "    o.pos = float4(mix(p.rect.x, p.rect.y, c.x), c.y * 2.0 - 1.0, p.rect.z, 1.0); return o;\n"
    "}\n"
    "fragment float4 paint(constant P& p [[buffer(30)]]) { return p.color; }\n"
    "kernel void probe(texture2d_array<float> t [[texture(0)]], texturecube<float> cube [[texture(1)]],\n"
    "                  sampler s [[sampler(2)]], depth2d<float> d [[texture(3)]], sampler cs [[sampler(4)]],\n"
    "                  device float4* o [[buffer(5)]]) {\n"
    "    for (uint l = 0; l < 3; ++l) for (uint m = 0; m < 2; ++m) o[l * 2 + m] = t.read(uint2(0, 0), l, m);\n"
    "    float3 dirs[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1),\n"
    "                       float3(0, 0, -1) };\n"
    "    for (uint f = 0; f < 6; ++f) o[6 + f] = cube.sample(s, dirs[f], level(0));\n"
    "    o[12] = float4(d.sample_compare(cs, float2(0.25, 0.5), 0.5, level(0)));\n"
    "    o[13] = float4(d.sample_compare(cs, float2(0.75, 0.5), 0.5, level(0)));\n"
    "}\n"
    "kernel void fill(device float* b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = float(i + 1); }\n"
    "kernel void twice(device float* b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * 2.0; }\n";

static const char* k_wgsl_render =
    "struct P { color: vec4<f32>, rect: vec4<f32> };\n"
    "@group(3) @binding(0) var<uniform> p: P;\n"
    "@vertex fn band(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {\n"
    "    var k = array<vec2<f32>, 6>(vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 0.0), vec2<f32>(1.0, 1.0),\n"
    "                                vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 1.0), vec2<f32>(0.0, 1.0));\n"
    "    let c = k[i];\n"
    "    return vec4<f32>(mix(p.rect.x, p.rect.y, c.x), c.y * 2.0 - 1.0, p.rect.z, 1.0);\n"
    "}\n"
    "@fragment fn paint() -> @location(0) vec4<f32> { return p.color; }\n";

static const char* k_wgsl_compute =
    "@group(0) @binding(0) var t: texture_2d_array<f32>;\n"
    "@group(0) @binding(1) var cube: texture_cube<f32>;\n"
    "@group(0) @binding(2) var s: sampler;\n"
    "@group(0) @binding(3) var d: texture_depth_2d;\n"
    "@group(0) @binding(4) var cs: sampler_comparison;\n"
    "@group(0) @binding(5) var<storage, read_write> o: array<vec4<f32>>;\n"
    "@compute @workgroup_size(1) fn probe() {\n"
    "    for (var l = 0; l < 3; l++) { for (var m = 0; m < 2; m++) {\n"
    "        o[l * 2 + m] = textureLoad(t, vec2<i32>(0, 0), l, m); } }\n"
    "    var dirs = array<vec3<f32>, 6>(vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(-1.0, 0.0, 0.0), vec3<f32>(0.0, 1.0, 0.0),\n"
    "                                  vec3<f32>(0.0, -1.0, 0.0), vec3<f32>(0.0, 0.0, 1.0), vec3<f32>(0.0, 0.0, -1.0));\n"
    "    for (var f = 0; f < 6; f++) { o[6 + f] = textureSampleLevel(cube, s, dirs[f], 0.0); }\n"
    "    o[12] = vec4<f32>(textureSampleCompareLevel(d, cs, vec2<f32>(0.25, 0.5), 0.5));\n"
    "    o[13] = vec4<f32>(textureSampleCompareLevel(d, cs, vec2<f32>(0.75, 0.5), 0.5));\n"
    "}\n";

static const char* k_wgsl_barrier =
    "@group(0) @binding(0) var<storage, read_write> b: array<f32>;\n"
    "@compute @workgroup_size(64) fn fill(@builtin(global_invocation_id) id: vec3<u32>) { b[id.x] = f32(id.x + 1u); }\n"
    "@compute @workgroup_size(64) fn twice(@builtin(global_invocation_id) id: vec3<u32>) { b[id.x] = b[id.x] * 2.0; }\n";

static const char* k_hlsl_render =
    "cbuffer P : register(b0, space3) { float4 color; float4 rect; };\n"
    "static const float2 kq[6] = { float2(0, 0), float2(1, 0), float2(1, 1), float2(0, 0), float2(1, 1), float2(0, 1) };\n"
    "float4 band(uint i : SV_VertexID) : SV_Position {\n"
    "    float2 c = kq[i]; return float4(lerp(rect.x, rect.y, c.x), c.y * 2.0 - 1.0, rect.z, 1.0);\n"
    "}\n"
    "float4 paint() : SV_Target { return color; }\n";

static const char* k_hlsl_compute =
    "Texture2DArray<float4> t : register(t0, space0);\n"
    "TextureCube<float4> cube : register(t1, space0);\n"
    "SamplerState s : register(s2, space0);\n"
    "Texture2D<float> d : register(t3, space0);\n"
    "SamplerComparisonState cs : register(s4, space0);\n"
    "RWStructuredBuffer<float4> o : register(u5, space0);\n"
    "RWStructuredBuffer<float> b : register(u0, space0);\n"
    "#ifdef NHAL_ENTRY_probe\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void probe() {\n"
    "    for (int l = 0; l < 3; ++l) for (int m = 0; m < 2; ++m) o[l * 2 + m] = t.Load(int4(0, 0, l, m));\n"
    "    float3 dirs[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1),\n"
    "                       float3(0, 0, -1) };\n"
    "    for (int f = 0; f < 6; ++f) o[6 + f] = cube.SampleLevel(s, dirs[f], 0);\n"
    "    o[12] = d.SampleCmpLevelZero(cs, float2(0.25, 0.5), 0.5).xxxx;\n"
    "    o[13] = d.SampleCmpLevelZero(cs, float2(0.75, 0.5), 0.5).xxxx;\n"
    "}\n"
    "#endif\n"
    "#ifdef NHAL_ENTRY_fill\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void fill(uint3 id : SV_DispatchThreadID) { b[id.x] = float(id.x + 1); }\n"
    "#endif\n"
    "#ifdef NHAL_ENTRY_twice\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void twice(uint3 id : SV_DispatchThreadID) { b[id.x] = b[id.x] * 2.0; }\n"
    "#endif\n";

static const char* k_glsl_render =
    "layout(push_constant) uniform P { vec4 color; vec4 rect; } p;\n"
    "#ifdef NHAL_ENTRY_band\n"
    "const vec2 kq[6] = vec2[](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 0.0), vec2(1.0, 1.0),\n"
    "                          vec2(0.0, 1.0));\n"
    "void band() {\n"
    "    vec2 c = kq[gl_VertexIndex];\n"
    "    gl_Position = vec4(mix(p.rect.x, p.rect.y, c.x), c.y * 2.0 - 1.0, p.rect.z, 1.0);\n"
    "}\n"
    "#endif\n"
    "#ifdef NHAL_ENTRY_paint\n"
    "layout(location = 0) out vec4 o;\n"
    "void paint() { o = p.color; }\n"
    "#endif\n";

static const char* k_glsl_compute =
    "#ifdef NHAL_ENTRY_probe\n"
    "layout(set = 0, binding = 0) uniform texture2DArray t;\n"
    "layout(set = 0, binding = 1) uniform textureCube cube;\n"
    "layout(set = 0, binding = 2) uniform sampler s;\n"
    "layout(set = 0, binding = 3) uniform texture2D d;\n"
    "layout(set = 0, binding = 4) uniform samplerShadow cs;\n"
    "layout(set = 0, binding = 5) buffer O { vec4 o[]; };\n"
    "void probe() {\n"
    "    for (int l = 0; l < 3; ++l) for (int m = 0; m < 2; ++m)\n"
    "        o[l * 2 + m] = texelFetch(sampler2DArray(t, s), ivec3(0, 0, l), m);\n"
    "    vec3 dirs[6] = vec3[](vec3(1, 0, 0), vec3(-1, 0, 0), vec3(0, 1, 0), vec3(0, -1, 0), vec3(0, 0, 1),\n"
    "                          vec3(0, 0, -1));\n"
    "    for (int f = 0; f < 6; ++f) o[6 + f] = textureLod(samplerCube(cube, s), dirs[f], 0.0);\n"
    "    o[12] = vec4(textureLod(sampler2DShadow(d, cs), vec3(0.25, 0.5, 0.5), 0.0));\n"
    "    o[13] = vec4(textureLod(sampler2DShadow(d, cs), vec3(0.75, 0.5, 0.5), 0.0));\n"
    "}\n"
    "#else\n"
    "layout(set = 0, binding = 0) buffer B { float b[]; };\n"
    "#ifdef NHAL_ENTRY_fill\n"
    "void fill() { b[gl_GlobalInvocationID.x] = float(gl_GlobalInvocationID.x + 1); }\n"
    "#else\n"
    "void twice() { b[gl_GlobalInvocationID.x] = b[gl_GlobalInvocationID.x] * 2.0; }\n"
    "#endif\n"
    "#endif\n";

/* aniso: dieselbe Stelle mit Gradienten 8:1 einmal isotrop (s0), einmal anisotrop (s1); o[14], o[15]. */
static const char* k_msl_aniso =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "kernel void aniso(texture2d<float> t [[texture(0)]], sampler s0 [[sampler(1)]], sampler s1 [[sampler(2)]],\n"
    "                  device float4* o [[buffer(3)]]) {\n"
    "    float2 uv = float2(0.5, 0.5), dx = float2(0.125, 0.0), dy = float2(0.0, 1.0 / 64.0);\n"
    "    o[14] = t.sample(s0, uv, gradient2d(dx, dy));\n"
    "    o[15] = t.sample(s1, uv, gradient2d(dx, dy));\n"
    "}\n";
static const char* k_wgsl_aniso =
    "@group(0) @binding(0) var t: texture_2d<f32>;\n"
    "@group(0) @binding(1) var s0: sampler;\n"
    "@group(0) @binding(2) var s1: sampler;\n"
    "@group(0) @binding(3) var<storage, read_write> o: array<vec4<f32>>;\n"
    "@compute @workgroup_size(1) fn aniso() {\n"
    "    let uv = vec2<f32>(0.5, 0.5); let dx = vec2<f32>(0.125, 0.0); let dy = vec2<f32>(0.0, 1.0 / 64.0);\n"
    "    o[14] = textureSampleGrad(t, s0, uv, dx, dy);\n"
    "    o[15] = textureSampleGrad(t, s1, uv, dx, dy);\n"
    "}\n";
static const char* k_hlsl_aniso =
    "Texture2D<float4> t : register(t0, space0);\n"
    "SamplerState s0 : register(s1, space0);\n"
    "SamplerState s1 : register(s2, space0);\n"
    "RWStructuredBuffer<float4> o : register(u3, space0);\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void aniso() {\n"
    "    float2 uv = float2(0.5, 0.5), dx = float2(0.125, 0.0), dy = float2(0.0, 1.0 / 64.0);\n"
    "    o[14] = t.SampleGrad(s0, uv, dx, dy);\n"
    "    o[15] = t.SampleGrad(s1, uv, dx, dy);\n"
    "}\n";
static const char* k_glsl_aniso =
    "layout(set = 0, binding = 0) uniform texture2D t;\n"
    "layout(set = 0, binding = 1) uniform sampler s0;\n"
    "layout(set = 0, binding = 2) uniform sampler s1;\n"
    "layout(set = 0, binding = 3) buffer O { vec4 o[]; };\n"
    "void aniso() {\n"
    "    vec2 uv = vec2(0.5, 0.5), dx = vec2(0.125, 0.0), dy = vec2(0.0, 1.0 / 64.0);\n"
    "    o[14] = textureGrad(sampler2D(t, s0), uv, dx, dy);\n"
    "    o[15] = textureGrad(sampler2D(t, s1), uv, dx, dy);\n"
    "}\n";

/* ── Zustand ───────────────────────────────────────────────────────────── */

enum { ROW = 256, S = 16, NB = 64 };

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static nhal_gfx_info g_info;
static int g_step, g_frames, g_pending;
static bool g_finished;
static int g_rc;

static nhal_gfx_shader *g_rsh, *g_csh;
static nhal_gfx_pipeline *g_mark, *g_fill_pl, *g_shadow, *g_probe, *g_fill, *g_twice, *g_aniso;
static nhal_gfx_group_layout* g_blayout;
static nhal_gfx_group_pool* g_pool;
static nhal_gfx_group* g_bgroup;
static nhal_gfx_fence* g_fence;
static nhal_gfx_sampler *g_nearest, *g_cmp, *g_trilinear, *g_aniso16;
static nhal_gfx_texture* g_atex; /* 64×64, 7 Stufen: Stufe 0 weiß, Rest schwarz */
static nhal_gfx_texture *g_arr, *g_cube, *g_srgb, *g_color, *g_ds, *g_depth;
static nhal_gfx_texture *g_v_arr, *g_v_l1m1, *g_v_l2m1, *g_v_cube, *g_v_srgb;
static nhal_gfx_texture *g_mip, *g_v_mip1, *g_v_mip3; /* erzeugte Mip-Stufen */
static nhal_gfx_buffer *g_rb_mip1, *g_rb_mip3;
static uint8_t g_mip1_px[ROW * 4], g_mip3_px[ROW];
static nhal_gfx_buffer *g_out, *g_bbuf, *g_rb_l2m1, *g_rb_l1m1, *g_rb_srgb, *g_rb_color, *g_rb_out, *g_rb_b;

static uint8_t g_l2m1[ROW * 8], g_l1m1[ROW * 8], g_srgb_px[ROW * 4], g_color_px[ROW * S];
static float g_probe_out[64], g_b[NB];
/* Tiefen-/Stencil-Resolve (nur wenn depth_resolve_support() es kann). */
static uint32_t g_dres;
static nhal_gfx_resolve_mode g_dm, g_sm;
static nhal_gfx_texture *g_ms_ds, *g_rs_ds, *g_vd, *g_vs;
static nhal_gfx_pipeline *g_ms_mark, *g_dverify;
static nhal_gfx_buffer *g_rb_vd, *g_rb_vs;
static uint8_t g_vd_px[ROW * S], g_vs_px[ROW * S];

static void arr_color(uint32_t l, uint32_t m, uint8_t out[4]) {
    out[0] = (uint8_t)(20 + l * 80);
    out[1] = (uint8_t)(30 + m * 150);
    out[2] = (uint8_t)(7 * (l + 1));
    out[3] = 255;
}

static void face_color(uint32_t f, uint8_t out[4]) {
    out[0] = (uint8_t)(f * 40);
    out[1] = (uint8_t)(255 - f * 40);
    out[2] = 100;
    out[3] = 255;
}

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void drain_errors(void) {
    char msg[256];
    while (G->take_error(msg, sizeof msg)) {
        fprintf(stderr, "gfx3_test: GPU meldet: %s\n", msg);
        ++g_failures;
    }
}

static void finish(void) {
    if (G) {
        drain_errors();
        nhal_gfx_buffer* bufs[] = { g_out, g_bbuf, g_rb_l2m1, g_rb_l1m1, g_rb_srgb, g_rb_color, g_rb_out, g_rb_b };
        for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; ++i) G->buffer_destroy(bufs[i]);
        nhal_gfx_texture* views[] = { g_v_arr, g_v_l1m1, g_v_l2m1, g_v_cube, g_v_srgb, g_v_mip1, g_v_mip3 };
        for (size_t i = 0; i < sizeof views / sizeof views[0]; ++i) G->texture_destroy(views[i]);
        nhal_gfx_texture* texs[] = { g_arr, g_cube, g_srgb, g_color, g_ds, g_depth, g_mip, g_atex };
        G->buffer_destroy(g_rb_mip1);
        G->buffer_destroy(g_rb_mip3);
        for (size_t i = 0; i < sizeof texs / sizeof texs[0]; ++i) G->texture_destroy(texs[i]);
        G->group_pool_destroy(g_pool);
        G->group_layout_destroy(g_blayout);
        nhal_gfx_pipeline* pls[] = { g_mark, g_fill_pl, g_shadow, g_probe, g_fill, g_twice, g_aniso };
        for (size_t i = 0; i < sizeof pls / sizeof pls[0]; ++i) G->pipeline_destroy(pls[i]);
        G->sampler_destroy(g_nearest);
        G->sampler_destroy(g_cmp);
        G->sampler_destroy(g_trilinear);
        G->sampler_destroy(g_aniso16);
        G->fence_destroy(g_fence);
        G->texture_destroy(g_ms_ds);
        G->texture_destroy(g_rs_ds);
        G->texture_destroy(g_vd);
        G->texture_destroy(g_vs);
        G->buffer_destroy(g_rb_vd);
        G->buffer_destroy(g_rb_vs);
        G->pipeline_destroy(g_ms_mark);
        G->pipeline_destroy(g_dverify);
        G->shader_destroy(g_rsh);
        G->shader_destroy(g_csh);
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("gfx3_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

static nhal_gfx_buffer* make_buffer(uint64_t size, uint32_t usage) {
    nhal_gfx_buffer* b = NULL;
    const nhal_gfx_buffer_desc d = { size, usage };
    CHECK_OK(G->buffer_create(&d, NULL, &b));
    return b;
}

static nhal_gfx_texture* make_texture(const nhal_gfx_texture_desc* d) {
    nhal_gfx_texture* t = NULL;
    CHECK_OK(G->texture_create(d, &t));
    return t;
}

static nhal_gfx_texture* make_view(nhal_gfx_texture* t, nhal_gfx_format f, nhal_gfx_dimension dim, uint32_t mip,
                                   uint32_t mips, uint32_t layer, uint32_t layers) {
    nhal_gfx_texture* v = NULL;
    const nhal_gfx_view_desc d = { f, dim, mip, mips, layer, layers };
    if (t) CHECK_OK(G->texture_view_create(t, &d, &v));
    return v;
}

/* ── Aufbau ────────────────────────────────────────────────────────────── */

/* Modi wählen und alles für den Tiefen-/Stencil-Resolve anlegen. */
static void resolve_setup(void) {
    g_dres = G->struct_size >= sizeof *G ? G->depth_resolve_support() : 0u;
    if (!g_dres) return;
    const bool indep = (g_dres & NHAL_GFX_RESOLVE_INDEPENDENT) != 0;
    g_dm = (g_dres & NHAL_GFX_DEPTH_RESOLVE(NHAL_GFX_RESOLVE_MAX))   ? NHAL_GFX_RESOLVE_MAX
         : (g_dres & NHAL_GFX_DEPTH_RESOLVE(NHAL_GFX_RESOLVE_MIN))   ? NHAL_GFX_RESOLVE_MIN
         : (g_dres & NHAL_GFX_DEPTH_RESOLVE(NHAL_GFX_RESOLVE_SAMPLE0)) ? NHAL_GFX_RESOLVE_SAMPLE0
                                                                      : NHAL_GFX_RESOLVE_NONE;
    g_sm = (g_dres & NHAL_GFX_STENCIL_RESOLVE(NHAL_GFX_RESOLVE_SAMPLE0)) ? NHAL_GFX_RESOLVE_SAMPLE0
                                                                        : NHAL_GFX_RESOLVE_NONE;
    if (!indep) { /* gleicher Modus für beide */
        const nhal_gfx_resolve_mode m = NHAL_GFX_RESOLVE_SAMPLE0;
        const bool both = (g_dres & NHAL_GFX_DEPTH_RESOLVE(m)) && (g_dres & NHAL_GFX_STENCIL_RESOLVE(m));
        g_dm = g_sm = both ? m : NHAL_GFX_RESOLVE_NONE;
    }
    if (!g_dm) {
        g_dres = 0;
        return;
    }
    const uint32_t rt = NHAL_GFX_TEXTURE_RENDER_TARGET;
    const nhal_gfx_texture_desc ms = { S, S, NHAL_GFX_FORMAT_DEPTH24_STENCIL8, rt, 4, 1, 1, NHAL_GFX_DIM_2D };
    g_ms_ds = make_texture(&ms);
    const nhal_gfx_texture_desc rs = { S, S, NHAL_GFX_FORMAT_DEPTH24_STENCIL8, rt, 1, 1, 1, NHAL_GFX_DIM_2D };
    g_rs_ds = make_texture(&rs);
    const nhal_gfx_texture_desc vc = { S, S, NHAL_GFX_FORMAT_RGBA8_UNORM, rt | NHAL_GFX_TEXTURE_COPY_SRC, 1, 1, 1,
                                       NHAL_GFX_DIM_2D };
    g_vd = make_texture(&vc);
    g_vs = make_texture(&vc);
    g_rb_vd = make_buffer(ROW * S, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC);
    g_rb_vs = make_buffer(ROW * S, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC);

    nhal_gfx_render_pipeline_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.shader = g_rsh;
    rp.vertex_entry = "band";
    rp.constants_size = 32;
    rp.depth_format = NHAL_GFX_FORMAT_DEPTH24_STENCIL8;
    rp.sample_count = 4;
    rp.depth_test = true;
    rp.depth_write = true;
    rp.depth_compare = NHAL_GFX_COMPARE_ALWAYS;
    rp.stencil_test = true;
    const nhal_gfx_stencil_face mark = { NHAL_GFX_COMPARE_ALWAYS, NHAL_GFX_STENCIL_KEEP, NHAL_GFX_STENCIL_KEEP,
                                         NHAL_GFX_STENCIL_REPLACE };
    rp.stencil_front = rp.stencil_back = mark;
    CHECK_OK(G->render_pipeline_create(&rp, &g_ms_mark));
    memset(&rp, 0, sizeof rp);
    rp.shader = g_rsh;
    rp.vertex_entry = "band";
    rp.fragment_entry = "paint";
    rp.constants_size = 32;
    rp.color_count = 1;
    rp.colors[0].format = NHAL_GFX_FORMAT_RGBA8_UNORM;
    rp.depth_format = NHAL_GFX_FORMAT_DEPTH24_STENCIL8;
    rp.depth_test = true;
    rp.depth_compare = NHAL_GFX_COMPARE_LESS;
    CHECK_OK(G->render_pipeline_create(&rp, &g_dverify));
    if (!g_ms_ds || !g_rs_ds || !g_vd || !g_vs || !g_rb_vd || !g_rb_vs || !g_ms_mark || !g_dverify) g_dres = 0;
}

static void setup(void) {
    const nhal_gfx_shader_desc rd = { k_msl, k_wgsl_render, k_hlsl_render, NULL, 0, k_glsl_render };
    CHECK_OK(G->shader_create(&rd, &g_rsh));
    const nhal_gfx_shader_desc cd = { k_msl, k_wgsl_compute, k_hlsl_compute, NULL, 0, k_glsl_compute };
    CHECK_OK(G->shader_create(&cd, &g_csh));
    nhal_gfx_shader* bsh = NULL; /* Barrieren-Shader: im Web eigenes Modul, sonst wie g_csh */
    const nhal_gfx_shader_desc bd = { k_msl, k_wgsl_barrier, k_hlsl_compute, NULL, 0, k_glsl_compute };
    CHECK_OK(G->shader_create(&bd, &bsh));

    /* Array 16×16, 3 Layer, 2 Stufen; jede Stufe jedes Layers einfarbig. */
    const nhal_gfx_texture_desc ad = { S, S, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST | NHAL_GFX_TEXTURE_COPY_SRC |
                                           NHAL_GFX_TEXTURE_RENDER_TARGET,
                                       1, 2, 3, NHAL_GFX_DIM_2D_ARRAY };
    g_arr = make_texture(&ad);
    uint8_t px[S * S * 4];
    for (uint32_t l = 0; l < 3 && g_arr; ++l) {
        for (uint32_t m = 0; m < 2; ++m) {
            uint8_t c[4];
            arr_color(l, m, c);
            for (uint32_t i = 0; i < S * S; ++i) memcpy(&px[i * 4], c, 4);
            CHECK_OK(G->texture_write_level(g_arr, m, l, px, (S >> m) * 4));
        }
    }
    g_v_arr = make_view(g_arr, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 0, 0, 0, 0);
    g_v_l1m1 = make_view(g_arr, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 1, 1, 1, 1);
    g_v_l2m1 = make_view(g_arr, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D, 1, 1, 2, 1);

    /* Cubemap 4×4, Seiten einfarbig. */
    const nhal_gfx_texture_desc cubed = { 4, 4, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                          NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST, 1, 1, 0,
                                          NHAL_GFX_DIM_CUBE };
    g_cube = make_texture(&cubed);
    for (uint32_t f = 0; f < 6 && g_cube; ++f) {
        uint8_t c[4];
        face_color(f, c);
        for (uint32_t i = 0; i < 16; ++i) memcpy(&px[i * 4], c, 4);
        CHECK_OK(G->texture_write_level(g_cube, 0, f, px, 16));
    }
    g_v_cube = make_view(g_cube, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 0, 0, 0, 0);

    /* sRGB-View auf eine UNORM-Textur. */
    const nhal_gfx_texture_desc sd = { 4, 4, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC, 1, 1, 1,
                                       NHAL_GFX_DIM_2D };
    g_srgb = make_texture(&sd);
    g_v_srgb = make_view(g_srgb, NHAL_GFX_FORMAT_RGBA8_SRGB, NHAL_GFX_DIM_DEFAULT, 0, 0, 0, 0);

    /* Mip-Stufen erzeugen: 8×8, links rot, rechts blau, 4 Stufen. */
    const nhal_gfx_texture_desc md = { 8, 8, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_RENDER_TARGET |
                                           NHAL_GFX_TEXTURE_COPY_DST | NHAL_GFX_TEXTURE_COPY_SRC,
                                       1, 4, 1, NHAL_GFX_DIM_2D };
    g_mip = make_texture(&md);
    for (uint32_t i = 0; i < 64 && g_mip; ++i) {
        const bool left = (i % 8u) < 4u;
        px[i * 4 + 0] = left ? 255 : 0;
        px[i * 4 + 1] = 0;
        px[i * 4 + 2] = left ? 0 : 255;
        px[i * 4 + 3] = 255;
    }
    if (g_mip) CHECK_OK(G->texture_write(g_mip, px, 32));
    g_v_mip1 = make_view(g_mip, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 1, 1, 0, 1);
    g_v_mip3 = make_view(g_mip, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 3, 1, 0, 1);

    /* Stencil-Szene und Schattenkarte. */
    const nhal_gfx_texture_desc cold = { S, S, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                         NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC, 1, 1, 1,
                                         NHAL_GFX_DIM_2D };
    g_color = make_texture(&cold);
    const nhal_gfx_texture_desc dsd = { S, S, NHAL_GFX_FORMAT_DEPTH24_STENCIL8, NHAL_GFX_TEXTURE_RENDER_TARGET, 1, 1, 1,
                                        NHAL_GFX_DIM_2D };
    g_ds = make_texture(&dsd);
    const nhal_gfx_texture_desc dd = { S, S, NHAL_GFX_FORMAT_DEPTH32_FLOAT,
                                       NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_SAMPLED, 1, 1, 1,
                                       NHAL_GFX_DIM_2D };
    g_depth = make_texture(&dd);

    const nhal_gfx_sampler_desc nd = { NHAL_GFX_FILTER_NEAREST, NHAL_GFX_ADDRESS_CLAMP, NHAL_GFX_MIP_NEAREST, false,
                                       NHAL_GFX_COMPARE_LESS, 0 };
    CHECK_OK(G->sampler_create(&nd, &g_nearest));
    const nhal_gfx_sampler_desc cmpd = { NHAL_GFX_FILTER_NEAREST, NHAL_GFX_ADDRESS_CLAMP, NHAL_GFX_MIP_NONE, true,
                                         NHAL_GFX_COMPARE_LESS, 0 };
    CHECK_OK(G->sampler_create(&cmpd, &g_cmp));

    /* Anisotropie: zwei Sampler, Regeln und die Textur dazu. */
    nhal_gfx_sampler_desc ad16;
    memset(&ad16, 0, sizeof ad16);
    ad16.filter = NHAL_GFX_FILTER_LINEAR;
    ad16.address = NHAL_GFX_ADDRESS_CLAMP;
    ad16.mip_filter = NHAL_GFX_MIP_LINEAR;
    CHECK_OK(G->sampler_create(&ad16, &g_trilinear));
    ad16.max_anisotropy = 64; /* wird auf 16 begrenzt */
    CHECK_OK(G->sampler_create(&ad16, &g_aniso16));
    nhal_gfx_sampler* no = NULL;
    ad16.mip_filter = NHAL_GFX_MIP_NEAREST;
    CHECK(G->sampler_create(&ad16, &no).code == NHAL_ERR_INVALID_ARGUMENT && !no);
    ad16.mip_filter = NHAL_GFX_MIP_LINEAR;
    ad16.filter = NHAL_GFX_FILTER_NEAREST;
    CHECK(G->sampler_create(&ad16, &no).code == NHAL_ERR_INVALID_ARGUMENT && !no);
    const nhal_gfx_texture_desc atd = { 64, 64, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                        NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST, 1, 7, 1, NHAL_GFX_DIM_2D };
    g_atex = make_texture(&atd);
    static uint8_t apx[64 * 64 * 4];
    for (uint32_t m = 0; m < 7 && g_atex; ++m) {
        memset(apx, m == 0 ? 255 : 0, sizeof apx);
        for (uint32_t i = 3; i < sizeof apx; i += 4) apx[i] = 255;
        CHECK_OK(G->texture_write_level(g_atex, m, 0, apx, (64u >> m) * 4u));
    }
    const nhal_gfx_shader_desc asd = { k_msl_aniso, k_wgsl_aniso, k_hlsl_aniso, NULL, 0, k_glsl_aniso };
    nhal_gfx_shader* ash = NULL;
    CHECK_OK(G->shader_create(&asd, &ash));
    const nhal_gfx_binding_desc abd[4] = {
        { 0, NHAL_GFX_BIND_SAMPLED_TEXTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D },
        { 1, NHAL_GFX_BIND_SAMPLER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
        { 2, NHAL_GFX_BIND_SAMPLER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
        { 3, NHAL_GFX_BIND_STORAGE_BUFFER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
    };
    nhal_gfx_compute_pipeline_desc acp;
    memset(&acp, 0, sizeof acp);
    acp.shader = ash;
    acp.entry = "aniso";
    acp.binding_count = 4;
    acp.bindings = abd;
    acp.workgroup_size[0] = acp.workgroup_size[1] = acp.workgroup_size[2] = 1;
    CHECK_OK(G->compute_pipeline_create(&acp, &g_aniso));
    G->shader_destroy(ash);

    /* Render-Pipelines: mark schreibt Stencil 1 (links), fill malt nur dort, shadow schreibt nur Tiefe. */
    nhal_gfx_render_pipeline_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.shader = g_rsh;
    rp.vertex_entry = "band";
    rp.fragment_entry = "paint";
    rp.constants_size = 32;
    rp.color_count = 1;
    rp.colors[0].format = NHAL_GFX_FORMAT_RGBA8_UNORM;
    rp.depth_format = NHAL_GFX_FORMAT_DEPTH24_STENCIL8;
    rp.depth_compare = NHAL_GFX_COMPARE_ALWAYS;
    rp.stencil_test = true;
    const nhal_gfx_stencil_face mark = { NHAL_GFX_COMPARE_ALWAYS, NHAL_GFX_STENCIL_KEEP, NHAL_GFX_STENCIL_KEEP,
                                         NHAL_GFX_STENCIL_REPLACE };
    rp.stencil_front = rp.stencil_back = mark;
    CHECK_OK(G->render_pipeline_create(&rp, &g_mark));
    const nhal_gfx_stencil_face equal = { NHAL_GFX_COMPARE_EQUAL, NHAL_GFX_STENCIL_KEEP, NHAL_GFX_STENCIL_KEEP,
                                          NHAL_GFX_STENCIL_KEEP };
    rp.stencil_front = rp.stencil_back = equal;
    CHECK_OK(G->render_pipeline_create(&rp, &g_fill_pl));

    memset(&rp, 0, sizeof rp);
    rp.shader = g_rsh;
    rp.vertex_entry = "band";
    rp.constants_size = 32;
    rp.depth_format = NHAL_GFX_FORMAT_DEPTH32_FLOAT;
    rp.depth_test = true;
    rp.depth_write = true;
    rp.depth_bias = 1;
    rp.depth_bias_slope = 1.0f;
    CHECK_OK(G->render_pipeline_create(&rp, &g_shadow));

    /* Compute: probe liest Array, Cube und Tiefe; fill/twice für die Barrieren. */
    const nhal_gfx_binding_desc pb[6] = {
        { 0, NHAL_GFX_BIND_SAMPLED_TEXTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D_ARRAY },
        { 1, NHAL_GFX_BIND_SAMPLED_TEXTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_CUBE },
        { 2, NHAL_GFX_BIND_SAMPLER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
        { 3, NHAL_GFX_BIND_DEPTH_TEXTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_2D },
        { 4, NHAL_GFX_BIND_COMPARISON_SAMPLER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
        { 5, NHAL_GFX_BIND_STORAGE_BUFFER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT },
    };
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = g_csh;
    cp.entry = "probe";
    cp.binding_count = 6;
    cp.bindings = pb;
    cp.workgroup_size[0] = cp.workgroup_size[1] = cp.workgroup_size[2] = 1;
    CHECK_OK(G->compute_pipeline_create(&cp, &g_probe));

    const nhal_gfx_binding_desc bb = { 0, NHAL_GFX_BIND_STORAGE_BUFFER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE,
                                       NHAL_GFX_DIM_DEFAULT };
    const nhal_gfx_group_layout_desc bld = { 1, &bb };
    CHECK_OK(G->group_layout_create(&bld, &g_blayout));
    memset(&cp, 0, sizeof cp);
    cp.shader = bsh;
    cp.entry = "fill";
    cp.groups[0] = g_blayout;
    cp.workgroup_size[0] = 64;
    cp.workgroup_size[1] = cp.workgroup_size[2] = 1;
    CHECK_OK(G->compute_pipeline_create(&cp, &g_fill));
    cp.entry = "twice";
    CHECK_OK(G->compute_pipeline_create(&cp, &g_twice));
    G->shader_destroy(bsh);

    g_out = make_buffer(256, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC);
    g_bbuf = make_buffer(NB * 4, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC);
    const uint32_t rb = NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC;
    g_rb_l2m1 = make_buffer(ROW * 8, rb);
    g_rb_l1m1 = make_buffer(ROW * 8, rb);
    g_rb_srgb = make_buffer(ROW * 4, rb);
    g_rb_color = make_buffer(ROW * S, rb);
    g_rb_out = make_buffer(256, rb);
    g_rb_b = make_buffer(NB * 4, rb);
    g_rb_mip1 = make_buffer(ROW * 4, rb);
    g_rb_mip3 = make_buffer(ROW, rb);

    /* Gruppen-Pool: zwei Plätze. */
    const nhal_gfx_group_pool_desc pd = { 2 };
    CHECK_OK(G->group_pool_create(&pd, &g_pool));
    CHECK_OK(G->fence_create(&g_fence));
    resolve_setup();
}

static bool all_created(void) {
    return g_rsh && g_csh && g_mark && g_fill_pl && g_shadow && g_probe && g_fill && g_twice && g_blayout && g_pool &&
           g_fence && g_nearest && g_cmp && g_arr && g_cube && g_srgb && g_color && g_ds && g_depth && g_v_arr &&
           g_v_l1m1 && g_v_l2m1 && g_v_cube && g_v_srgb && g_out && g_bbuf && g_rb_l2m1 && g_rb_l1m1 && g_rb_srgb &&
           g_rb_color && g_rb_out && g_rb_b && g_mip && g_v_mip1 && g_v_mip3 && g_rb_mip1 && g_rb_mip3 && g_atex && g_aniso &&
           g_trilinear && g_aniso16;
}

/* ── Prüfungen vor der GPU ─────────────────────────────────────────────── */

static void check_rules(void) {
    nhal_gfx_texture* t = NULL;
    const nhal_gfx_texture_desc cube_rect = { 4, 8, NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_TEXTURE_SAMPLED, 1, 1, 6,
                                              NHAL_GFX_DIM_CUBE };
    CHECK(G->texture_create(&cube_rect, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_texture_desc layers_2d = { 4, 4, NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_TEXTURE_SAMPLED, 1, 1, 2,
                                              NHAL_GFX_DIM_2D };
    CHECK(G->texture_create(&layers_2d, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_texture_desc mips = { 4, 4, NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_TEXTURE_SAMPLED, 1, 4, 1,
                                         NHAL_GFX_DIM_2D };
    CHECK(G->texture_create(&mips, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_texture_desc ds_copy = { 4, 4, NHAL_GFX_FORMAT_DEPTH24_STENCIL8,
                                            NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC, 1, 1, 1,
                                            NHAL_GFX_DIM_2D };
    CHECK(G->texture_create(&ds_copy, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_texture_desc d16 = { 4, 4, NHAL_GFX_FORMAT_DEPTH16_UNORM, NHAL_GFX_TEXTURE_RENDER_TARGET, 1, 1, 1,
                                        NHAL_GFX_DIM_2D };
    CHECK_OK(G->texture_create(&d16, &t));
    G->texture_destroy(t);
    t = NULL;

    const nhal_gfx_view_desc past = { NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 2, 1, 0, 1 };
    CHECK(G->texture_view_create(g_arr, &past, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_view_desc cube = { NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_CUBE, 0, 1, 0, 0 };
    CHECK(G->texture_view_create(g_arr, &cube, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_view_desc other = { NHAL_GFX_FORMAT_R32_FLOAT, NHAL_GFX_DIM_DEFAULT, 0, 1, 0, 1 };
    CHECK(G->texture_view_create(g_arr, &other, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t);
    const nhal_gfx_view_desc whole = { NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT, 0, 0, 0, 0 };
    CHECK(G->texture_view_create(g_v_l1m1, &whole, &t).code == NHAL_ERR_INVALID_ARGUMENT && !t); /* View einer View */
    uint8_t one[4] = { 0 };
    CHECK(G->texture_write_level(g_arr, 2, 0, one, 4).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(G->texture_write_level(g_arr, 0, 3, one, 64).code == NHAL_ERR_INVALID_ARGUMENT);

    /* Stencil nur mit DEPTH24_STENCIL8, Depth-Bias nur für Dreiecke. */
    nhal_gfx_render_pipeline_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.shader = g_rsh;
    rp.vertex_entry = "band";
    rp.constants_size = 32;
    rp.depth_format = NHAL_GFX_FORMAT_DEPTH32_FLOAT;
    rp.stencil_test = true;
    nhal_gfx_pipeline* p = NULL;
    CHECK(G->render_pipeline_create(&rp, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);
    rp.stencil_test = false;
    rp.depth_bias = 2;
    rp.topology = NHAL_GFX_LINES;
    CHECK(G->render_pipeline_create(&rp, &p).code == NHAL_ERR_INVALID_ARGUMENT && !p);

    /* Fence ohne Liste; Pool voll. */
    CHECK(G->fence_status(g_fence).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_gfx_group_entry e = { 0, g_bbuf, 0, 0, NULL, NULL };
    const nhal_gfx_group_desc gd = { g_blayout, 1, &e, g_pool };
    nhal_gfx_group *a = NULL, *b = NULL, *c = NULL;
    CHECK_OK(G->group_create(&gd, &a));
    CHECK_OK(G->group_create(&gd, &b));
    CHECK(G->group_create(&gd, &c).code == NHAL_ERR_OUT_OF_MEMORY && !c);
    G->group_destroy(a); /* gehört dem Pool: ignoriert */
    G->group_pool_reset(g_pool);
    CHECK_OK(G->group_create(&gd, &g_bgroup));

    /* Aufzeichnen: Textur mit 2 Stufen als Ziel, Barriere ohne manual_barriers. */
    nhal_gfx_commands* cmd = NULL;
    CHECK_OK(G->commands_begin(&cmd));
    const nhal_gfx_render_pass_desc whole_arr = { .color_count = 1, .colors = { { .texture = g_arr } } };
    CHECK(G->render_pass_begin(cmd, &whole_arr) == NULL);
    CHECK(G->commands_submit(cmd, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(G->commands_begin(&cmd));
    nhal_gfx_pass* pass = G->compute_pass_begin(cmd, NULL);
    G->pass_barrier(pass);
    G->pass_end(pass);
    CHECK(G->commands_submit(cmd, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
}

/* ── Arbeit ────────────────────────────────────────────────────────────── */

static void draw_quad(nhal_gfx_pass* p, float r, float g, float b, float x0, float x1, float z) {
    const float k[8] = { r, g, b, 1.0f, x0, x1, z, 0.0f };
    G->pass_set_constants(p, k, sizeof k);
    G->pass_draw(p, 6, 1, 0, 0);
}

static void record_work(void) {
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));

    /* 1. In Stufe 1 von Layer 1 rendern (über die View). */
    const nhal_gfx_render_pass_desc l1m1 = { .color_count = 1,
                                             .colors = { { .texture = g_v_l1m1, .clear_color = { 1, 0, 1, 1 } } } };
    G->pass_end(G->render_pass_begin(c, &l1m1));

    /* 2. sRGB-View: 0.5 linear wird zu ~188. */
    const nhal_gfx_render_pass_desc srgb = { .color_count = 1,
                                             .colors = { { .texture = g_v_srgb, .clear_color = { 0.5f, 0.5f, 0.5f, 1 } } } };
    G->pass_end(G->render_pass_begin(c, &srgb));

    /* 3. Stencil: links markieren (rot), dann überall grün, wo Stencil = 1. */
    nhal_gfx_render_pass_desc st;
    memset(&st, 0, sizeof st);
    st.color_count = 1;
    st.colors[0].texture = g_color;
    st.colors[0].clear_color[2] = 1.0f;
    st.colors[0].clear_color[3] = 1.0f;
    st.depth = g_ds;
    st.clear_depth = 1.0f;
    st.depth_store = NHAL_GFX_STORE_DISCARD;
    st.stencil_store = NHAL_GFX_STORE_DISCARD;
    nhal_gfx_pass* p = G->render_pass_begin(c, &st);
    G->pass_set_stencil_reference(p, 1);
    G->pass_set_pipeline(p, g_mark);
    draw_quad(p, 1, 0, 0, -1.0f, 0.0f, 0.5f);
    G->pass_set_pipeline(p, g_fill_pl);
    draw_quad(p, 0, 1, 0, -1.0f, 1.0f, 0.5f);
    G->pass_end(p);

    /* 4. Schattenkarte: links Tiefe 0.25, rechts bleibt 1.0. */
    nhal_gfx_render_pass_desc sh;
    memset(&sh, 0, sizeof sh);
    sh.depth = g_depth;
    sh.clear_depth = 1.0f;
    p = G->render_pass_begin(c, &sh);
    G->pass_set_pipeline(p, g_shadow);
    draw_quad(p, 0, 0, 0, -1.0f, 0.0f, 0.25f);
    G->pass_end(p);

    /* 5. probe liest alles; dann Barrieren-Pass mit Gruppe aus dem Pool. */
    p = G->compute_pass_begin(c, NULL);
    G->pass_set_pipeline(p, g_probe);
    G->pass_set_texture(p, 0, g_v_arr);
    G->pass_set_texture(p, 1, g_v_cube);
    G->pass_set_sampler(p, 2, g_nearest);
    G->pass_set_texture(p, 3, g_depth);
    G->pass_set_sampler(p, 4, g_cmp);
    G->pass_set_buffer(p, 5, g_out, 0, 0);
    G->pass_dispatch(p, 1, 1, 1);
    G->pass_set_pipeline(p, g_aniso);
    G->pass_set_texture(p, 0, g_atex);
    G->pass_set_sampler(p, 1, g_trilinear);
    G->pass_set_sampler(p, 2, g_aniso16);
    G->pass_set_buffer(p, 3, g_out, 0, 0);
    G->pass_dispatch(p, 1, 1, 1);
    G->pass_end(p);

    const nhal_gfx_compute_pass_desc manual = { { NULL, 0, 0 }, true };
    p = G->compute_pass_begin(c, &manual);
    G->pass_set_group(p, 0, g_bgroup);
    G->pass_set_pipeline(p, g_fill);
    G->pass_dispatch(p, 1, 1, 1);
    G->pass_barrier(p);
    G->pass_set_pipeline(p, g_twice);
    G->pass_dispatch(p, 1, 1, 1);
    G->pass_end(p);

    /* 5b. MSAA-Tiefe: links bis Mitte von Spalte 4 Tiefe 0.25 und Stencil 1, auflösen,
     *     dann mit der aufgelösten Tiefe bzw. dem Stencil testen. */
    if (g_dres) {
        nhal_gfx_render_pass_desc ms;
        memset(&ms, 0, sizeof ms);
        ms.depth = g_ms_ds;
        ms.clear_depth = 1.0f;
        ms.depth_store = NHAL_GFX_STORE_DISCARD;
        ms.stencil_store = NHAL_GFX_STORE_DISCARD;
        ms.depth_resolve = g_rs_ds;
        ms.depth_resolve_mode = g_dm;
        ms.stencil_resolve_mode = g_sm;
        p = G->render_pass_begin(c, &ms);
        G->pass_set_pipeline(p, g_ms_mark);
        G->pass_set_stencil_reference(p, 1);
        draw_quad(p, 0, 0, 0, -1.0f, -1.0f + 4.5f * 2.0f / S, 0.25f);
        G->pass_end(p);

        nhal_gfx_render_pass_desc v;
        memset(&v, 0, sizeof v);
        v.color_count = 1;
        v.colors[0].texture = g_vd;
        v.colors[0].clear_color[2] = v.colors[0].clear_color[3] = 1.0f;
        v.depth = g_rs_ds;
        v.depth_load = NHAL_GFX_LOAD_KEEP;
        v.stencil_load = NHAL_GFX_LOAD_KEEP;
        p = G->render_pass_begin(c, &v);
        G->pass_set_pipeline(p, g_dverify);
        draw_quad(p, 0, 1, 0, -1.0f, 1.0f, 0.5f); /* grün, wo die aufgelöste Tiefe > 0.5 */
        G->pass_end(p);
        if (g_sm) {
            v.colors[0].texture = g_vs;
            p = G->render_pass_begin(c, &v);
            G->pass_set_pipeline(p, g_fill_pl);
            G->pass_set_stencil_reference(p, 1);
            draw_quad(p, 0, 1, 0, -1.0f, 1.0f, 0.5f); /* grün, wo Stencil = 1 */
            G->pass_end(p);
        }
        G->commands_copy_texture_to_buffer(c, g_vd, g_rb_vd, 0, ROW);
        G->commands_copy_texture_to_buffer(c, g_vs, g_rb_vs, 0, ROW);
    }

    /* 6. Mip-Stufen aus Stufe 0 erzeugen. */
    G->commands_generate_mipmaps(c, g_mip);

    /* 7. Zurück in Puffer: Stufen über Views, Rest direkt. */
    G->commands_copy_texture_to_buffer(c, g_v_mip1, g_rb_mip1, 0, ROW);
    G->commands_copy_texture_to_buffer(c, g_v_mip3, g_rb_mip3, 0, ROW);
    G->commands_copy_texture_to_buffer(c, g_v_l2m1, g_rb_l2m1, 0, ROW);
    G->commands_copy_texture_to_buffer(c, g_v_l1m1, g_rb_l1m1, 0, ROW);
    G->commands_copy_texture_to_buffer(c, g_srgb, g_rb_srgb, 0, ROW);
    G->commands_copy_texture_to_buffer(c, g_color, g_rb_color, 0, ROW);
    G->commands_copy_buffer(c, g_out, 0, g_rb_out, 0, 256);
    G->commands_copy_buffer(c, g_bbuf, 0, g_rb_b, 0, NB * 4);
    G->commands_signal_fence(c, g_fence);
    uint64_t serial = 0;
    CHECK_OK(G->commands_submit(c, &serial));
    CHECK(serial > 0);

    struct {
        nhal_gfx_buffer* b;
        void* dst;
        uint64_t size;
    } reads[] = {
        { g_rb_l2m1, g_l2m1, sizeof g_l2m1 }, { g_rb_l1m1, g_l1m1, sizeof g_l1m1 },
        { g_rb_srgb, g_srgb_px, sizeof g_srgb_px }, { g_rb_color, g_color_px, sizeof g_color_px },
        { g_rb_out, g_probe_out, 256 }, { g_rb_b, g_b, sizeof g_b },
        { g_rb_mip1, g_mip1_px, sizeof g_mip1_px }, { g_rb_mip3, g_mip3_px, sizeof g_mip3_px },
    };
    for (size_t i = 0; i < sizeof reads / sizeof reads[0]; ++i) {
        CHECK_OK(G->buffer_read(reads[i].b, 0, reads[i].size, reads[i].dst, read_done, NULL));
        ++g_pending;
    }
    if (g_dres) {
        CHECK_OK(G->buffer_read(g_rb_vd, 0, sizeof g_vd_px, g_vd_px, read_done, NULL));
        CHECK_OK(G->buffer_read(g_rb_vs, 0, sizeof g_vs_px, g_vs_px, read_done, NULL));
        g_pending += 2;
    }
}

/* ── Auswertung ────────────────────────────────────────────────────────── */

static bool near_byte(int a, int b, int tol) { return abs(a - b) <= tol; }

static bool vec_is(const float* v, const uint8_t c[4]) {
    for (int i = 0; i < 4; ++i) {
        if (fabsf(v[i] - (float)c[i] / 255.0f) > 1.5f / 255.0f) return false;
    }
    return true;
}

static bool green_at(const uint8_t* px, int x) { return px[8 * ROW + x * 4 + 1] == 255 && px[8 * ROW + x * 4 + 2] == 0; }

static void verify_resolve(void) {
    static const char* names[4] = { "-", "Sample 0", "Min", "Max" };
    if (!g_dres) {
        printf("gfx3_test: Tiefen-Resolve gibt es hier nicht (übersprungen)\n");
        return;
    }
    int wrong = 0;
    for (int x = 0; x < S; ++x) {
        if (x == 4) continue;
        wrong += green_at(g_vd_px, x) != (x > 4); /* links Tiefe 0.25: Test 0.5 < 0.25 scheitert */
    }
    CHECK(wrong == 0);
    if (g_dm == NHAL_GFX_RESOLVE_MAX) CHECK(green_at(g_vd_px, 4));  /* Max: Hintergrund 1.0 */
    if (g_dm == NHAL_GFX_RESOLVE_MIN) CHECK(!green_at(g_vd_px, 4)); /* Min: Fläche 0.25 */
    int swrong = 0;
    if (g_sm) {
        for (int x = 0; x < S; ++x) {
            if (x == 4) continue;
            swrong += green_at(g_vs_px, x) != (x < 4);
        }
        CHECK(swrong == 0);
    }
    printf("gfx3_test: MSAA-Resolve – Tiefe %s (Kantenspalte %s), Stencil %s, %d Fehler\n", names[g_dm],
           green_at(g_vd_px, 4) ? "Hintergrund" : "Fläche", g_sm ? names[g_sm] : "nicht aufgelöst", wrong + swrong);
}

static void verify(void) {
    drain_errors();
    CHECK_OK(G->fence_status(g_fence));
    CHECK_OK(G->fence_wait(g_fence, 0));
    G->fence_reset(g_fence);
    CHECK(G->fence_status(g_fence).code == NHAL_ERR_INVALID_ARGUMENT);

    uint8_t c[4];
    arr_color(2, 1, c);
    CHECK(memcmp(&g_l2m1[0], c, 4) == 0 && memcmp(&g_l2m1[7 * ROW + 7 * 4], c, 4) == 0);
    const uint8_t magenta[4] = { 255, 0, 255, 255 };
    CHECK(memcmp(&g_l1m1[0], magenta, 4) == 0 && memcmp(&g_l1m1[7 * ROW + 7 * 4], magenta, 4) == 0);
    printf("gfx3_test: Stufe 1 Layer 2 (%d,%d,%d), Layer 1 nach Render (%d,%d,%d)\n", g_l2m1[0], g_l2m1[1], g_l2m1[2],
           g_l1m1[0], g_l1m1[1], g_l1m1[2]);

    int wrong = 0;
    for (uint32_t l = 0; l < 3; ++l) {
        for (uint32_t m = 0; m < 2; ++m) {
            uint8_t e[4];
            if (l == 1 && m == 1) memcpy(e, magenta, 4);
            else arr_color(l, m, e);
            if (!vec_is(&g_probe_out[(l * 2 + m) * 4], e)) ++wrong;
        }
    }
    CHECK(wrong == 0);
    int cube_wrong = 0;
    for (uint32_t f = 0; f < 6; ++f) {
        face_color(f, c);
        if (!vec_is(&g_probe_out[(6 + f) * 4], c)) ++cube_wrong;
    }
    CHECK(cube_wrong == 0);
    printf("gfx3_test: Array-View %d/6, Cube-View %d/6 richtig\n", 6 - wrong, 6 - cube_wrong);

    const float lit_left = g_probe_out[12 * 4], lit_right = g_probe_out[13 * 4];
    CHECK(lit_left < 0.01f && lit_right > 0.99f);
    printf("gfx3_test: Schattenvergleich links %.0f, rechts %.0f\n", (double)lit_left, (double)lit_right);

    CHECK(near_byte(g_srgb_px[0], 188, 2) && near_byte(g_srgb_px[3], 255, 0));
    printf("gfx3_test: sRGB-View 0.5 → %d\n", g_srgb_px[0]);

    const uint8_t* left = &g_color_px[8 * ROW + 4 * 4];
    const uint8_t* right = &g_color_px[8 * ROW + 12 * 4];
    CHECK(left[0] == 0 && left[1] == 255 && left[2] == 0);
    CHECK(right[0] == 0 && right[1] == 0 && right[2] == 255);
    printf("gfx3_test: Stencil links (%d,%d,%d), rechts (%d,%d,%d)\n", left[0], left[1], left[2], right[0], right[1],
           right[2]);

    /* Stufe 1 (4×4): links rot, rechts blau; Stufe 3 (1×1): halb und halb. */
    CHECK(g_mip1_px[0] == 255 && g_mip1_px[2] == 0 && g_mip1_px[3 * 4 + 0] == 0 && g_mip1_px[3 * 4 + 2] == 255);
    CHECK(near_byte(g_mip3_px[0], 128, 2) && g_mip3_px[1] == 0 && near_byte(g_mip3_px[2], 128, 2));
    printf("gfx3_test: Mip-Stufen erzeugt – Stufe 1 (%d,%d,%d)…(%d,%d,%d), Stufe 3 (%d,%d,%d)\n", g_mip1_px[0],
           g_mip1_px[1], g_mip1_px[2], g_mip1_px[12], g_mip1_px[13], g_mip1_px[14], g_mip3_px[0], g_mip3_px[1],
           g_mip3_px[2]);
    CHECK(G->struct_size >= sizeof *G);

    /* Isotrop: Gradient 8 Texel → Stufe 3 (schwarz). Anisotrop (16): Stufe ~0 (weiß). */
    const float iso = g_probe_out[14 * 4], an = g_probe_out[15 * 4];
    CHECK(iso < 0.1f);
    CHECK(an > iso + 0.5f);
    printf("gfx3_test: Anisotropie – isotrop %.2f, 16-fach %.2f\n", (double)iso, (double)an);

    int bad = 0;
    for (int i = 0; i < NB; ++i) bad += g_b[i] != (float)(2 * (i + 1));
    CHECK(bad == 0);
    printf("gfx3_test: manuelle Barriere %d/%d, Fence und Gruppen-Pool geprüft\n", NB - bad, NB);
    verify_resolve();
}

static void frame(void) {
    if (g_finished) return;
    ++g_frames;
    G->poll();
    switch (g_step) {
    case 0: {
        const nhal_status s = G->ready();
        if (s.code == NHAL_ERR_BUSY) {
            if (g_frames > 1200) {
                fprintf(stderr, "gfx3_test: Gerät kam nicht\n");
                ++g_failures;
                finish();
            }
            return;
        }
        if (s.code != NHAL_OK) {
            printf("gfx3_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        G->info(&g_info);
        printf("gfx3_test: %s\n", g_info.backend);
        setup();
        drain_errors();
        if (!all_created()) {
            finish();
            return;
        }
        check_rules();
        record_work();
        g_step = 1;
        g_frames = 0;
        return;
    }
    case 1:
        if (g_pending > 0 || G->fence_status(g_fence).code != NHAL_OK) {
            if (g_frames > 1200) {
                fprintf(stderr, "gfx3_test: Lesen oder Fortschritt kam nicht (%d offen)\n", g_pending);
                ++g_failures;
                finish();
            }
            return;
        }
        verify();
        finish();
        return;
    }
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("gfx3_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    if (!G) return check_report("gfx3_test");
    if (G->struct_size < sizeof *G) {
        printf("gfx3_test: Backend ohne die Erweiterungen\n");
        nhal_shutdown(g_ctx);
        return check_report("gfx3_test");
    }
    frame();
#ifdef __EMSCRIPTEN__
    if (!g_finished) emscripten_set_main_loop(frame, 0, false);
#else
    while (!g_finished) {
        frame();
        usleep(1000);
    }
#endif
    return g_rc;
}
