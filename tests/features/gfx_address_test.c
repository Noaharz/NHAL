/*
 * gfx.buffer_address und gfx.atomics64, beide optional:
 *   - Adressen: Eine Tabelle (Storage-Puffer) enthält die Adressen eines
 *     Vertex- und eines Index-Puffers je Mesh; der Shader liest nur über
 *     diese Zeiger und schreibt zusätzlich über einen Zeiger aus den
 *     Push-Konstanten. Die Puffer hinter den Zeigern meldet pass_use an.
 *   - 64-Bit-Min/Max: 256 Threads schreiben (Schlüssel << 32 | ID) atomar in
 *     zwei Zellen; verglichen mit dem Ergebnis auf der CPU.
 * Shader: features/slang/address.slang und atomics64.slang (./nhal shader).
 * Fehlt ein Feature (Web, D3D12 ohne Zeiger, ältere GPU), wird sein Teil
 * übersprungen.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx/atomics64.h"
#include "nhal/features/gfx/buffer_address.h"
#include "nhal/features/gfx/device.h"
#include "check.h"
#include "features/slang/gen/nhal_shader_address.h"
#include "features/slang/gen/nhal_shader_atomics64.h"

#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

enum { N = 256, VERTS = 16 };

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_gfx_buffer_address_v1* A;
static const nhal_gfx_atomics64_v1* X;
static int g_step, g_frames, g_pending;
static bool g_finished;
static int g_rc;
static uint64_t g_last;

static nhal_gfx_shader *g_ash, *g_xsh;
static nhal_gfx_pipeline *g_gather, *g_minmax;
static nhal_gfx_buffer *g_verts[2], *g_idx[2], *g_table, *g_out, *g_extra, *g_cells;
static float g_out_v[N], g_extra_v[N];
static uint64_t g_cells_v[2];
static uint32_t g_indices[2][N];

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void drain_errors(void) {
    char msg[256];
    while (G->take_error(msg, sizeof msg)) {
        fprintf(stderr, "gfx_address_test: GPU meldet: %s\n", msg);
        ++g_failures;
    }
}

static void finish(void) {
    if (G) {
        drain_errors();
        nhal_gfx_buffer* bufs[] = { g_verts[0], g_verts[1], g_idx[0], g_idx[1], g_table, g_out, g_extra, g_cells };
        for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; ++i) G->buffer_destroy(bufs[i]);
        G->pipeline_destroy(g_gather);
        G->pipeline_destroy(g_minmax);
        G->shader_destroy(g_ash);
        G->shader_destroy(g_xsh);
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("gfx_address_test");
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
        fprintf(stderr, "gfx_address_test: Shader %s: %s\n", name, s.reason);
        ++g_failures;
    }
    return sh;
}

static void read_back(nhal_gfx_buffer* b, uint64_t size, void* dst) {
    CHECK_OK(G->buffer_read(b, 0, size, dst, read_done, NULL));
    ++g_pending;
}

static nhal_gfx_pipeline* compute_pipeline(nhal_gfx_shader* sh, const nhal_shader_entry* e, const nhal_shader_binding* sb,
                                           uint32_t count, uint32_t constants) {
    nhal_gfx_binding_desc b[8];
    for (uint32_t i = 0; i < count && i < 8u; ++i) {
        CHECK(sb[i].group == 0);
        b[i] = sb[i].desc;
    }
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = sh;
    cp.entry = e->name;
    cp.bindings = b;
    cp.binding_count = count;
    cp.constants_size = constants;
    memcpy(cp.workgroup_size, e->threads, sizeof cp.workgroup_size);
    nhal_gfx_pipeline* p = NULL;
    CHECK_OK(G->compute_pipeline_create(&cp, &p));
    return p;
}

/* Adressen: Puffer, Tabelle, Pipeline und Dispatch. */
static void run_address(nhal_gfx_commands* c) {
    g_ash = make_shader(nhal_shader_address(), "address");
    if (!g_ash) return;
    g_gather = compute_pipeline(g_ash, &nhal_shader_address_entries[0], nhal_shader_address_bindings,
                                NHAL_SHADER_ADDRESS_BINDING_COUNT, NHAL_SHADER_ADDRESS_CONSTANTS_SIZE);
    for (int m = 0; m < 2; ++m) {
        float v[VERTS];
        for (int i = 0; i < VERTS; ++i) v[i] = (float)(100 * (m + 1) + i);
        for (int i = 0; i < N; ++i) g_indices[m][i] = (uint32_t)((i * 5 + m) % VERTS);
        g_verts[m] = make_buffer(sizeof v, NHAL_GFX_BUFFER_STORAGE, v);
        g_idx[m] = make_buffer(sizeof g_indices[m], NHAL_GFX_BUFFER_STORAGE, g_indices[m]);
    }
    if (!g_gather || !g_verts[0] || !g_verts[1] || !g_idx[0] || !g_idx[1]) return;
    const uint64_t table[4] = { A->address(g_verts[0]), A->address(g_idx[0]), A->address(g_verts[1]), A->address(g_idx[1]) };
    for (int i = 0; i < 4; ++i) CHECK(table[i] != 0);
    CHECK(table[0] != table[2] && A->address(NULL) == 0);
    g_table = make_buffer(sizeof table, NHAL_GFX_BUFFER_STORAGE, table);
    g_out = make_buffer(sizeof g_out_v, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    g_extra = make_buffer(sizeof g_extra_v, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC, NULL);
    if (!g_table || !g_out || !g_extra) return;

    struct {
        uint64_t extra;
        uint32_t count, pad;
    } k = { A->address(g_extra), N, 0 };
    CHECK(NHAL_SHADER_ADDRESS_CONSTANTS_SIZE == sizeof k);
    nhal_gfx_pass* p = G->compute_pass_begin(c, NULL);
    G->pass_set_pipeline(p, g_gather);
    G->pass_set_constants(p, &k, sizeof k);
    G->pass_set_buffer(p, 0, g_table, 0, 0);
    G->pass_set_buffer(p, 1, g_out, 0, 0);
    for (int m = 0; m < 2; ++m) {
        A->pass_use(p, g_verts[m], false);
        A->pass_use(p, g_idx[m], false);
    }
    A->pass_use(p, g_extra, true);
    G->pass_dispatch(p, N / nhal_shader_address_entries[0].threads[0], 1, 1);
    G->pass_end(p);
}

/* 64-Bit-Min/Max */
static void run_atomics(nhal_gfx_commands* c) {
    g_xsh = make_shader(nhal_shader_atomics64(), "atomics64");
    if (!g_xsh) return;
    g_minmax = compute_pipeline(g_xsh, &nhal_shader_atomics64_entries[0], nhal_shader_atomics64_bindings,
                                NHAL_SHADER_ATOMICS64_BINDING_COUNT, 0);
    const uint64_t init[2] = { 0, UINT64_MAX };
    g_cells = make_buffer(sizeof init, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC, init);
    if (!g_minmax || !g_cells) return;
    nhal_gfx_pass* p = G->compute_pass_begin(c, NULL);
    G->pass_set_pipeline(p, g_minmax);
    G->pass_set_buffer(p, 0, g_cells, 0, 0);
    G->pass_dispatch(p, N / nhal_shader_atomics64_entries[0].threads[0], 1, 1);
    G->pass_end(p);
}

static void verify(void) {
    if (g_gather && g_out) {
        bool ok = true;
        for (int i = 0; i < N && ok; ++i) {
            const int m = i & 1;
            const float want = (float)(100 * (m + 1)) + (float)g_indices[m][i];
            ok = g_out_v[i] == want && g_extra_v[i] == 2.0f * want;
            if (!ok) fprintf(stderr, "gfx_address_test: [%d] %g/%g statt %g\n", i, (double)g_out_v[i], (double)g_extra_v[i], (double)want);
        }
        CHECK(ok);
        if (ok) printf("gfx_address_test: Zeiger aus Tabelle und Konstanten – Vertices über Indizes gelesen, über Zeiger geschrieben\n");
    }
    if (g_minmax && g_cells) {
        uint64_t mx = 0, mn = UINT64_MAX;
        for (uint32_t i = 0; i < N; ++i) {
            const uint64_t v = ((uint64_t)((i * 7919u) % 1000u) << 32) | i;
            if (v > mx) mx = v;
            if (v < mn) mn = v;
        }
        CHECK(g_cells_v[0] == mx && g_cells_v[1] == mn);
        printf("gfx_address_test: 64-Bit-Min/Max richtig (max %llx, min %llx)\n", (unsigned long long)g_cells_v[0],
               (unsigned long long)g_cells_v[1]);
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
                fprintf(stderr, "gfx_address_test: Gerät kam nicht\n");
                ++g_failures;
                finish();
            }
            return;
        }
        if (s.code != NHAL_OK) {
            printf("gfx_address_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        nhal_gfx_info gi;
        G->info(&gi);
        printf("gfx_address_test: %s (%s)\n", gi.backend, gi.device_name);
        nhal_gfx_commands* c = NULL;
        CHECK_OK(G->commands_begin(&c));
        if (A) run_address(c);
        else printf("gfx_address_test: keine Pufferadressen – übersprungen\n");
        if (X) run_atomics(c);
        else printf("gfx_address_test: keine 64-Bit-Atomics – übersprungen\n");
        CHECK_OK(G->commands_submit(c, &g_last));
        if (g_gather && g_out && g_extra) {
            read_back(g_out, sizeof g_out_v, g_out_v);
            read_back(g_extra, sizeof g_extra_v, g_extra_v);
        }
        if (g_minmax && g_cells) read_back(g_cells, sizeof g_cells_v, g_cells_v);
        g_step = 1;
        g_frames = 0;
        return;
    }
    case 1:
        if (g_pending > 0 || G->completed() < g_last) {
            if (g_frames > 1200) {
                fprintf(stderr, "gfx_address_test: Lesen oder Fortschritt kam nicht (%d offen)\n", g_pending);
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
        { NHAL_FEATURE_GFX_BUFFER_ADDRESS, 1u, NHAL_OPTIONAL },
        { NHAL_FEATURE_GFX_ATOMICS64, 1u, NHAL_OPTIONAL },
    };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("gfx_address_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    A = nhal_get_gfx_buffer_address_v1(g_ctx);
    X = nhal_get_gfx_atomics64_v1(g_ctx);
    if (!G) return check_report("gfx_address_test");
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
