/*
 * macOS: NHAL darf sich nicht auf einen Autorelease-Pool der App verlassen.
 * Metal und AppKit geben viele Objekte „autoreleased“ zurück; eine App ohne
 * Objective-C leert auf ihrem Hauptthread nie einen Pool. Dieser Test hat
 * absichtlich keinen Pool: Er ruft jeden Weg sehr oft auf und zählt, wie viele
 * Speicherblöcke danach übrig sind. Ohne eigenen Pool in NHAL wächst die Zahl
 * um mindestens einen Block je Runde. surface_acquire/present fehlen hier:
 * Core Animation puffert dabei so viel, dass erst Tausende Bilder etwas sagen.
 */
#include "nhal/features/gfx/device.h"
#include "nhal/features/gfx/raytracing.h"
#include "nhal/features/window/basic.h"
#include "check.h"

#include <limits.h>
#include <malloc/malloc.h>
#include <string.h>

enum { WARMUP = 50, ROUNDS = 200 };

static const nhal_gfx_device_v2* G;
static const nhal_gfx_raytracing_v1* R;
static const nhal_window_basic_v1* W;
static nhal_gfx_buffer *g_a, *g_b;
static nhal_gfx_texture *g_target, *g_sampled, *g_mips;
static nhal_gfx_query_set* g_occlusion;
static nhal_gfx_accel *g_blas, *g_tlas;
static uint32_t g_win;
static int g_reads;

static void submit(nhal_gfx_commands* c) {
    uint64_t serial = 0;
    CHECK_OK(G->commands_submit(c, &serial));
    CHECK_OK(G->wait(serial, NHAL_GFX_WAIT_FOREVER));
}

static nhal_gfx_commands* begin(void) {
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    return c;
}

static void op_empty(void) { submit(begin()); }

static void op_upload(void) {
    static const uint32_t data[64];
    CHECK_OK(G->buffer_write(g_a, 0, data, sizeof data));
    CHECK_OK(G->texture_write(g_sampled, data, 16));
    submit(begin());
}

static void op_copy(void) {
    nhal_gfx_commands* c = begin();
    G->commands_copy_buffer(c, g_a, 0, g_b, 0, 256);
    submit(c);
}

static void op_render(void) {
    nhal_gfx_commands* c = begin();
    const nhal_gfx_render_pass_desc d = { .color_count = 1, .colors = { { .texture = g_target } }, .occlusion = g_occlusion };
    G->pass_end(G->render_pass_begin(c, &d));
    submit(c);
}

static void op_compute(void) {
    nhal_gfx_commands* c = begin();
    const nhal_gfx_compute_pass_desc d = { .manual_barriers = true };
    G->pass_end(G->compute_pass_begin(c, NULL));
    G->pass_end(G->compute_pass_begin(c, &d));
    submit(c);
}

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_reads;
}

static void op_read(void) {
    static uint32_t dst[64];
    ++g_reads;
    CHECK_OK(G->buffer_read(g_b, 0, sizeof dst, dst, read_done, NULL));
    while (g_reads) G->poll();
}

static void op_resources(void) {
    const nhal_gfx_buffer_desc bd = { 256, NHAL_GFX_BUFFER_COPY_DST };
    const nhal_gfx_texture_desc td = { .width = 4, .height = 4, .format = NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       .usage = NHAL_GFX_TEXTURE_SAMPLED };
    const nhal_gfx_sampler_desc sd = { .filter = NHAL_GFX_FILTER_LINEAR };
    nhal_gfx_buffer* b = NULL;
    nhal_gfx_texture* t = NULL;
    nhal_gfx_sampler* s = NULL;
    CHECK_OK(G->buffer_create(&bd, NULL, &b));
    CHECK_OK(G->texture_create(&td, &t));
    CHECK_OK(G->sampler_create(&sd, &s));
    submit(begin());
    G->buffer_destroy(b);
    G->texture_destroy(t);
    G->sampler_destroy(s);
}

static void op_raytracing(void) {
    nhal_gfx_instance in;
    memset(&in, 0, sizeof in);
    in.blas = g_blas;
    in.transform[0] = in.transform[5] = in.transform[10] = 1.0f;
    nhal_gfx_commands* c = begin();
    R->commands_build_blas(c, g_blas);
    R->commands_refit_blas(c, g_blas);
    R->commands_build_tlas(c, g_tlas, &in, 1);
    submit(c);
}

static void op_window(void) {
    nhal_window_size size;
    nhal_window_native native;
    size_t n = 0;
    CHECK_OK(W->size(g_win, &size));
    CHECK_OK(W->native(g_win, &native));
    CHECK_OK(W->set_title(g_win, "NHAL"));
    CHECK_OK(W->set_cursor(g_win, NHAL_CURSOR_HAND));
    W->focused(g_win);
    W->state(g_win);
    W->clipboard_text(NULL, 0, &n);
    W->poll_events();
}

static void op_mipmaps(void) { /* Pipeline, Sampler, Views und Zeichnen */
    nhal_gfx_commands* c = begin();
    G->commands_generate_mipmaps(c, g_mips);
    submit(c);
}

/* Was @autoreleasepool in C heißt (libobjc). */
extern void* objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void* pool);

/* Eine Messung: wie viele Speicherblöcke nach ROUNDS Runden mehr belegt sind. */
static long one_run(void (*op)(void), bool pool) {
    const size_t before = mstats().chunks_used;
    for (int i = 0; i < ROUNDS; ++i) {
        void* p = pool ? objc_autoreleasePoolPush() : NULL;
        op();
        if (p) objc_autoreleasePoolPop(p);
    }
    return (long)mstats().chunks_used - (long)before;
}

/* Treiber, Fensterserver und andere Threads im Prozess belegen nebenbei Speicher; unter Last
 * (mehrere Tests mit Fenstern gleichzeitig) wächst er bei den Fensterwegen auch mit Pool der App
 * um bis zu einen Block je Runde. Darum zählt ein Paar direkt nacheinander gemessener Läufe ohne
 * und mit Pool, die bei gleicher Last laufen: Ein Leck in NHAL wächst nur ohne Pool, um mindestens
 * einen Block je Runde (ROUNDS je Lauf). Das ruhigste von bis zu 8 Paaren entscheidet, die Grenze
 * liegt bei der Hälfte eines Lecks. Bleibt schon der Lauf ohne Pool klein, ist nichts zu prüfen. */
static void measure(const char* name, void (*op)(void)) {
    for (int i = 0; i < WARMUP; ++i) op();
    long best = LONG_MAX, best_without = 0, best_with = 0;
    for (int k = 0; k < 8 && best >= ROUNDS / 4; ++k) {
        const long w = one_run(op, false);
        const long p = w < ROUNDS / 4 ? 0 : one_run(op, true);
        if (w - p < best) {
            best = w - p;
            best_without = w;
            best_with = p;
        }
    }
    printf("mac_pool_test: %s: %+ld Blöcke in %d Runden", name, best_without, ROUNDS);
    if (best_with) printf(" (mit Pool der App %+ld)", best_with);
    printf("\n");
    CHECK(best < ROUNDS / 2);
}

int main(void) {
    const nhal_request req[] = {
        { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED },
        { NHAL_FEATURE_GFX_RAYTRACING, 1u, NHAL_OPTIONAL },
        { NHAL_FEATURE_WINDOW_BASIC, 1u, NHAL_REQUIRED },
    };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    const nhal_status st = nhal_init(&info, &ctx);
    if (st.code == NHAL_ERR_UNAVAILABLE) {
        printf("mac_pool_test: keine GPU – %s\n", st.reason);
        return 0;
    }
    CHECK_OK(st);
    G = nhal_get_gfx_device_v2(ctx);
    R = nhal_get_gfx_raytracing_v1(ctx);
    W = nhal_get_window_basic_v1(ctx);
    if (!G || !W) return check_report("mac_pool_test");

    const nhal_gfx_buffer_desc bd = { 256, NHAL_GFX_BUFFER_COPY_SRC | NHAL_GFX_BUFFER_COPY_DST };
    CHECK_OK(G->buffer_create(&bd, NULL, &g_a));
    CHECK_OK(G->buffer_create(&bd, NULL, &g_b));
    nhal_gfx_texture_desc td = { .width = 4, .height = 4, .format = NHAL_GFX_FORMAT_RGBA8_UNORM,
                                 .usage = NHAL_GFX_TEXTURE_RENDER_TARGET };
    CHECK_OK(G->texture_create(&td, &g_target));
    td.usage = NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_COPY_DST;
    CHECK_OK(G->texture_create(&td, &g_sampled));
    const nhal_gfx_texture_desc md = { .width = 16, .height = 16, .format = NHAL_GFX_FORMAT_RGBA8_UNORM,
                                       .usage = NHAL_GFX_TEXTURE_SAMPLED | NHAL_GFX_TEXTURE_RENDER_TARGET, .mip_levels = 5 };
    CHECK_OK(G->texture_create(&md, &g_mips));
    const nhal_gfx_query_set_desc qd = { .type = NHAL_GFX_QUERY_OCCLUSION, .count = 1 };
    CHECK_OK(G->query_set_create(&qd, &g_occlusion));

    measure("Befehlsliste", op_empty);
    measure("Hochladen", op_upload);
    measure("Kopieren", op_copy);
    measure("Render-Pass", op_render);
    measure("Compute-Pass", op_compute);
    measure("Zurücklesen", op_read);
    measure("Ressourcen", op_resources);
    measure("Mip-Stufen", op_mipmaps);

    nhal_gfx_buffer* verts = NULL;
    if (R) {
        static const float tri[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
        const nhal_gfx_buffer_desc vd = { sizeof tri, NHAL_GFX_BUFFER_VERTEX };
        CHECK_OK(G->buffer_create(&vd, tri, &verts));
        const nhal_gfx_blas_desc ad = { .vertices = verts, .vertex_stride = 12, .vertex_count = 3, .triangle_count = 1,
                                        .opaque = true, .allow_update = true };
        const nhal_gfx_tlas_desc tl = { .max_instances = 1 };
        CHECK_OK(R->blas_create(&ad, &g_blas));
        CHECK_OK(R->tlas_create(&tl, &g_tlas));
        measure("Raytracing", op_raytracing);
    }

    const nhal_window_desc wd = { "NHAL", 64, 48, NHAL_WINDOW_NO_ACTIVATE, NULL };
    if (W->create(&wd, &g_win).code == NHAL_OK) {
        measure("Fenster", op_window);
        W->destroy(g_win);
    }

    if (R) {
        R->accel_destroy(g_tlas);
        R->accel_destroy(g_blas);
        G->buffer_destroy(verts);
    }
    G->query_set_destroy(g_occlusion);
    G->texture_destroy(g_mips);
    G->texture_destroy(g_sampled);
    G->texture_destroy(g_target);
    G->buffer_destroy(g_b);
    G->buffer_destroy(g_a);
    nhal_shutdown(ctx);
    return check_report("mac_pool_test");
}
