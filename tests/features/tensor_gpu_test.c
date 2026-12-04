/*
 * compute.tensor_gpu: jede Rechenart auf der GPU gegen compute.tensor_basic
 * auf der CPU (relativ 1e-4), Broadcast, Transponieren, ein großer Tensor
 * über zwei Dispatch-Achsen, Fehler in den Formen.
 * Zustandsmaschine wie gfx2_test (im Browser kommen Gerät und Lesen später).
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/compute/tensor_gpu.h"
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

enum { M = 8, K = 16, N = 12, BIG = 4300000, NOUT = 9 };

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_compute_tensor_basic_v1* C;
static const nhal_compute_tensor_gpu_v1* T;
static nhal_tensor_gpu_context* g_tc;
static int g_step, g_frames, g_pending, g_rc;
static bool g_finished;

static float a[M * K], b[K * N], bt[N * K], at[K * M], bias[N], one[1] = { 1.5f };
static float cpu[NOUT][M * N];
static float gpu[NOUT][M * N];
static float* g_big;
static float* g_big_out;
static nhal_gpu_tensor* g_t[32];
static int g_nt;

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void finish(void) {
    for (int i = 0; i < g_nt; ++i) T->tensor_destroy(g_t[i]);
    if (T) T->destroy(g_tc);
    nhal_shutdown(g_ctx);
    free(g_big);
    free(g_big_out);
    g_rc = check_report("tensor_gpu_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

static nhal_gpu_tensor* mk(uint32_t rank, uint32_t s0, uint32_t s1, const float* init) {
    const uint32_t shape[NHAL_TENSOR_MAX_RANK] = { s0, s1, 0, 0 };
    nhal_gpu_tensor* t = NULL;
    CHECK_OK(T->tensor_create(g_tc, rank, shape, init, &t));
    if (t) g_t[g_nt++] = t;
    return t;
}

static nhal_tensor view(float* d, uint32_t rank, uint32_t s0, uint32_t s1) {
    nhal_tensor t;
    memset(&t, 0, sizeof t);
    t.data = d;
    t.rank = rank;
    t.shape[0] = s0;
    t.shape[1] = s1;
    return t;
}

static void setup_and_record(void) {
    for (int i = 0; i < M * K; ++i) a[i] = (float)((i * 37) % 23) / 7.0f - 1.5f;
    for (int i = 0; i < K * N; ++i) b[i] = (float)((i * 11) % 17) / 5.0f - 1.6f;
    for (int r = 0; r < K; ++r)
        for (int c = 0; c < N; ++c) bt[c * K + r] = b[r * N + c];
    for (int r = 0; r < M; ++r)
        for (int c = 0; c < K; ++c) at[c * M + r] = a[r * K + c];
    for (int i = 0; i < N; ++i) bias[i] = (float)i * 0.25f - 1.0f;

    /* CPU-Vergleich */
    nhal_tensor A = view(a, 2, M, K), B = view(b, 2, K, N), BT = view(bt, 2, N, K), AT = view(at, 2, K, M);
    nhal_tensor O[NOUT];
    for (int i = 0; i < NOUT; ++i) O[i] = view(cpu[i], 2, M, N);
    nhal_tensor BI = view(bias, 1, N, 0), ONE = view(one, 1, 1, 0);
    CHECK_OK(C->matmul(&A, &B, &O[0], 0));
    CHECK_OK(C->matmul(&A, &BT, &O[1], NHAL_TENSOR_TRANSPOSE_B));
    CHECK_OK(C->matmul(&AT, &B, &O[2], NHAL_TENSOR_TRANSPOSE_A));
    CHECK_OK(C->add(&O[0], &BI, &O[3]));
    CHECK_OK(C->mul(&O[3], &ONE, &O[4]));
    CHECK_OK(C->scale(&O[4], -0.5f, &O[5]));
    CHECK_OK(C->relu(&O[5], &O[6]));
    CHECK_OK(C->softmax(&O[3], &O[7]));
    nhal_tensor S = view(cpu[8], 1, M, 0);
    CHECK_OK(C->sum_last(&O[3], &S));

    /* GPU */
    nhal_gpu_tensor *ga = mk(2, M, K, a), *gb = mk(2, K, N, b), *gbt = mk(2, N, K, bt), *gat = mk(2, K, M, at);
    nhal_gpu_tensor *gbias = mk(1, N, 0, bias), *gone = mk(1, 1, 0, one);
    nhal_gpu_tensor* go[NOUT];
    for (int i = 0; i < 8; ++i) go[i] = mk(2, M, N, NULL);
    go[8] = mk(1, M, 0, NULL);
    g_big = (float*)malloc(sizeof(float) * BIG);
    g_big_out = (float*)malloc(sizeof(float) * BIG);
    if (!g_big || !g_big_out) return;
    for (int i = 0; i < BIG; ++i) g_big[i] = (float)(i % 1000) * 0.001f;
    nhal_gpu_tensor *gbig = mk(1, BIG, 0, g_big), *gbig_out = mk(1, BIG, 0, NULL);
    for (int i = 0; i < g_nt; ++i)
        if (!g_t[i]) return;

    /* Fehler in den Formen */
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    CHECK(T->matmul(g_tc, c, ga, ga, go[0], 0).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->add(g_tc, c, go[0], gbt, go[1]).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(T->relu(g_tc, c, go[0], go[0]).code == NHAL_ERR_INVALID_ARGUMENT); /* in place */
    CHECK(T->sum_last(g_tc, c, go[0], go[1]).code == NHAL_ERR_INVALID_ARGUMENT);

    CHECK_OK(T->matmul(g_tc, c, ga, gb, go[0], 0));
    CHECK_OK(T->matmul(g_tc, c, ga, gbt, go[1], NHAL_TENSOR_TRANSPOSE_B));
    CHECK_OK(T->matmul(g_tc, c, gat, gb, go[2], NHAL_TENSOR_TRANSPOSE_A));
    CHECK_OK(T->add(g_tc, c, go[0], gbias, go[3]));
    CHECK_OK(T->mul(g_tc, c, go[3], gone, go[4]));
    CHECK_OK(T->scale(g_tc, c, go[4], -0.5f, go[5]));
    CHECK_OK(T->relu(g_tc, c, go[5], go[6]));
    CHECK_OK(T->softmax(g_tc, c, go[3], go[7]));
    CHECK_OK(T->sum_last(g_tc, c, go[3], go[8]));
    CHECK_OK(T->add(g_tc, c, gbig, gone, gbig_out)); /* über 65535 Gruppen */
    CHECK_OK(G->commands_submit(c, NULL));
    for (int i = 0; i < NOUT; ++i) {
        CHECK_OK(T->download(go[i], gpu[i], read_done, NULL));
        ++g_pending;
    }
    CHECK_OK(T->download(gbig_out, g_big_out, read_done, NULL));
    ++g_pending;
}

static void verify(void) {
    int bad = 0;
    float worst = 0.0f;
    for (int o = 0; o < NOUT; ++o) {
        const int n = o == 8 ? M : M * N;
        for (int i = 0; i < n; ++i) {
            const float e = cpu[o][i], g = gpu[o][i];
            const float err = fabsf(e - g) / (fabsf(e) > 1.0f ? fabsf(e) : 1.0f);
            if (err > worst) worst = err;
            if (err > 1e-4f) ++bad;
        }
    }
    CHECK(bad == 0);
    int big_bad = 0;
    for (int i = 0; i < BIG; ++i) big_bad += fabsf(g_big_out[i] - (g_big[i] + 1.5f)) > 1e-5f;
    CHECK(big_bad == 0);
    char msg[256];
    char buf[256];
    while (G->take_error(buf, sizeof buf)) {
        fprintf(stderr, "tensor_gpu_test: GPU meldet: %s\n", buf);
        ++g_failures;
    }
    snprintf(msg, sizeof msg, "%d Abweichungen, größte %.2e", bad, (double)worst);
    printf("tensor_gpu_test: matmul (auch transponiert), add, mul, scale, relu, softmax, sum_last gegen CPU – %s; "
           "%d Elemente über zwei Dispatch-Achsen\n",
           msg, BIG);
}

static void frame(void) {
    if (g_finished) return;
    ++g_frames;
    G->poll();
    if (g_step == 0) {
        const nhal_status s = G->ready();
        if (s.code == NHAL_ERR_BUSY) {
            if (g_frames > 1200) {
                fprintf(stderr, "tensor_gpu_test: Gerät kam nicht\n");
                ++g_failures;
                finish();
            }
            return;
        }
        if (s.code != NHAL_OK) {
            printf("tensor_gpu_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        CHECK_OK(T->create(G, &g_tc));
        if (!g_tc) {
            finish();
            return;
        }
        setup_and_record();
        g_step = 1;
        g_frames = 0;
        return;
    }
    if (g_pending > 0) {
        if (g_frames > 3000) {
            fprintf(stderr, "tensor_gpu_test: Lesen kam nicht (%d offen)\n", g_pending);
            ++g_failures;
            finish();
        }
        return;
    }
    verify();
    finish();
}

int main(void) {
    const nhal_request req[3] = { { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED },
                                  { NHAL_FEATURE_COMPUTE_TENSOR_BASIC, 1u, NHAL_REQUIRED },
                                  { NHAL_FEATURE_COMPUTE_TENSOR_GPU, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("tensor_gpu_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    C = nhal_get_compute_tensor_basic_v1(g_ctx);
    T = nhal_get_compute_tensor_gpu_v1(g_ctx);
    if (!G || !C || !T) return check_report("tensor_gpu_test");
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
