/*
 * Slang-Shader auf jedem Backend: Die Header in features/slang/gen entstehen
 * mit ./nhal shader aus den .slang-Dateien in features/slang (MSL, HLSL, SPIR-V, WGSL).
 * Geprüft wie in gfx2_test, mesh_test und raytracing_test:
 *   Compute mit Slot, Gruppe 1 und Push-Konstanten, Workgroup-Größe aus der
 *   Slang-Reflexion; Render mit zwei Farbzielen (Konstanten und Gruppe 0)
 *   und einem Dreieck; – wo vorhanden – Mesh-Shader und Ray Queries.
 *   Bindungen, Konstanten-Größen und Workgroup-Größen kommen aus den Headern.
 * Zustandsmaschine, weil im Browser Gerät und Lesen erst in der
 * Ereignisschleife ankommen.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx/device.h"
#include "nhal/features/gfx/mesh_shader.h"
#include "nhal/features/gfx/raytracing.h"
#include "check.h"
#include "features/slang/gen/nhal_shader_mesh.h"
#include "features/slang/gen/nhal_shader_render.h"
#include "features/slang/gen/nhal_shader_scale.h"
#include "features/slang/gen/nhal_shader_trace.h"

#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

enum { N = 256, S = 16, MW = 64, RT = 32, ROW = 256 };

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_gfx_mesh_shader_v1* M;
static const nhal_gfx_raytracing_v1* R;
static int g_step, g_frames, g_pending;
static bool g_finished;
static int g_rc;
static uint64_t g_last;

static float g_data_out[N];
static uint8_t g_px[3][ROW * S];
static uint8_t g_mesh_px[ROW * MW];
static uint32_t g_rt_out[RT * RT];
static bool g_mesh_run, g_rt_run;

static nhal_gfx_shader *g_scale_sh, *g_render_sh, *g_mesh_sh, *g_trace_sh;
static nhal_gfx_group_layout *g_data_layout, *g_tint_layout;
static nhal_gfx_group *g_data_group, *g_tint_group;
static nhal_gfx_pipeline *g_scale, *g_mrt, *g_solid, *g_mesh, *g_trace;
static nhal_gfx_buffer *g_data, *g_add, *g_tint, *g_rb[3], *g_mesh_u, *g_mesh_rb, *g_verts, *g_rt_buf;
static nhal_gfx_texture *g_t[3], *g_mesh_t;
static nhal_gfx_accel *g_blas, *g_tlas;

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void drain_errors(void) {
    char msg[256];
    while (G->take_error(msg, sizeof msg)) {
        fprintf(stderr, "slang_test: GPU meldet: %s\n", msg);
        ++g_failures;
    }
}

static void finish(void) {
    if (G) {
        drain_errors();
        if (R) {
            R->accel_destroy(g_tlas);
            R->accel_destroy(g_blas);
        }
        nhal_gfx_buffer* bufs[] = { g_data, g_add, g_tint, g_rb[0], g_rb[1], g_rb[2], g_mesh_u, g_mesh_rb, g_verts, g_rt_buf };
        for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; ++i) G->buffer_destroy(bufs[i]);
        nhal_gfx_texture* texs[] = { g_t[0], g_t[1], g_t[2], g_mesh_t };
        for (size_t i = 0; i < sizeof texs / sizeof texs[0]; ++i) G->texture_destroy(texs[i]);
        G->group_destroy(g_data_group);
        G->group_destroy(g_tint_group);
        nhal_gfx_pipeline* pipes[] = { g_scale, g_mrt, g_solid, g_mesh, g_trace };
        for (size_t i = 0; i < sizeof pipes / sizeof pipes[0]; ++i) G->pipeline_destroy(pipes[i]);
        G->group_layout_destroy(g_data_layout);
        G->group_layout_destroy(g_tint_layout);
        nhal_gfx_shader* shs[] = { g_scale_sh, g_render_sh, g_mesh_sh, g_trace_sh };
        for (size_t i = 0; i < sizeof shs / sizeof shs[0]; ++i) G->shader_destroy(shs[i]);
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("slang_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

static nhal_gfx_buffer* make_buffer(uint64_t size, uint32_t usage, const void* init) {
    const nhal_gfx_buffer_desc d = { size, usage };
    nhal_gfx_buffer* b = NULL;
    CHECK_OK(G->buffer_create(&d, init, &b));
    return b;
}

static nhal_gfx_texture* make_target(uint32_t w, uint32_t h) {
    const nhal_gfx_texture_desc d = { w, h, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                      NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC, 0, 0, 0, 0 };
    nhal_gfx_texture* t = NULL;
    CHECK_OK(G->texture_create(&d, &t));
    return t;
}

static nhal_gfx_shader* make_shader(nhal_gfx_shader_desc d, const char* name) {
    nhal_gfx_shader* sh = NULL;
    const nhal_status s = G->shader_create(&d, &sh);
    if (s.code) {
        fprintf(stderr, "slang_test: Shader %s: %s\n", name, s.reason);
        ++g_failures;
    }
    return sh;
}

static void read_back(nhal_gfx_buffer* b, uint64_t size, void* dst) {
    CHECK_OK(G->buffer_read(b, 0, size, dst, read_done, NULL));
    ++g_pending;
}

/* Compute und Render: auf jedem Backend. */
static bool setup_basic(void) {
    g_scale_sh = make_shader(nhal_shader_scale(), "scale");
    g_render_sh = make_shader(nhal_shader_render(), "render");
    if (!g_scale_sh || !g_render_sh) return false;

    /* Bindungen aus der Reflexion: Gruppe 0 als Slot-Bindung, Gruppe 1 als Layout. */
    nhal_gfx_binding_desc slot_b[4], group_b[4];
    uint32_t ns = 0, ng = 0;
    for (uint32_t i = 0; i < NHAL_SHADER_SCALE_BINDING_COUNT; ++i) {
        const nhal_shader_binding* b = &nhal_shader_scale_bindings[i];
        if (b->group == 0) slot_b[ns++] = b->desc;
        else if (b->group == 1) group_b[ng++] = b->desc;
    }
    CHECK(ns == 1 && ng == 1 && slot_b[0].kind == NHAL_GFX_BIND_READ_STORAGE_BUFFER && group_b[0].kind == NHAL_GFX_BIND_STORAGE_BUFFER);
    const nhal_gfx_group_layout_desc dl = { ng, group_b };
    CHECK_OK(G->group_layout_create(&dl, &g_data_layout));
    const nhal_shader_entry* e = &nhal_shader_scale_entries[0];
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = g_scale_sh;
    cp.entry = e->name;
    cp.binding_count = ns;
    cp.bindings = slot_b;
    cp.groups[1] = g_data_layout;
    cp.constants_size = NHAL_SHADER_SCALE_CONSTANTS_SIZE;
    memcpy(cp.workgroup_size, e->threads, sizeof cp.workgroup_size); /* aus [numthreads] */
    CHECK_OK(G->compute_pipeline_create(&cp, &g_scale));

    /* Die Slot-Bindungen von render (Gruppe 0) als Gruppen-Layout 0 */
    nhal_gfx_binding_desc tint_b[1];
    CHECK(NHAL_SHADER_RENDER_BINDING_COUNT == 1 && nhal_shader_render_bindings[0].desc.kind == NHAL_GFX_BIND_UNIFORM_BUFFER);
    tint_b[0] = nhal_shader_render_bindings[0].desc;
    const nhal_gfx_group_layout_desc tl = { 1, tint_b };
    CHECK_OK(G->group_layout_create(&tl, &g_tint_layout));
    nhal_gfx_render_pipeline_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.shader = g_render_sh;
    rp.vertex_entry = "tri";
    rp.fragment_entry = "mrt";
    rp.groups[0] = g_tint_layout;
    rp.constants_size = NHAL_SHADER_RENDER_CONSTANTS_SIZE;
    rp.color_count = 2;
    rp.colors[0].format = rp.colors[1].format = NHAL_GFX_FORMAT_RGBA8_UNORM;
    CHECK_OK(G->render_pipeline_create(&rp, &g_mrt));
    memset(&rp, 0, sizeof rp);
    rp.shader = g_render_sh;
    rp.vertex_entry = "rect";
    rp.fragment_entry = "solid";
    rp.constants_size = 16;
    rp.color_count = 1;
    rp.colors[0].format = NHAL_GFX_FORMAT_RGBA8_UNORM;
    CHECK_OK(G->render_pipeline_create(&rp, &g_solid));

    float data[N], add[N];
    for (int i = 0; i < N; ++i) {
        data[i] = (float)i;
        add[i] = 0.5f * (float)i;
    }
    g_data = make_buffer(sizeof data, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC, data);
    g_add = make_buffer(sizeof add, NHAL_GFX_BUFFER_STORAGE, add);
    float tint[64] = { 0.0f, 0.5f, 0.0f, 1.0f };
    g_tint = make_buffer(sizeof tint, NHAL_GFX_BUFFER_UNIFORM, tint);
    for (int i = 0; i < 3; ++i) {
        g_t[i] = make_target(S, S);
        g_rb[i] = make_buffer(ROW * S, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    }
    if (!g_scale || !g_mrt || !g_solid || !g_data || !g_add || !g_tint) return false;
    const nhal_gfx_group_entry de = { 1, g_data, 0, 0, NULL, NULL };
    const nhal_gfx_group_desc dg = { g_data_layout, 1, &de, NULL };
    CHECK_OK(G->group_create(&dg, &g_data_group));
    const nhal_gfx_group_entry te = { 0, g_tint, 0, 16, NULL, NULL };
    const nhal_gfx_group_desc tg = { g_tint_layout, 1, &te, NULL };
    CHECK_OK(G->group_create(&tg, &g_tint_group));
    return g_data_group && g_tint_group;
}

static void record_basic(void) {
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    nhal_gfx_pass* p = G->compute_pass_begin(c, NULL);
    const float mul[4] = { 3.0f, 0.0f, 0.0f, 0.0f };
    G->pass_set_pipeline(p, g_scale);
    G->pass_set_constants(p, mul, sizeof mul);
    G->pass_set_buffer(p, 0, g_add, 0, 0);
    G->pass_set_group(p, 1, g_data_group);
    G->pass_dispatch(p, N / nhal_shader_scale_entries[0].threads[0], 1, 1);
    G->pass_end(p);

    nhal_gfx_render_pass_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.color_count = 2;
    for (int i = 0; i < 2; ++i) {
        rp.colors[i].texture = g_t[i];
        rp.colors[i].clear_color[3] = 1.0f;
    }
    p = G->render_pass_begin(c, &rp);
    const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    G->pass_set_pipeline(p, g_mrt);
    G->pass_set_constants(p, white, sizeof white);
    G->pass_set_group(p, 0, g_tint_group);
    G->pass_draw(p, 3, 1, 0, 0);
    G->pass_end(p);

    rp.color_count = 1;
    rp.colors[0].texture = g_t[2];
    p = G->render_pass_begin(c, &rp);
    const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    G->pass_set_pipeline(p, g_solid);
    G->pass_set_constants(p, green, sizeof green);
    G->pass_draw(p, 3, 1, 0, 0); /* Dreieck (-1,-1), (1,-1), (1,1): untere rechte Hälfte */
    G->pass_end(p);
    for (int i = 0; i < 3; ++i) G->commands_copy_texture_to_buffer(c, g_t[i], g_rb[i], 0, ROW);
    CHECK_OK(G->commands_submit(c, &g_last));
    read_back(g_data, sizeof g_data_out, g_data_out);
    for (int i = 0; i < 3; ++i) read_back(g_rb[i], ROW * S, g_px[i]);
}

/* Mesh-Shader wie mesh_test. */
static void run_mesh(void) {
    g_mesh_sh = make_shader(nhal_shader_mesh(), "mesh");
    if (!g_mesh_sh) return;
    const nhal_gfx_binding_desc ub = nhal_shader_mesh_bindings[0].desc; /* Stufen Object, Mesh, Fragment */
    nhal_gfx_mesh_pipeline_desc pd;
    memset(&pd, 0, sizeof pd);
    pd.shader = g_mesh_sh;
    pd.object_entry = "obj";
    pd.mesh_entry = "msh";
    pd.fragment_entry = "frag";
    pd.binding_count = 1;
    pd.bindings = &ub;
    pd.color_count = 1;
    pd.colors[0].format = NHAL_GFX_FORMAT_RGBA8_UNORM;
    pd.cull = NHAL_GFX_CULL_BACK;
    for (int i = 0; i < 3; ++i) { /* aus [numthreads] */
        pd.object_threads[i] = nhal_shader_mesh_entries[0].threads[i];
        pd.mesh_threads[i] = nhal_shader_mesh_entries[1].threads[i];
    }
    pd.payload_bytes = 16;
    CHECK_OK(M->pipeline_create(&pd, &g_mesh));
    g_mesh_t = make_target(MW, MW);
    float green[64] = { 0.0f, 1.0f, 0.0f, 1.0f };
    g_mesh_u = make_buffer(256, NHAL_GFX_BUFFER_UNIFORM, green);
    g_mesh_rb = make_buffer(ROW * MW, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    if (!g_mesh || !g_mesh_t || !g_mesh_u || !g_mesh_rb) return;
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    nhal_gfx_render_pass_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.color_count = 1;
    rp.colors[0].texture = g_mesh_t;
    rp.colors[0].clear_color[3] = 1.0f;
    nhal_gfx_pass* p = G->render_pass_begin(c, &rp);
    G->pass_set_pipeline(p, g_mesh);
    G->pass_set_buffer(p, 0, g_mesh_u, 0, 16);
    M->draw(p, 1, 1, 1);
    G->pass_end(p);
    G->commands_copy_texture_to_buffer(c, g_mesh_t, g_mesh_rb, 0, ROW);
    CHECK_OK(G->commands_submit(c, &g_last));
    read_back(g_mesh_rb, ROW * MW, g_mesh_px);
    g_mesh_run = true;
}

/* Ray Queries wie raytracing_test: zwei Instanzen eines Dreiecks. */
static void run_raytracing(void) {
    nhal_gfx_info gi;
    G->info(&gi);
    if (gi.backend && !strcmp(gi.backend, "vulkan") && strstr(gi.device_name, "llvmpipe")) {
        printf("slang_test: Raytracing auf lavapipe übersprungen (Treiberfehler beim BLAS-Bau, wie raytracing_test)\n");
        return;
    }
    g_trace_sh = make_shader(nhal_shader_trace(), "trace");
    if (!g_trace_sh) return;
    const float tri[9] = { -0.4f, -0.4f, 0.0f, 0.4f, -0.4f, 0.0f, 0.0f, 0.4f, 0.0f };
    g_verts = make_buffer(sizeof tri, NHAL_GFX_BUFFER_VERTEX, tri);
    g_rt_buf = make_buffer(sizeof g_rt_out, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    if (!g_verts || !g_rt_buf) return;
    nhal_gfx_blas_desc bd;
    memset(&bd, 0, sizeof bd);
    bd.vertices = g_verts;
    bd.vertex_stride = 12;
    bd.vertex_count = 3;
    bd.triangle_count = 1;
    bd.opaque = true;
    CHECK_OK(R->blas_create(&bd, &g_blas));
    const nhal_gfx_tlas_desc td = { 4, false };
    CHECK_OK(R->tlas_create(&td, &g_tlas));
    const nhal_gfx_binding_desc binds[2] = { nhal_shader_trace_bindings[0].desc, nhal_shader_trace_bindings[1].desc };
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = g_trace_sh;
    cp.entry = "trace";
    cp.binding_count = 2;
    cp.bindings = binds;
    memcpy(cp.workgroup_size, nhal_shader_trace_entries[0].threads, sizeof cp.workgroup_size);
    CHECK_OK(G->compute_pipeline_create(&cp, &g_trace));
    if (!g_blas || !g_tlas || !g_trace) return;
    const nhal_gfx_instance inst[2] = {
        { g_blas, { 1, 0, 0, -0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 },
        { g_blas, { 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 },
    };
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    R->commands_build_blas(c, g_blas);
    R->commands_build_tlas(c, g_tlas, inst, 2);
    nhal_gfx_pass* p = G->compute_pass_begin(c, NULL);
    G->pass_set_pipeline(p, g_trace);
    R->pass_set_tlas(p, 0, g_tlas);
    G->pass_set_buffer(p, 1, g_rt_buf, 0, 0);
    G->pass_dispatch(p, RT / 8, RT / 8, 1);
    G->pass_end(p);
    CHECK_OK(G->commands_submit(c, &g_last));
    read_back(g_rt_buf, sizeof g_rt_out, g_rt_out);
    g_rt_run = true;
}

static bool pixel_is(const uint8_t* img, int x, int y, int r, int g, int b) {
    const uint8_t* px = &img[y * ROW + x * 4];
    return abs(px[0] - r) <= 1 && abs(px[1] - g) <= 1 && abs(px[2] - b) <= 1 && px[3] == 255;
}

static uint32_t hit(uint32_t index, uint32_t id) { return (index + 1u) | ((id + 1u) << 8); }

static void verify(void) {
    bool ok = true;
    for (int i = 0; i < N; ++i) ok = ok && g_data_out[i] == 3.5f * (float)i;
    CHECK(ok);
    CHECK(pixel_is(g_px[0], 8, 8, 255, 255, 255));
    CHECK(pixel_is(g_px[1], 8, 8, 0, 128, 0));
    CHECK(pixel_is(g_px[2], 12, 12, 0, 255, 0) && pixel_is(g_px[2], 3, 3, 0, 0, 0));
    printf("slang_test: Compute (Slot, Gruppe 1, Konstanten, Workgroup aus der Reflexion) und Render (2 Farbziele, Gruppe 0, Konstanten) %s\n",
           ok ? "richtig" : "FALSCH");
    if (g_mesh_run) {
        CHECK(pixel_is(g_mesh_px, 8, 32, 0, 255, 0) && pixel_is(g_mesh_px, 56, 32, 0, 0, 0));
        printf("slang_test: Mesh-Shader (Object → Mesh → Fragment) geprüft\n");
    }
    if (g_rt_run) {
        int left = 0, right = 0;
        for (int i = 0; i < RT * RT; ++i) {
            left += g_rt_out[i] == hit(0, 0);
            right += g_rt_out[i] == hit(1, 1);
        }
        CHECK(g_rt_out[19 * RT + 8] == hit(0, 0) && g_rt_out[19 * RT + 23] == hit(1, 1) && g_rt_out[0] == 0);
        CHECK(left > 0 && left == right);
        printf("slang_test: Ray Queries – links %d, rechts %d Pixel\n", left, right);
    }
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
                fprintf(stderr, "slang_test: Gerät kam nicht\n");
                ++g_failures;
                finish();
            }
            return;
        }
        if (s.code != NHAL_OK) {
            printf("slang_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        nhal_gfx_info gi;
        G->info(&gi);
        printf("slang_test: %s (%s)\n", gi.backend, gi.device_name);
        if (!setup_basic()) {
            finish();
            return;
        }
        record_basic();
        if (M) run_mesh();
        else printf("slang_test: keine Mesh-Shader – übersprungen\n");
        if (R) run_raytracing();
        else printf("slang_test: kein Raytracing – übersprungen\n");
        g_step = 1;
        g_frames = 0;
        return;
    }
    case 1:
        if (g_pending > 0 || G->completed() < g_last) {
            if (g_frames > 1200) {
                fprintf(stderr, "slang_test: Lesen oder Fortschritt kam nicht (%d offen)\n", g_pending);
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
    const nhal_request req[] = {
        { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED },
        { NHAL_FEATURE_GFX_MESH_SHADER, 1u, NHAL_OPTIONAL },
        { NHAL_FEATURE_GFX_RAYTRACING, 1u, NHAL_OPTIONAL },
    };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("slang_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    M = nhal_get_gfx_mesh_shader_v1(g_ctx);
    R = nhal_get_gfx_raytracing_v1(g_ctx);
    if (!G) return check_report("slang_test");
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
