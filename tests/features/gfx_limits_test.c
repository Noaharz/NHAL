/*
 * gfx.device – Grenzen für einen Deferred-Renderer, auf jedem Backend:
 *   - G-Buffer mit fünf Farbzielen: RGBA8, R16_FLOAT, RG16_FLOAT,
 *     RGBA16_UNORM (wo format_support() es meldet, sonst RGBA16_FLOAT) und
 *     RGBA16_FLOAT; jedes Ziel wird zurückgelesen und Bit für Bit geprüft.
 *   - Lighting-Kernel mit 12 Texturen, 12 eigenen Samplern, Uniform-Puffer
 *     und der Ausgabe auf Slot 20 (Bindungen aus der Slang-Reflexion).
 *   - Slot-Bereiche: Puffer über 25 und Sampler über 15 werden abgelehnt.
 *   - info() nennt die Grenzen, format_support() die neuen Formate.
 * Shader: features/slang/gbuffer.slang und lighting.slang (./nhal shader).
 * Zustandsmaschine, weil im Browser Gerät und Lesen erst in der
 * Ereignisschleife ankommen.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx/device.h"
#include "check.h"
#include "features/slang/gen/nhal_shader_gbuffer.h"
#include "features/slang/gen/nhal_shader_lighting.h"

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

enum { S = 4, ROW = 256, TARGETS = 5, TEXTURES = 12 };

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static int g_step, g_frames, g_pending;
static bool g_finished;
static int g_rc;
static uint64_t g_last;
static bool g_unorm16;

static const nhal_gfx_format k_formats[TARGETS] = {
    NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_FORMAT_R16_FLOAT, NHAL_GFX_FORMAT_RG16_FLOAT,
    NHAL_GFX_FORMAT_RGBA16_UNORM, NHAL_GFX_FORMAT_RGBA16_FLOAT,
};
static nhal_gfx_format g_formats[TARGETS];

static nhal_gfx_shader *g_gsh, *g_lsh;
static nhal_gfx_pipeline *g_gbuf, *g_light;
static nhal_gfx_texture* g_t[TARGETS];
static nhal_gfx_buffer *g_rb[TARGETS], *g_out, *g_uni;
static nhal_gfx_texture* g_src[TEXTURES];
static nhal_gfx_sampler* g_smp[TEXTURES];
static uint8_t g_px[TARGETS][ROW * S];
static float g_out_v[4];

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void drain_errors(void) {
    char msg[256];
    while (G->take_error(msg, sizeof msg)) {
        fprintf(stderr, "gfx_limits_test: GPU meldet: %s\n", msg);
        ++g_failures;
    }
}

static void finish(void) {
    if (G) {
        drain_errors();
        for (int i = 0; i < TARGETS; ++i) {
            G->texture_destroy(g_t[i]);
            G->buffer_destroy(g_rb[i]);
        }
        for (int i = 0; i < TEXTURES; ++i) {
            G->texture_destroy(g_src[i]);
            G->sampler_destroy(g_smp[i]);
        }
        G->buffer_destroy(g_out);
        G->buffer_destroy(g_uni);
        G->pipeline_destroy(g_gbuf);
        G->pipeline_destroy(g_light);
        G->shader_destroy(g_gsh);
        G->shader_destroy(g_lsh);
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("gfx_limits_test");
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

static nhal_gfx_shader* make_shader(nhal_gfx_shader_desc d, const char* name) {
    nhal_gfx_shader* sh = NULL;
    const nhal_status s = G->shader_create(&d, &sh);
    if (s.code) {
        fprintf(stderr, "gfx_limits_test: Shader %s: %s\n", name, s.reason);
        ++g_failures;
    }
    return sh;
}

static void read_back(nhal_gfx_buffer* b, uint64_t size, void* dst) {
    CHECK_OK(G->buffer_read(b, 0, size, dst, read_done, NULL));
    ++g_pending;
}

/* Grenzen in info(), Formate in format_support(), Slot-Bereiche. */
static void check_limits(void) {
    nhal_gfx_info gi;
    G->info(&gi);
    printf("gfx_limits_test: %s – %u Farbziele, %u Bytes je Pixel, %u Texturen, %u Sampler, %u Storage-, %u Uniform-Puffer je Stufe\n",
           gi.backend, gi.max_color_targets, gi.max_color_bytes_per_sample, gi.max_sampled_textures_per_stage,
           gi.max_samplers_per_stage, gi.max_storage_buffers_per_stage, gi.max_uniform_buffers_per_stage);
    CHECK(gi.max_color_targets >= TARGETS && gi.max_color_targets <= NHAL_GFX_MAX_COLOR_TARGETS);
    CHECK(gi.max_color_bytes_per_sample >= 32u);
    CHECK(gi.max_sampled_textures_per_stage >= TEXTURES && gi.max_samplers_per_stage >= TEXTURES);
    CHECK(gi.max_storage_buffers_per_stage >= 4u && gi.max_uniform_buffers_per_stage >= 4u);

    const uint32_t need = NHAL_GFX_FORMAT_SUPPORT_SAMPLED | NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET |
                          NHAL_GFX_FORMAT_SUPPORT_BLEND | NHAL_GFX_FORMAT_SUPPORT_FILTER;
    CHECK((G->format_support(NHAL_GFX_FORMAT_R16_FLOAT) & need) == need);
    CHECK((G->format_support(NHAL_GFX_FORMAT_RG16_FLOAT) & need) == need);
    CHECK((G->format_support(NHAL_GFX_FORMAT_RGBA16_FLOAT) & need) == need);
    CHECK(G->format_support(NHAL_GFX_FORMAT_NONE) == 0);
    CHECK(G->format_support(NHAL_GFX_FORMAT_DEPTH32_FLOAT) & NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET);
    const uint32_t u16 = G->format_support(NHAL_GFX_FORMAT_RGBA16_UNORM);
    g_unorm16 = (u16 & NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET) != 0;
    printf("gfx_limits_test: RGBA16_UNORM %s\n", g_unorm16 ? "vorhanden" : "fehlt hier – Ziel 3 als RGBA16_FLOAT");

    /* Slot-Bereiche je Art */
    const nhal_gfx_binding_desc buf26 = { 26, NHAL_GFX_BIND_STORAGE_BUFFER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, 0 };
    const nhal_gfx_binding_desc smp16 = { 16, NHAL_GFX_BIND_SAMPLER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, 0 };
    const nhal_gfx_binding_desc tex31 = { 31, NHAL_GFX_BIND_SAMPLED_TEXTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, 0 };
    const nhal_gfx_binding_desc tex32 = { 32, NHAL_GFX_BIND_SAMPLED_TEXTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE, 0 };
    nhal_gfx_group_layout* l = NULL;
    nhal_gfx_group_layout_desc ld = { 1, &buf26 };
    CHECK(G->group_layout_create(&ld, &l).code == NHAL_ERR_INVALID_ARGUMENT && !l);
    ld.bindings = &smp16;
    CHECK(G->group_layout_create(&ld, &l).code == NHAL_ERR_INVALID_ARGUMENT && !l);
    ld.bindings = &tex32;
    CHECK(G->group_layout_create(&ld, &l).code == NHAL_ERR_INVALID_ARGUMENT && !l);
    ld.bindings = &tex31;
    CHECK_OK(G->group_layout_create(&ld, &l));
    G->group_layout_destroy(l);
}

static bool setup(void) {
    g_gsh = make_shader(nhal_shader_gbuffer(), "gbuffer");
    g_lsh = make_shader(nhal_shader_lighting(), "lighting");
    if (!g_gsh || !g_lsh) return false;

    nhal_gfx_render_pipeline_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.shader = g_gsh;
    rp.vertex_entry = "tri";
    rp.fragment_entry = "gbuf";
    rp.color_count = TARGETS;
    for (int i = 0; i < TARGETS; ++i) {
        g_formats[i] = (k_formats[i] == NHAL_GFX_FORMAT_RGBA16_UNORM && !g_unorm16) ? NHAL_GFX_FORMAT_RGBA16_FLOAT : k_formats[i];
        rp.colors[i].format = g_formats[i];
        const nhal_gfx_texture_desc td = { S, S, g_formats[i], NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC,
                                           0, 0, 0, 0 };
        CHECK_OK(G->texture_create(&td, &g_t[i]));
        g_rb[i] = make_buffer(ROW * S, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    }
    CHECK_OK(G->render_pipeline_create(&rp, &g_gbuf));

    /* Lighting: alle Bindungen als Slot-Bindungen (Gruppe 0) */
    nhal_gfx_binding_desc b[NHAL_SHADER_LIGHTING_BINDING_COUNT];
    for (uint32_t i = 0; i < NHAL_SHADER_LIGHTING_BINDING_COUNT; ++i) {
        CHECK(nhal_shader_lighting_bindings[i].group == 0);
        b[i] = nhal_shader_lighting_bindings[i].desc;
    }
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = g_lsh;
    cp.entry = nhal_shader_lighting_entries[0].name;
    cp.bindings = b;
    cp.binding_count = NHAL_SHADER_LIGHTING_BINDING_COUNT;
    memcpy(cp.workgroup_size, nhal_shader_lighting_entries[0].threads, sizeof cp.workgroup_size);
    CHECK_OK(G->compute_pipeline_create(&cp, &g_light));

    for (int k = 0; k < TEXTURES; ++k) { /* 1×1, Rot = 10·(k+1) */
        const nhal_gfx_texture_desc td = { 1, 1, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                           NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST, 0, 0, 0, 0 };
        CHECK_OK(G->texture_create(&td, &g_src[k]));
        const uint8_t px[4] = { (uint8_t)(10 * (k + 1)), 0, 0, 255 };
        if (g_src[k]) CHECK_OK(G->texture_write(g_src[k], px, 4));
        nhal_gfx_sampler_desc sd;
        memset(&sd, 0, sizeof sd);
        sd.filter = (k & 1) ? NHAL_GFX_FILTER_LINEAR : NHAL_GFX_FILTER_NEAREST;
        CHECK_OK(G->sampler_create(&sd, &g_smp[k]));
    }
    const float light[64] = { 2.0f };
    g_uni = make_buffer(sizeof light, NHAL_GFX_BUFFER_UNIFORM, light);
    g_out = make_buffer(256, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    return g_gbuf && g_light && g_uni && g_out;
}

static void record(void) {
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    nhal_gfx_render_pass_desc rp;
    memset(&rp, 0, sizeof rp);
    rp.color_count = TARGETS;
    for (int i = 0; i < TARGETS; ++i) rp.colors[i].texture = g_t[i];
    nhal_gfx_pass* p = G->render_pass_begin(c, &rp);
    G->pass_set_pipeline(p, g_gbuf);
    G->pass_draw(p, 3, 1, 0, 0);
    G->pass_end(p);

    p = G->compute_pass_begin(c, NULL);
    G->pass_set_pipeline(p, g_light);
    for (uint32_t i = 0; i < NHAL_SHADER_LIGHTING_BINDING_COUNT; ++i) {
        const nhal_shader_binding* sb = &nhal_shader_lighting_bindings[i];
        const char* n = sb->name;
        const int k = (n[0] == 's' || n[0] == 't') ? atoi(n + 1) : 0;
        switch (sb->desc.kind) {
        case NHAL_GFX_BIND_SAMPLER: G->pass_set_sampler(p, sb->desc.slot, g_smp[k]); break;
        case NHAL_GFX_BIND_SAMPLED_TEXTURE: G->pass_set_texture(p, sb->desc.slot, g_src[k]); break;
        case NHAL_GFX_BIND_UNIFORM_BUFFER: G->pass_set_buffer(p, sb->desc.slot, g_uni, 0, 16); break;
        case NHAL_GFX_BIND_STORAGE_BUFFER: G->pass_set_buffer(p, sb->desc.slot, g_out, 0, 0); break;
        default: CHECK(false); break;
        }
    }
    G->pass_dispatch(p, 1, 1, 1);
    G->pass_end(p);

    for (int i = 0; i < TARGETS; ++i) G->commands_copy_texture_to_buffer(c, g_t[i], g_rb[i], 0, ROW);
    CHECK_OK(G->commands_submit(c, &g_last));
    for (int i = 0; i < TARGETS; ++i) read_back(g_rb[i], ROW * S, g_px[i]);
    read_back(g_out, sizeof g_out_v, g_out_v);
}

static uint16_t u16_at(const uint8_t* p, int i) { return (uint16_t)(p[2 * i] | (p[2 * i + 1] << 8)); }

static void verify(void) {
    /* Pixel (1,1) jedes Ziels */
    const uint8_t* a = g_px[0] + ROW + 4 * 1;
    CHECK(a[0] == 255 && (a[1] == 127 || a[1] == 128) && a[2] == 0 && a[3] == 255);
    const uint8_t* r = g_px[1] + ROW + 2 * 1;
    CHECK(u16_at(r, 0) == 0x3400); /* 0.25 */
    const uint8_t* m = g_px[2] + ROW + 4 * 1;
    CHECK(u16_at(m, 0) == 0x3800 && u16_at(m, 1) == 0xC000); /* 0.5, -2 */
    const uint8_t* n = g_px[3] + ROW + 8 * 1;
    if (g_unorm16) {
        CHECK(u16_at(n, 0) == 16384 && u16_at(n, 1) == 32768 && u16_at(n, 2) == 49151 && u16_at(n, 3) == 65535);
    } else {
        CHECK(u16_at(n, 0) == 0x3400 && u16_at(n, 1) == 0x3800 && u16_at(n, 2) == 0x3A00 && u16_at(n, 3) == 0x3C00);
    }
    const uint8_t* e = g_px[4] + ROW + 8 * 1;
    CHECK(u16_at(e, 0) == 0x3E00 && u16_at(e, 1) == 0x4000 && u16_at(e, 2) == 0xBC00 && u16_at(e, 3) == 0x3000);

    float sum = 0.0f; /* Σ 10·(k+1)/255 = 780/255 */
    for (int k = 0; k < TEXTURES; ++k) sum += (float)(10 * (k + 1)) / 255.0f;
    CHECK(fabsf(g_out_v[0] - 2.0f * sum) < 1e-3f);
    CHECK(fabsf(g_out_v[1] - 120.0f / 255.0f) < 1e-4f);
    printf("gfx_limits_test: G-Buffer mit 5 Farbzielen (R16F, RG16F, %s, RGBA16F) und Lighting mit 12 Texturen, "
           "12 Samplern, Ausgabe auf Slot 20 richtig (%.4f)\n",
           g_unorm16 ? "RGBA16_UNORM" : "RGBA16F statt RGBA16_UNORM", (double)g_out_v[0]);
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
                fprintf(stderr, "gfx_limits_test: Gerät kam nicht\n");
                ++g_failures;
                finish();
            }
            return;
        }
        if (s.code != NHAL_OK) {
            printf("gfx_limits_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        check_limits();
        if (!setup()) {
            finish();
            return;
        }
        record();
        g_step = 1;
        g_frames = 0;
        return;
    }
    case 1:
        if (g_pending > 0 || G->completed() < g_last) {
            if (g_frames > 1200) {
                fprintf(stderr, "gfx_limits_test: Lesen oder Fortschritt kam nicht (%d offen)\n", g_pending);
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
    const nhal_request req[] = { { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("gfx_limits_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    if (!G) return check_report("gfx_limits_test");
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
