/*
 * gfx.allocator: Heap (Ausrichtung, Lücken wiederverwenden, Zusammenfassen,
 * eigener Puffer für Großes, max_blocks, verzögertes Freigeben) und Ring
 * (voll bei Frames in Flight, frei nach completed()). Dazu echte GPU-Daten:
 * drei Bereiche eines Blocks bekommen verschiedene Werte und werden zurückgelesen.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx/allocator.h"
#include "check.h"

#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_gfx_allocator_v1* A;
static nhal_gfx_heap* g_heap;
static nhal_gfx_ring *g_full, *g_ring;
static nhal_gfx_range g_r[3], g_deferred;
static nhal_gfx_buffer* g_readback;
static uint32_t g_out[3][64];
static uint64_t g_serial;
static int g_step, g_frames, g_pending;
static bool g_finished;
static int g_rc;

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void finish(void) {
    if (A) {
        A->heap_destroy(g_heap);
        A->ring_destroy(g_full);
        A->ring_destroy(g_ring);
    }
    if (G) {
        G->buffer_destroy(g_readback);
        char msg[256];
        while (G->take_error(msg, sizeof msg)) {
            fprintf(stderr, "gfx_alloc_test: GPU meldet: %s\n", msg);
            ++g_failures;
        }
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("gfx_alloc_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

static uint64_t submit_empty(void) {
    nhal_gfx_commands* c = NULL;
    uint64_t s = 0;
    CHECK_OK(G->commands_begin(&c));
    CHECK_OK(G->commands_submit(c, &s));
    return s;
}

static void step0(void) {
    const uint32_t usage = NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC;
    const nhal_gfx_heap_desc hd = { 65536, usage, 3 };
    CHECK_OK(A->heap_create(G, &hd, &g_heap));
    if (!g_heap) return;
    nhal_gfx_range bad;
    CHECK(A->heap_alloc(g_heap, 16, 3, &bad).code == NHAL_ERR_INVALID_ARGUMENT);
    for (int i = 0; i < 3; ++i) CHECK_OK(A->heap_alloc(g_heap, 256, 256, &g_r[i]));
    CHECK(g_r[0].buffer && g_r[0].buffer == g_r[1].buffer && g_r[1].buffer == g_r[2].buffer);
    for (int i = 0; i < 3; ++i) CHECK(g_r[i].offset % 256 == 0 && g_r[i].size == 256);
    CHECK(g_r[0].offset != g_r[1].offset && g_r[1].offset != g_r[2].offset && g_r[0].offset != g_r[2].offset);

    /* Lücke wiederverwenden, kleine Ausrichtung */
    nhal_gfx_range a, b;
    CHECK_OK(A->heap_alloc(g_heap, 1000, 4, &a));
    const uint64_t hole = a.offset;
    A->heap_free(g_heap, &a);
    CHECK_OK(A->heap_alloc(g_heap, 500, 4, &b));
    CHECK(b.offset == hole);
    A->heap_free(g_heap, &b);

    /* Groß → eigener Puffer; max_blocks */
    nhal_gfx_range big, big2, big3;
    CHECK_OK(A->heap_alloc(g_heap, 100000, 256, &big));
    CHECK(big.buffer != g_r[0].buffer && big.offset == 0);
    CHECK_OK(A->heap_alloc(g_heap, 100000, 256, &big2));
    CHECK(A->heap_alloc(g_heap, 100000, 256, &big3).code == NHAL_ERR_OUT_OF_MEMORY); /* 3 Blöcke */
    nhal_gfx_heap_stats st;
    A->heap_stats(g_heap, &st);
    CHECK(st.blocks == 3 && st.allocations == 5);
    A->heap_free(g_heap, &big);
    A->heap_free(g_heap, &big2);
    A->heap_stats(g_heap, &st);
    CHECK(st.blocks == 1 && st.allocations == 3 && st.used == 768);

    /* GPU-Daten in drei Bereiche desselben Puffers */
    for (int i = 0; i < 3; ++i) {
        uint32_t v[64];
        for (int k = 0; k < 64; ++k) v[k] = 0x1000u * (uint32_t)(i + 1) + (uint32_t)k;
        CHECK_OK(G->buffer_write(g_r[i].buffer, g_r[i].offset, v, sizeof v));
    }
    const nhal_gfx_buffer_desc rd = { sizeof g_out, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC };
    CHECK_OK(G->buffer_create(&rd, NULL, &g_readback));
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    for (int i = 0; i < 3; ++i) G->commands_copy_buffer(c, g_r[i].buffer, g_r[i].offset, g_readback, (uint64_t)i * 256u, 256);
    CHECK_OK(G->commands_submit(c, &g_serial));
    CHECK_OK(G->buffer_read(g_readback, 0, sizeof g_out, g_out, read_done, NULL));
    ++g_pending;

    /* Verzögertes Freigeben bis g_serial */
    CHECK_OK(A->heap_alloc(g_heap, 4096, 256, &g_deferred));
    A->heap_free_after(g_heap, &g_deferred, g_serial + 1000000u); /* nie erreicht */
    A->heap_stats(g_heap, &st);
    CHECK(st.pending_frees == 1 && st.allocations == 4);

    /* Ring: Frames in Flight füllen ihn */
    const nhal_gfx_ring_desc rdsc = { 1024, NHAL_GFX_BUFFER_UNIFORM | NHAL_GFX_BUFFER_COPY_DST };
    CHECK_OK(A->ring_create(G, &rdsc, &g_full));
    nhal_gfx_range x;
    CHECK_OK(A->ring_alloc(g_full, 400, 256, &x));
    CHECK(x.offset == 0);
    CHECK_OK(A->ring_alloc(g_full, 300, 256, &x));
    CHECK(x.offset == 512);
    A->ring_end_frame(g_full, g_serial + 1000000u); /* nie fertig */
    CHECK(A->ring_alloc(g_full, 400, 256, &x).code == NHAL_ERR_BUSY);
    CHECK(A->ring_used(g_full) == 812);
    CHECK_OK(A->ring_create(G, &rdsc, &g_ring));
    CHECK_OK(A->ring_alloc(g_ring, 700, 256, &x));
    A->ring_end_frame(g_ring, submit_empty());
}

static void verify(void) {
    for (int i = 0; i < 3; ++i) {
        int wrong = 0;
        for (int k = 0; k < 64; ++k) wrong += g_out[i][k] != 0x1000u * (uint32_t)(i + 1) + (uint32_t)k;
        CHECK(wrong == 0);
    }
    /* Ring nach completed() wieder frei */
    nhal_gfx_range x;
    CHECK_OK(A->ring_alloc(g_ring, 700, 256, &x));
    CHECK(x.offset == 0);
    /* Verzögertes Freigeben mit erreichter Nummer greift sofort bzw. beim nächsten Belegen */
    nhal_gfx_range y;
    CHECK_OK(A->heap_alloc(g_heap, 4096, 256, &y));
    A->heap_free_after(g_heap, &y, g_serial);
    nhal_gfx_heap_stats st;
    A->heap_stats(g_heap, &st);
    CHECK(st.pending_frees == 1 && st.allocations == 4); /* nur g_deferred wartet */
    A->heap_free(g_heap, &g_deferred); /* direkt freigeben nimmt es aus der Warteliste */
    A->heap_stats(g_heap, &st);
    CHECK(st.pending_frees == 0 && st.allocations == 3);
    for (int i = 0; i < 3; ++i) A->heap_free(g_heap, &g_r[i]);
    A->heap_stats(g_heap, &st);
    CHECK(st.allocations == 0 && st.used == 0 && st.largest_free == 65536); /* alles zusammengewachsen */
    printf("gfx_alloc_test: Heap, verzögertes Freigeben, Ring und GPU-Daten geprüft\n");
}

static void frame(void) {
    if (g_finished) return;
    ++g_frames;
    G->poll();
    if (g_step == 0) {
        const nhal_status s = G->ready();
        if (s.code == NHAL_ERR_BUSY && g_frames < 1200) return;
        if (s.code != NHAL_OK) {
            printf("gfx_alloc_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        step0();
        g_step = 1;
        g_frames = 0;
        return;
    }
    if (g_pending > 0 || G->completed() < g_serial + 1u) {
        if (g_frames > 1200) {
            fprintf(stderr, "gfx_alloc_test: GPU kam nicht voran\n");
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
        { NHAL_FEATURE_GFX_ALLOCATOR, 1u, NHAL_REQUIRED },
    };
    const nhal_manifest m = { req, 2 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("gfx_alloc_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    A = nhal_get_gfx_allocator_v1(g_ctx);
    if (!G || !A) return check_report("gfx_alloc_test");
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
