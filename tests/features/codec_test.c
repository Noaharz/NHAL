/*
 * audio.decode – FLAC, MP3 und Ogg Vorbis mit Dateien aus
 * tests/data/audio_fixtures.h (tools/make_audio_fixtures.py).
 *
 * Das Signal wird hier ganzzahlig nachgebaut wie im Werkzeug. FLAC muss es
 * exakt liefern. Bei MP3 und Vorbis wird die beste Verschiebung gesucht
 * (Encoder-Verzögerung) und der Störabstand geprüft. Abgeschnittene und
 * verfälschte Dateien dürfen nur Fehler oder weniger Frames liefern.
 */
#include "nhal/features/audio/decode.h"
#include "check.h"
#include "../data/audio_fixtures.h"

#include <stdlib.h>
#include <string.h>

static const nhal_audio_decode_v1* D;
static float g_out[FIXTURE_FRAMES * 2 + 4096];
static int32_t g_ref[FIXTURE_FRAMES][2];
static float g_str[FIXTURE_FRAMES * 2 + 4096];

/* Ganzzahlige Division mit Abrunden wie Python (//). */
static int32_t floordiv(int32_t a, int32_t b) {
    int32_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

static int32_t tri(int32_t i, int32_t period, int32_t amp) {
    const int32_t t = i % period, half = period / 2;
    const int32_t v = t < half ? t : period - t;
    return floordiv((2 * v - half) * amp, half);
}

static uint32_t g_x;
static int32_t noise(void) {
    g_x = (g_x * 1103515245u + 12345u) & 0x7FFFFFFFu;
    return (int32_t)((g_x >> 16) & 0x7FFFu) - 16384;
}

/* kind: 0 = verlustfrei (Dreieck + Rauschen), 1 = für verlustbehaftet, 2 = 24 Bit mono,
 * 3 = verlustbehaftet mono (Mittel beider Kanäle, so mischt ffmpeg herunter) */
static void reference(int kind) {
    g_x = 12345u;
    for (int32_t i = 0; i < FIXTURE_FRAMES; ++i) {
        if (kind == 0) {
            g_ref[i][0] = tri(i, 100, 20000);
            g_ref[i][1] = floordiv(noise(), 4) + tri(i, 50, 6000);
        } else if (kind == 1) {
            g_ref[i][0] = tri(i, 100, 20000);
            g_ref[i][1] = tri(i, 50, 8000);
        } else if (kind == 2) {
            g_ref[i][0] = tri(i, 100, 20000) * 256 + i % 7;
        } else {
            g_ref[i][0] = (tri(i, 100, 20000) + tri(i, 50, 8000)) / 2;
        }
    }
}

static double absd(double v) { return v < 0.0 ? -v : v; }

/* log10 ohne libm: Zweierpotenz abspalten, Rest über ln x = 2·artanh((x−1)/(x+1)). */
static double log10d(double x) {
    if (x <= 0.0) return -300.0;
    int e = 0;
    while (x >= 2.0) {
        x /= 2.0;
        ++e;
    }
    while (x < 1.0) {
        x *= 2.0;
        --e;
    }
    const double z = (x - 1.0) / (x + 1.0), z2 = z * z;
    double term = z, ln = 0.0;
    for (int k = 1; k < 40; k += 2) {
        ln += term / k;
        term *= z2;
    }
    return (2.0 * ln + e * 0.69314718055994531) / 2.30258509299404568;
}

/* Fehler und Rauschen über verfälschte und gekürzte Dateien: nie abstürzen. */
static void robustness(const uint8_t* data, size_t size, const char* name) {
    static uint8_t copy[32768];
    if (size > sizeof copy) return;
    nhal_audio_file_info fi;
    uint64_t n = 0;
    /* gekürzt: weniger Frames, aber kein Fehler bzw. ein sauberer Fehler */
    const nhal_status s = D->decode(data, size / 2, g_out, FIXTURE_FRAMES, &fi, &n);
    CHECK(s.code != NHAL_OK || n < FIXTURE_FRAMES);
    uint32_t seed = 777u;
    for (int round = 0; round < 400; ++round) {
        memcpy(copy, data, size);
        for (int k = 0; k < 1 + round % 8; ++k) {
            seed = seed * 1664525u + 1013904223u;
            const size_t at = (seed >> 8) % size;
            seed = seed * 1664525u + 1013904223u;
            copy[at] = (uint8_t)(seed >> 24);
        }
        (void)D->decode(copy, size, g_out, FIXTURE_FRAMES + 2048, &fi, &n);
        CHECK(n <= FIXTURE_FRAMES + 2048);
    }
    printf("codec_test: %s – gekürzt und 400 verfälschte Fassungen ohne Absturz\n", name);
}

static void flac(void) {
    nhal_audio_file_info fi;
    uint64_t n = 0;
    CHECK_OK(D->probe(fixture_flac16, sizeof fixture_flac16, &fi));
    CHECK(fi.container == NHAL_AUDIO_CONTAINER_FLAC && fi.sample_rate == FIXTURE_RATE && fi.channels == 2 &&
          fi.bits_per_sample == 16 && fi.frames == FIXTURE_FRAMES);
    CHECK_OK(D->decode(fixture_flac16, sizeof fixture_flac16, g_out, FIXTURE_FRAMES, &fi, &n));
    CHECK(n == FIXTURE_FRAMES);
    reference(0);
    int wrong = 0;
    for (int i = 0; i < FIXTURE_FRAMES; ++i)
        for (int c = 0; c < 2; ++c)
            if ((int32_t)(g_out[2 * i + c] * 32768.0f) != g_ref[i][c]) ++wrong;
    CHECK(wrong == 0);
    /* begrenzter Platz */
    CHECK_OK(D->decode(fixture_flac16, sizeof fixture_flac16, g_out, 1000, &fi, &n));
    CHECK(n == 1000 && (int32_t)(g_out[2 * 999] * 32768.0f) == g_ref[999][0]);

    CHECK_OK(D->decode(fixture_flac24, sizeof fixture_flac24, g_out, FIXTURE_FRAMES, &fi, &n));
    CHECK(n == FIXTURE_FRAMES && fi.channels == 1 && fi.bits_per_sample == 24);
    reference(2);
    int wrong24 = 0;
    for (int i = 0; i < FIXTURE_FRAMES; ++i)
        if ((int32_t)((double)g_out[i] * 8388608.0) != g_ref[i][0]) ++wrong24;
    CHECK(wrong24 == 0);
    printf("codec_test: FLAC 16 Bit stereo und 24 Bit mono bitgenau (%d bzw. %d Abweichungen)\n", wrong, wrong24);
    robustness(fixture_flac16, sizeof fixture_flac16, "FLAC");
}

/* NHAL_CODEC_DUMP=<ordner>: dekodierte Samples als float32 ablegen (zum Vergleich mit anderen Decodern). */
static void dump(const char* name, const float* data, uint64_t count) {
#if !defined(__EMSCRIPTEN__) && !defined(NHAL_PLATFORM_XERNEL)
    const char* dir = getenv("NHAL_CODEC_DUMP");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%c%c%c.f32", dir, name[0], name[4], name[5]);
    FILE* f = fopen(path, "wb");
    if (f) {
        fwrite(data, sizeof(float), (size_t)count, f);
        fclose(f);
    }
#else
    (void)name;
    (void)data;
    (void)count;
#endif
}

/* Störabstand in dB nach bester Verschiebung (0..1200 Frames, mehr als jede Encoder-Verzögerung) eines Kanals. */
static double snr_db(const float* out, uint64_t frames, uint32_t channels, uint32_t c, int32_t* lag_out) {
    double best = -1e30;
    int32_t best_lag = 0;
    for (int32_t lag = 0; lag < 1200; ++lag) {
        double sig = 0.0, err = 0.0;
        for (int32_t i = 500; i < FIXTURE_FRAMES - 500; ++i) {
            if ((uint64_t)(i + lag) >= frames) break;
            const double r = g_ref[i][c] / 32768.0, d = out[(size_t)(i + lag) * channels + c] - r;
            sig += r * r;
            err += d * d;
        }
        const double q = err > 0.0 ? sig / err : 1e12;
        if (q > best) {
            best = q;
            best_lag = lag;
        }
    }
    *lag_out = best_lag;
    return 10.0 * log10d(best);
}

static void lossy(const uint8_t* data, size_t size, const char* name, nhal_audio_container container,
                  uint32_t channels, double min_db) {
    nhal_audio_file_info fi;
    uint64_t n = 0;
    const nhal_status ps = D->probe(data, size, &fi);
    CHECK(fi.container == container);
    if (ps.code == NHAL_ERR_UNSUPPORTED) {
        printf("codec_test: %s – %s\n", name, ps.reason);
        return;
    }
    CHECK_OK(ps);
    CHECK(fi.sample_rate == FIXTURE_RATE && fi.channels == channels);
    CHECK(fi.frames >= FIXTURE_FRAMES && fi.frames < FIXTURE_FRAMES + 3000);
    CHECK_OK(D->decode(data, size, g_out, FIXTURE_FRAMES + 2048, &fi, &n));
    CHECK(n == (fi.frames < FIXTURE_FRAMES + 2048 ? fi.frames : FIXTURE_FRAMES + 2048));
    dump(name, g_out, n * channels);
    reference(channels == 1 ? 3 : 1);
    float peak = 0.0f;
    for (uint64_t i = 0; i < n * channels; ++i) peak = (float)absd(g_out[i]) > peak ? (float)absd(g_out[i]) : peak;
    CHECK(peak > 0.3f && peak < 1.2f);
    for (uint32_t c = 0; c < channels; ++c) {
        int32_t lag = 0;
        const double db = snr_db(g_out, n, channels, c, &lag);
        CHECK(db >= min_db);
        printf("codec_test: %s Kanal %u – %llu Frames, Versatz %d, Störabstand ≈ %.1f dB\n", name, c,
               (unsigned long long)n, lag, db);
    }
    robustness(data, size, name);
}

/* Strom gegen decode(): krumme Blockgrößen, Sprünge vor und zurück, Ende. */
static void stream(const uint8_t* data, size_t size, const char* name) {
    nhal_audio_file_info fi;
    uint64_t n = 0;
    CHECK_OK(D->decode(data, size, g_out, FIXTURE_FRAMES + 2048, &fi, &n));
    const uint32_t ch = fi.channels;
    nhal_audio_stream* st = NULL;
    nhal_audio_file_info si;
    CHECK_OK(D->stream_open(data, size, &si, &st));
    if (!st) return;
    CHECK(si.frames == fi.frames && si.channels == ch);
    uint64_t got = 0, k = 0;
    for (uint64_t chunk = 1; got < FIXTURE_FRAMES + 2048; chunk = chunk * 7 % 1000 + 1) {
        if (chunk > FIXTURE_FRAMES + 2048 - got) chunk = FIXTURE_FRAMES + 2048 - got;
        CHECK_OK(D->stream_read(st, g_str + got * ch, chunk, &k));
        got += k;
        if (k < chunk) break;
    }
    CHECK(got == n && memcmp(g_str, g_out, (size_t)(n * ch) * sizeof(float)) == 0);
    CHECK_OK(D->stream_read(st, g_str, 16, &k));
    CHECK(k == 0 && D->stream_tell(st) == n);
    CHECK_OK(D->stream_seek(st, 1234));
    CHECK_OK(D->stream_read(st, g_str, 500, &k));
    CHECK(k == 500 && memcmp(g_str, g_out + 1234 * ch, 500 * ch * sizeof(float)) == 0 && D->stream_tell(st) == 1734);
    CHECK_OK(D->stream_seek(st, 100));
    CHECK_OK(D->stream_read(st, g_str, 50, &k));
    CHECK(k == 50 && memcmp(g_str, g_out + 100 * ch, 50 * ch * sizeof(float)) == 0);
    CHECK_OK(D->stream_seek(st, n + 10));
    CHECK_OK(D->stream_read(st, g_str, 16, &k));
    CHECK(k == 0);
    CHECK(D->stream_read(st, NULL, 16, &k).code == NHAL_ERR_INVALID_ARGUMENT);
    D->stream_close(st);
    st = NULL;
    CHECK(D->stream_open(data, size / 64, NULL, &st).code != NHAL_OK || st);
    D->stream_close(st);
    printf("codec_test: %s als Strom – %llu Frames gleich wie decode(), Sprünge vor und zurück\n", name,
           (unsigned long long)n);
}

int main(void) {
    nhal_context* ctx = NULL;
    const nhal_request req[1] = { { NHAL_FEATURE_AUDIO_DECODE, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &ctx));
    D = nhal_get_audio_decode_v1(ctx);
    if (!D) return check_report("codec_test");
    flac();
    lossy(fixture_mp3_stereo, sizeof fixture_mp3_stereo, "MP3 128k stereo", NHAL_AUDIO_CONTAINER_MP3, 2, 15.0);
    lossy(fixture_mp3_mono_vbr, sizeof fixture_mp3_mono_vbr, "MP3 VBR mono (MPEG-2)", NHAL_AUDIO_CONTAINER_MP3, 1,
          12.0);
    lossy(fixture_ogg_stereo, sizeof fixture_ogg_stereo, "Ogg Vorbis stereo", NHAL_AUDIO_CONTAINER_OGG, 2, 25.0);
    if (D->struct_size >= sizeof *D) {
        stream(fixture_flac16, sizeof fixture_flac16, "FLAC 16 Bit");
        stream(fixture_flac24, sizeof fixture_flac24, "FLAC 24 Bit");
        stream(fixture_mp3_stereo, sizeof fixture_mp3_stereo, "MP3 stereo");
        stream(fixture_mp3_mono_vbr, sizeof fixture_mp3_mono_vbr, "MP3 VBR mono");
        stream(fixture_ogg_stereo, sizeof fixture_ogg_stereo, "Ogg Vorbis");
        CHECK(D->stream_open(fixture_flac16, sizeof fixture_flac16, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
        D->stream_close(NULL);
        CHECK(D->stream_tell(NULL) == 0);
    }
    nhal_shutdown(ctx);
    return check_report("codec_test");
}
