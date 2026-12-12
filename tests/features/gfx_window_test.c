/*
 * gfx.device mit window.basic: Oberfläche direkt aus einer NHAL-Fenster-ID
 * (NHAL_GFX_SURFACE_WINDOW), ohne native Handles in der App. Prüft die
 * Fehlerwege, malt ein Bild grün und liest ein Pixel zurück.
 * Läuft über window.basic run(), damit es auch im Browser geht.
 */
#include "nhal/features/gfx/device.h"
#include "nhal/features/window/basic.h"
#include "check.h"

#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_window_basic_v1* W;
static uint32_t g_win;
static nhal_gfx_surface* g_surface;
static nhal_gfx_buffer* g_readback;
static uint8_t g_pixel[4];
static uint32_t g_pw, g_ph, g_row;
static int g_step, g_tries;
static bool g_reading, g_read_ok;
static int g_rc;

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    g_read_ok = s.code == NHAL_OK;
    g_reading = false;
}

static bool stop(const char* why) {
    if (why) printf("gfx_window_test: %s\n", why);
    if (g_readback) G->buffer_destroy(g_readback);
    if (g_surface) G->surface_destroy(g_surface);
    if (g_win) W->destroy(g_win);
    g_readback = NULL;
    g_surface = NULL;
    g_win = 0;
    return false;
}

static void errors(void) {
    nhal_gfx_surface* s = NULL;
    const nhal_gfx_surface_desc none = { NHAL_GFX_SURFACE_WINDOW, NULL };
    CHECK(G->surface_create(&none, &s).code == NHAL_ERR_INVALID_ARGUMENT && !s);
    const nhal_gfx_window_ref no_table = { NULL, g_win };
    const nhal_gfx_surface_desc d1 = { NHAL_GFX_SURFACE_WINDOW, (void*)&no_table };
    CHECK(G->surface_create(&d1, &s).code == NHAL_ERR_INVALID_ARGUMENT && !s);
    const nhal_gfx_window_ref unknown = { W, 9999u };
    const nhal_gfx_surface_desc d2 = { NHAL_GFX_SURFACE_WINDOW, (void*)&unknown };
    CHECK(G->surface_create(&d2, &s).code == NHAL_ERR_NOT_FOUND && !s);
}

/* Ein Schritt pro Bild; false = fertig. */
static bool loop_frame(void* user) {
    (void)user;
    G->poll();
    switch (g_step) {
    case 0: { /* Gerät bereit? (Web: asynchron) */
        const nhal_status r = G->ready();
        if (r.code == NHAL_ERR_BUSY) return true;
        if (r.code) return stop(r.reason);
#ifdef __EMSCRIPTEN__
        if (EM_ASM_INT({ return globalThis.nhalNoCanvasReadback ? 1 : 0; }))
            return stop("übersprungen – dieser Browser kann Canvas und Zurücklesen nicht auf einer Seite (Chrome ohne GPU)");
#endif
        const nhal_window_desc wd = { "NHAL-Oberfläche", 64, 48, NHAL_WINDOW_NO_ACTIVATE, NULL };
        const nhal_status c = W->create(&wd, &g_win);
        if (c.code == NHAL_ERR_UNAVAILABLE) return stop("keine Fensteroberfläche – übersprungen");
        CHECK_OK(c);
        if (!g_win) return stop(NULL);
        errors();
        const nhal_gfx_window_ref ref = { W, g_win };
        const nhal_gfx_surface_desc sd = { NHAL_GFX_SURFACE_WINDOW, (void*)&ref };
        const nhal_status s = G->surface_create(&sd, &g_surface);
        if (s.code == NHAL_ERR_UNAVAILABLE || s.code == NHAL_ERR_UNSUPPORTED) return stop(s.reason);
        CHECK_OK(s);
        if (!g_surface) return stop(NULL);
        nhal_window_size ws;
        CHECK_OK(W->size(g_win, &ws));
        g_pw = ws.pixel_width ? ws.pixel_width : 64;
        g_ph = ws.pixel_height ? ws.pixel_height : 48;
        CHECK_OK(G->surface_configure(g_surface, g_pw, g_ph, true));
        g_row = (g_pw * 4u + 255u) / 256u * 256u;
        const nhal_gfx_buffer_desc rd = { (uint64_t)g_row * g_ph, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC };
        CHECK_OK(G->buffer_create(&rd, NULL, &g_readback));
        g_step = 1;
        return true;
    }
    case 1: { /* ein Bild: grün löschen, zurücklesen, zeigen */
        W->poll_events();
        nhal_input_event e;
        while (W->next_event(&e)) {}
        nhal_gfx_texture* frame = NULL;
        const nhal_status as = G->surface_acquire(g_surface, &frame);
        if (as.code == NHAL_ERR_BUSY) {
            if (++g_tries < 200) return true;
            return stop("Oberfläche liefert keine Textur – übersprungen");
        }
        CHECK_OK(as);
        if (!frame) return stop(NULL);
        nhal_gfx_commands* c = NULL;
        CHECK_OK(G->commands_begin(&c));
        const nhal_gfx_render_pass_desc pd = { .color_count = 1,
                                               .colors = { { .texture = frame, .clear_color = { 0.0f, 1.0f, 0.0f, 1.0f } } } };
        G->pass_end(G->render_pass_begin(c, &pd));
        G->commands_copy_texture_to_buffer(c, frame, g_readback, 0, g_row);
        CHECK_OK(G->commands_submit(c, NULL));
        CHECK_OK(G->surface_present(g_surface));
        g_reading = true;
        CHECK_OK(G->buffer_read(g_readback, 0, sizeof g_pixel, g_pixel, read_done, NULL));
        g_step = 2;
        return true;
    }
    default: /* auf das Zurücklesen warten */
        if (g_reading) return true;
        if (g_read_ok) {
            CHECK(g_pixel[0] == 0 && g_pixel[1] == 255 && g_pixel[2] == 0 && g_pixel[3] == 255);
            printf("gfx_window_test: Oberfläche aus Fenster-ID, %u×%u Pixel, grün zurückgelesen\n", g_pw, g_ph);
        }
        /* Oberfläche weg, Fenster weg: danach kennt NHAL die ID nicht mehr. */
        stop(NULL);
        const nhal_gfx_window_ref gone = { W, 1u };
        const nhal_gfx_surface_desc sd = { NHAL_GFX_SURFACE_WINDOW, (void*)&gone };
        nhal_gfx_surface* s = NULL;
        const nhal_status after = G->surface_create(&sd, &s);
        CHECK(after.code == NHAL_ERR_NOT_FOUND && !s);
        if (s) G->surface_destroy(s);
        return false;
    }
}

static void loop_done(void* user) {
    (void)user;
    nhal_shutdown(g_ctx);
    g_rc = check_report("gfx_window_test");
}

int main(void) {
    const nhal_request req[2] = { { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED }, { NHAL_FEATURE_WINDOW_BASIC, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 2 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("gfx_window_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    W = nhal_get_window_basic_v1(g_ctx);
    if (!G || !W) return check_report("gfx_window_test");
    CHECK_OK(W->run(loop_frame, loop_done, NULL));
    return g_rc; /* Web: run() kehrt sofort zurück, das Ergebnis meldet loop_done */
}
