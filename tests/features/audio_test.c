/* audio.output: Gerät öffnen, kurz Stille ausgeben, Frames zählen. Ohne Gerät: Grund melden. */
#include "nhal/features/audio/output.h"
#include "check.h"

#if NHAL_HAS_TIME_MONOTONIC
#include "nhal/features/time/monotonic.h"
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

static int g_calls = 0;
static uint32_t g_channels = 0;

static void render(void* user, float* samples, uint32_t frames, uint32_t channels) {
    (void)user;
    ++g_calls;
    g_channels = channels;
    for (uint32_t i = 0; i < frames * channels; ++i) samples[i] = 0.0f; /* Stille */
}

static void finish_stream(const nhal_audio_output_v1* A, nhal_audio_stream* s, nhal_context* ctx) {
    CHECK_OK(A->stop(s));
    CHECK(A->state(s) == NHAL_AUDIO_STOPPED);
    A->close(s);
    nhal_shutdown(ctx);
}

#ifdef __EMSCRIPTEN__
/* Im Browser: warten, bis der AudioWorklet Blöcke aus render() abgeholt hat. */
static struct {
    const nhal_audio_output_v1* A;
    nhal_audio_stream* s;
    nhal_context* ctx;
    uint32_t block;
    int frames;
} g_web;

static void web_frame(void) {
    const nhal_audio_state st = g_web.A->state(g_web.s);
    const uint64_t done = g_web.A->frames_rendered(g_web.s);
    const bool enough = done >= 2u * g_web.block;
    if (!enough && st != NHAL_AUDIO_STOPPED && ++g_web.frames < 600) return;
    if (enough) {
        printf("audio_test: AudioWorklet hat %llu Frames abgeholt\n", (unsigned long long)done);
        CHECK(g_calls > 0 && g_channels == 2);
    } else if (st == NHAL_AUDIO_SUSPENDED) {
        printf("audio_test: Audio bleibt angehalten (Autoplay-Sperre) – Abholen übersprungen\n");
    } else {
        fprintf(stderr, "audio_test: AudioWorklet hat keine Frames abgeholt (Zustand %d)\n", (int)st);
        ++g_failures;
    }
    emscripten_cancel_main_loop();
    finish_stream(g_web.A, g_web.s, g_web.ctx);
    check_report("audio_test");
}
#endif

int main(void) {
    const nhal_request req[] = {
        { NHAL_FEATURE_AUDIO_OUTPUT, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_TIME_MONOTONIC, 1u, NHAL_OPTIONAL },
    };
    const nhal_manifest m = { req, 2 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_audio_output_v1* A = nhal_get_audio_output_v1(ctx);
    if (!A) return check_report("audio_test");

    nhal_audio_stream* s = NULL;
    CHECK(A->open(NULL, &s, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_audio_config bad = { 0, 64, 0, render, NULL };
    CHECK(A->open(&bad, &s, NULL).code == NHAL_ERR_INVALID_ARGUMENT);

    const nhal_audio_config cfg = { 0, 2, 512, render, NULL };
    nhal_audio_format fmt = { 0, 0, 0 };
    const nhal_status st = A->open(&cfg, &s, &fmt);
    if (st.code == NHAL_ERR_UNAVAILABLE) {
        printf("audio_test: kein Gerät – %s\n", st.reason);
        nhal_shutdown(ctx);
        return check_report("audio_test (ohne Gerät)");
    }
    CHECK_OK(st);
    if (!s) return check_report("audio_test");
    printf("audio_test: %u Hz, %u Kanäle, %u Frames je Puffer\n", fmt.sample_rate, fmt.channels, fmt.frames_per_buffer);
    CHECK(fmt.sample_rate >= 8000 && fmt.channels == 2);
    CHECK(A->state(s) == NHAL_AUDIO_STOPPED);
    CHECK_OK(A->start(s));
    CHECK(A->state(s) != NHAL_AUDIO_STOPPED);
#if NHAL_HAS_TIME_MONOTONIC && !defined(__EMSCRIPTEN__)
    const nhal_time_monotonic_v1* T = nhal_get_time_monotonic_v1(ctx);
    if (T) {
        const uint64_t until = T->now_ns() + 400000000ull; /* 0,4 s */
        while (T->now_ns() < until && A->frames_rendered(s) < fmt.sample_rate / 10) {}
        CHECK(A->frames_rendered(s) > 0);
        CHECK(g_calls > 0 && g_channels == 2);
    }
#endif
#ifdef __EMSCRIPTEN__
    g_web.A = A;
    g_web.s = s;
    g_web.ctx = ctx;
    g_web.block = fmt.frames_per_buffer;
    emscripten_set_main_loop(web_frame, 0, false);
    return 0;
#else
    finish_stream(A, s, ctx);
    return check_report("audio_test");
#endif
}
