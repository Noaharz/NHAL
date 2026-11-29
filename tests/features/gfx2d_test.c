/*
 * gfx2d.batch: Rechteck, Sprite (Textur, nearest), Tilemap, eingebaute Schrift,
 * Dreiecke mit Clip-Rechteck, Messen und Überlauf. Gezeichnet in eine 64×64-
 * Textur, zurückgelesen und pixelweise geprüft. Zustandsmaschine wie gfx_test
 * (im Browser kommen Gerät und Lesen erst in der Ereignisschleife).
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx2d/batch.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

enum { W = 64, H = 64, ROW = 256 };

#define RED 0xFF0000FFu
#define GREEN 0xFF00FF00u
#define BLUE 0xFFFF0000u
#define WHITE 0xFFFFFFFFu
#define YELLOW 0xFF00FFFFu
#define CYAN 0xFFFFFF00u

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_gfx2d_batch_v1* B;
static nhal_gfx2d_batch *g_batch, *g_small;
static nhal_gfx_texture *g_target, *g_checker, *g_atlas;
static nhal_gfx_buffer* g_readback;
static uint8_t g_px[ROW * H];
static int g_step, g_frames, g_pending;
static bool g_finished;
static int g_rc;

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void finish(void) {
    if (G) {
        char msg[256];
        while (G->take_error(msg, sizeof msg)) {
            fprintf(stderr, "gfx2d_test: GPU meldet: %s\n", msg);
            ++g_failures;
        }
        if (B) {
            B->destroy(g_batch);
            B->destroy(g_small);
        }
        G->texture_destroy(g_target);
        G->texture_destroy(g_checker);
        G->texture_destroy(g_atlas);
        G->buffer_destroy(g_readback);
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("gfx2d_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

static nhal_gfx_texture* texture(uint32_t w, uint32_t h, const uint32_t* px) {
    nhal_gfx_texture* t = NULL;
    const nhal_gfx_texture_desc d = { w, h, NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST, 1 };
    CHECK_OK(G->texture_create(&d, &t));
    if (t) CHECK_OK(G->texture_write(t, px, w * 4u));
    return t;
}

static void record(void) {
    const nhal_gfx2d_desc bd = { NHAL_GFX_FORMAT_RGBA8_UNORM, 1, NHAL_GFX_FILTER_NEAREST, 0, 0 };
    CHECK_OK(B->create(G, &bd, &g_batch));
    const nhal_gfx2d_desc small = { NHAL_GFX_FORMAT_RGBA8_UNORM, 1, NHAL_GFX_FILTER_NEAREST, 8, 12 };
    CHECK_OK(B->create(G, &small, &g_small));
    const nhal_gfx_texture_desc td = { W, H, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC, 1 };
    CHECK_OK(G->texture_create(&td, &g_target));
    const uint32_t checker[4] = { RED, GREEN, BLUE, WHITE };
    g_checker = texture(2, 2, checker);
    const uint32_t atlas[2] = { YELLOW, CYAN };
    g_atlas = texture(2, 1, atlas);
    const nhal_gfx_buffer_desc rd = { ROW * H, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC };
    CHECK_OK(G->buffer_create(&rd, NULL, &g_readback));
    if (!g_batch || !g_small || !g_target || !g_checker || !g_atlas || !g_readback) return;

    const nhal_gfx2d_font* font = B->font_builtin(g_batch);
    float h = 0;
    CHECK(B->measure(g_batch, font, 2.0f, "Hi", &h) == 24.0f && h == 18.0f);
    CHECK(B->measure(g_batch, font, 1.0f, "Ä\nÖüß€", &h) == 24.0f && h == 18.0f); /* UTF-8, zwei Zeilen */

    B->begin(g_batch, W, H);
    B->rect(g_batch, 0, 0, 32, 64, RED);
    B->text(g_batch, font, 2, 2, 2.0f, WHITE, "H");
    const nhal_gfx2d_rect clip = { 0, 40, 8, 8 };
    B->set_clip(g_batch, &clip);
    const nhal_gfx2d_vertex tri[3] = { { -64, -64, 0, 0, GREEN }, { 200, -64, 0, 0, GREEN }, { -64, 200, 0, 0, GREEN } };
    const uint32_t idx[3] = { 0, 1, 2 };
    B->triangles(g_batch, NULL, tri, 3, idx, 3);
    B->set_clip(g_batch, NULL);
    const nhal_gfx2d_sprite sp = { 32, 0, 32, 32, { 0, 0, 0, 0 }, 0, 0, 0, 0 };
    B->sprite(g_batch, g_checker, &sp);
    const uint16_t tiles[4] = { 0, 1, 1, 0xFFFF };
    const nhal_gfx2d_tilemap map = { g_atlas, 2, 1, tiles, 2, 2, 32, 32, 16, 16, 0 };
    B->tilemap(g_batch, &map);

    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    const nhal_gfx_render_pass_desc pd = { .color_count = 1, .colors = { { .texture = g_target, .clear_color = { 0, 0, 0, 1 } } } };
    nhal_gfx_pass* p = G->render_pass_begin(c, &pd);
    CHECK_OK(B->end(g_batch, p));
    /* Überlauf: zwei Rechtecke passen (8 Vertices), das dritte nicht. */
    B->begin(g_small, W, H);
    for (int i = 0; i < 3; ++i) B->rect(g_small, 60, 60, 1, 1, BLUE);
    CHECK(B->end(g_small, p).code == NHAL_ERR_OUT_OF_MEMORY);
    G->pass_end(p);
    G->commands_copy_texture_to_buffer(c, g_target, g_readback, 0, ROW);
    CHECK_OK(G->commands_submit(c, NULL));
    CHECK_OK(G->buffer_read(g_readback, 0, sizeof g_px, g_px, read_done, NULL));
    ++g_pending;
}

static uint32_t px(int x, int y) {
    const uint8_t* p = &g_px[y * ROW + x * 4];
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void expect(int x, int y, uint32_t want, const char* what) {
    const uint32_t got = px(x, y);
    if (got != want) {
        fprintf(stderr, "gfx2d_test: %s bei (%d,%d): 0x%08X statt 0x%08X\n", what, x, y, got, want);
        ++g_failures;
    }
}

static void verify(void) {
    expect(20, 30, RED, "Rechteck");
    expect(2, 2, WHITE, "Text H oben links");
    expect(4, 2, RED, "Text H Lücke");
    expect(4, 8, WHITE, "Text H Querstrich");
    expect(2, 44, GREEN, "Dreieck im Clip");
    expect(10, 44, RED, "Dreieck außerhalb des Clips");
    expect(2, 38, RED, "Dreieck über dem Clip");
    expect(36, 4, RED, "Sprite oben links");
    expect(60, 4, GREEN, "Sprite oben rechts");
    expect(36, 28, BLUE, "Sprite unten links");
    expect(60, 28, WHITE, "Sprite unten rechts");
    expect(36, 36, YELLOW, "Kachel 0");
    expect(60, 36, CYAN, "Kachel 1");
    expect(36, 60, CYAN, "Kachel 1 unten");
    expect(56, 56, 0xFF000000u, "leere Kachel");
    expect(60, 60, BLUE, "Überlauf-Batch zeichnet, was passt");
    printf("gfx2d_test: Rechteck, Text, Clip, Sprite, Tilemap, Überlauf geprüft\n");
}

static void frame(void) {
    if (g_finished) return;
    ++g_frames;
    G->poll();
    if (g_step == 0) {
        const nhal_status s = G->ready();
        if (s.code == NHAL_ERR_BUSY && g_frames < 1200) return;
        if (s.code != NHAL_OK) {
            printf("gfx2d_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        record();
        g_step = 1;
        g_frames = 0;
        if (!g_pending) finish();
        return;
    }
    if (g_pending > 0) {
        if (g_frames > 1200) {
            fprintf(stderr, "gfx2d_test: Lesen kam nicht zurück\n");
            ++g_failures;
            finish();
        }
        return;
    }
    verify();
    finish();
}

int main(void) {
    const nhal_request req[] = {
        { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED },
        { NHAL_FEATURE_GFX2D_BATCH, 1u, NHAL_REQUIRED },
    };
    const nhal_manifest m = { req, 2 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("gfx2d_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    B = nhal_get_gfx2d_batch_v1(g_ctx);
    if (!G || !B) return check_report("gfx2d_test");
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
