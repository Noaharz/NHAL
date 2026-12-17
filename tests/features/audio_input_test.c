/*
 * audio.input: Ringpuffer, Argumente, Geräteliste, Berechtigung und Aufnahme.
 *
 * Aufnehmen und um Erlaubnis fragen tut der Test nur mit NHAL_TEST_MIC=1
 * bzw. NHAL_TEST_MIC=tone (das Gerät liefert sicher einen Ton) und im Browser,
 * der dort ein Testgerät bekommt.
 * Sonst ginge auf dem Rechner eines Entwicklers ungefragt das Mikrofon an.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/audio/input.h"
#include "check.h"
#include "common/audio/capture_ring.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#elif !defined(_WIN32)
#include <unistd.h>
#endif

static nhal_context* g_ctx;
static const nhal_audio_input_v1* A;
static nhal_audio_capture* g_cap;
static nhal_audio_input_format g_fmt;
static int g_phase, g_ticks;
static uint64_t g_frames;
static float g_peak;
static int g_rc;

/* ── Ringpuffer ohne Gerät ─────────────────────────────────────────────── */

static void* t_alloc(void* user, size_t size, size_t align) {
    (void)user;
    (void)align;
    return malloc(size);
}
static void t_free(void* user, void* p, size_t size) {
    (void)user;
    (void)size;
    free(p);
}

static void test_ring(void) {
    nhal_allocator a;
    memset(&a, 0, sizeof a);
    a.alloc = t_alloc;
    a.free = t_free;
    nhal_audio_input_config c = { sizeof c, 0, 2, 1000, NULL };
    nhal_audio_input_format f;
    CHECK_OK(nhal_capture_config(&c, &f));
    CHECK(f.sample_rate == 48000 && f.channels == 2 && f.buffer_frames == 1024);
    nhal_capture_ring r;
    CHECK(nhal_capture_ring_init(&r, &a, &f));
    /* Zähler kurz vor dem Überlauf: muss nahtlos weitergehen. */
    nhal_atomic_store(&r.head, UINT32_MAX - 99u);
    nhal_atomic_store(&r.tail, UINT32_MAX - 99u);
    static float in[2 * 700], out[2 * 700];
    uint32_t wrote = 0, got = 0;
    for (int round = 0; round < 20; ++round) {
        for (uint32_t i = 0; i < 700; ++i) {
            in[2 * i] = (float)(wrote + i);
            in[2 * i + 1] = -(float)(wrote + i);
        }
        nhal_capture_ring_push(&r, in, 700);
        wrote += 700;
        CHECK(nhal_capture_ring_available(&r) == 700);
        uint32_t n;
        while ((n = nhal_capture_ring_read(&r, out, 333)) > 0) {
            for (uint32_t i = 0; i < n; ++i) CHECK(out[2 * i] == (float)(got + i) && out[2 * i + 1] == -(float)(got + i));
            got += n;
        }
    }
    CHECK(got == wrote && nhal_capture_ring_dropped(&r) == 0);
    /* Voll: Altes bleibt, Neues wird gezählt. */
    nhal_capture_ring_push(&r, in, 700);
    nhal_capture_ring_push(&r, NULL, 700);
    CHECK(nhal_capture_ring_available(&r) == 1024 && nhal_capture_ring_dropped(&r) == 376);
    CHECK(nhal_capture_ring_read(&r, out, 700) == 700 && out[0] == in[0] && out[2 * 699] == in[2 * 699]);
    CHECK(nhal_capture_ring_read(&r, out, 700) == 324 && out[0] == 0.0f);
    nhal_capture_ring_clear(&r);
    CHECK(nhal_capture_ring_available(&r) == 0 && nhal_capture_ring_dropped(&r) == 0);
    nhal_capture_ring_free(&r, &a);
}

/* ── Mit Gerät ─────────────────────────────────────────────────────────── */

static void test_arguments(void) {
    nhal_audio_capture* s = NULL;
    const nhal_audio_input_config ok = { sizeof ok, 0, 0, 0, NULL };
    nhal_audio_input_config bad = ok;
    CHECK(A->open(NULL, &s, NULL).code == NHAL_ERR_INVALID_ARGUMENT && !s);
    CHECK(A->open(&ok, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    bad.struct_size = 0;
    CHECK(A->open(&bad, &s, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    bad = ok;
    bad.channels = 9;
    CHECK(A->open(&bad, &s, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    bad = ok;
    bad.sample_rate = 100;
    CHECK(A->open(&bad, &s, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(A->devices(NULL, 0, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(A->devices(NULL, 1, &bad.channels).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(A->start(NULL).code == NHAL_ERR_INVALID_ARGUMENT && A->stop(NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(A->state(NULL) == NHAL_AUDIO_INPUT_STOPPED && A->available(NULL) == 0 && A->dropped(NULL) == 0);
    A->close(NULL);
    bad = ok;
    bad.device_id = "gibt-es-nicht";
    const nhal_code code = A->open(&bad, &s, NULL).code;
    CHECK((code == NHAL_ERR_NOT_FOUND || code == NHAL_ERR_UNSUPPORTED) && !s);
}

static void list_devices(void) {
    nhal_audio_input_device d[16];
    uint32_t n = 0, again = 0;
    const nhal_status st = A->devices(d, 16, &n);
    if (st.code == NHAL_ERR_UNAVAILABLE) {
        printf("audio_input_test: keine Geräteliste – %s\n", st.reason);
        return;
    }
    CHECK_OK(st);
    CHECK_OK(A->devices(NULL, 0, &again));
    CHECK(n == again);
    uint32_t defaults = 0;
    for (uint32_t i = 0; i < n && i < 16; ++i) {
        CHECK(d[i].id[0] != '\0');
        defaults += d[i].is_default;
    }
    CHECK(defaults <= 1);
    printf("audio_input_test: %u Aufnahmegerät(e), %u Standard\n", n, defaults);
}

static const char* mic_mode(void) {
#ifdef __EMSCRIPTEN__
    return "tone"; /* das Testgerät des Browsers piept */
#elif defined(_WIN32)
    static char v[16];
    return GetEnvironmentVariableA("NHAL_TEST_MIC", v, sizeof v) ? v : "";
#else
    const char* e = getenv("NHAL_TEST_MIC");
    return e ? e : "";
#endif
}

/* Ein Schritt; false = fertig. */
static bool step(void) {
    const nhal_audio_permission p = A->permission();
    static float buf[4096];
    uint32_t n;
    ++g_ticks;
    switch (g_phase) {
    case 0: { /* öffnen; ohne Erlaubnis darf start() nicht aufnehmen */
        const nhal_audio_input_config c = { sizeof c, 48000, 1, 0, NULL };
        const nhal_status st = A->open(&c, &g_cap, &g_fmt);
        if (st.code) {
            CHECK((st.code == NHAL_ERR_UNAVAILABLE || st.code == NHAL_ERR_UNSUPPORTED) && !g_cap);
            printf("audio_input_test: kein Gerät – %s\n", st.reason);
            return false;
        }
        CHECK(g_fmt.sample_rate >= 8000 && g_fmt.channels == 1 && g_fmt.buffer_frames >= 48000);
        CHECK(A->state(g_cap) == NHAL_AUDIO_INPUT_STOPPED && A->available(g_cap) == 0);
        CHECK(A->read(g_cap, buf, 16) == 0);
        CHECK_OK(A->stop(g_cap)); /* ohne start() erlaubt */
        if (p == NHAL_AUDIO_PERMISSION_PENDING) CHECK(A->start(g_cap).code == NHAL_ERR_BUSY);
        if (p == NHAL_AUDIO_PERMISSION_DENIED) CHECK(A->start(g_cap).code == NHAL_ERR_UNAVAILABLE);
        printf("audio_input_test: %u Hz, %u Kanal, Puffer %u Frames, Erlaubnis %d\n", g_fmt.sample_rate, g_fmt.channels,
               g_fmt.buffer_frames, (int)p);
        if (!mic_mode()[0]) {
            printf("audio_input_test: Aufnahme übersprungen (nur mit NHAL_TEST_MIC=1)\n");
            return false;
        }
        if (p != NHAL_AUDIO_PERMISSION_DENIED) CHECK_OK(A->request_permission());
        g_phase = 1;
        g_ticks = 0;
        return true;
    }
    case 1: /* auf die Antwort warten */
        if (p == NHAL_AUDIO_PERMISSION_PENDING && g_ticks < 300) return true;
        if (p != NHAL_AUDIO_PERMISSION_GRANTED) {
            printf("audio_input_test: Mikrofon nicht erlaubt (%d) – Aufnahme übersprungen\n", (int)p);
            return false;
        }
        CHECK_OK(A->start(g_cap));
        CHECK_OK(A->start(g_cap)); /* doppelt: kein Fehler */
        CHECK(A->state(g_cap) != NHAL_AUDIO_INPUT_STOPPED);
        g_phase = 2;
        g_ticks = 0;
        return true;
    case 2: /* mindestens 0,2 s abholen (Web 1,5 s: das Testgerät piept einmal pro Sekunde) */
    case 3: { /* und noch einmal nach stop()/start() */
#ifdef __EMSCRIPTEN__
        const uint32_t want = g_fmt.sample_rate * 3u / 2u;
#else
        const uint32_t want = g_fmt.sample_rate / 5u;
#endif
        while ((n = A->read(g_cap, buf, 4096)) > 0) {
            g_frames += n;
            for (uint32_t i = 0; i < n; ++i) {
                CHECK(isfinite(buf[i]) && fabsf(buf[i]) <= 4.0f);
                if (fabsf(buf[i]) > g_peak) g_peak = fabsf(buf[i]);
            }
            if (g_frames >= want) break;
        }
        if (g_frames < want) {
            if (A->state(g_cap) != NHAL_AUDIO_INPUT_LOST && g_ticks < 600) return true;
            fprintf(stderr, "audio_input_test: nur %llu Frames, Zustand %d\n", (unsigned long long)g_frames, (int)A->state(g_cap));
            ++g_failures;
            return false;
        }
        CHECK(A->state(g_cap) == NHAL_AUDIO_INPUT_RUNNING);
        CHECK_OK(A->stop(g_cap));
        CHECK(A->state(g_cap) == NHAL_AUDIO_INPUT_STOPPED);
        printf("audio_input_test: %llu Frames aufgenommen, Spitze %.3f, verloren %llu\n", (unsigned long long)g_frames,
               (double)g_peak, (unsigned long long)A->dropped(g_cap));
        if (g_phase == 3) return false;
        CHECK_OK(A->start(g_cap));
        g_phase = 3;
        g_ticks = 0;
        g_frames = 0;
        return true;
    }
    default: return false;
    }
}

static void finish(void) {
    if (strcmp(mic_mode(), "tone") == 0 && g_phase == 3) CHECK(g_peak > 0.01f); /* Stille: es kommt nichts an */
    list_devices(); /* jetzt mit Erlaubnis: im Web mit Namen */
    A->close(g_cap);
    nhal_shutdown(g_ctx);
    g_rc = check_report("audio_input_test");
}

#ifdef __EMSCRIPTEN__
static void web_frame(void) {
    if (step()) return;
    emscripten_cancel_main_loop();
    finish();
}
#endif

int main(void) {
    test_ring();
    const nhal_request req[] = { { NHAL_FEATURE_AUDIO_INPUT, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &g_ctx));
    A = nhal_get_audio_input_v1(g_ctx);
    if (!A) return check_report("audio_input_test");
    test_arguments();
    list_devices();
#ifdef __EMSCRIPTEN__
    emscripten_set_main_loop(web_frame, 0, false);
    return 0;
#else
    while (step()) usleep(10000);
    finish();
    return g_rc;
#endif
}
