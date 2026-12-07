/*
 * audio.decode: WAV in allen unterstützten Tiefen, EXTENSIBLE, abgeschnittene
 * Dateien, begrenzter Platz, erkannte aber nicht dekodierte Formate und kaputte
 * Dateien. Die WAVs werden im Speicher gebaut.
 */
#include "nhal/features/audio/decode.h"
#include "check.h"

#include <string.h>

static const nhal_audio_decode_v1* D;
static uint8_t g_buf[16384];

static void put16(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t* p, uint32_t v) {
    put16(p, v & 0xFFFFu);
    put16(p + 2, v >> 16);
}

/* Baut ein WAV; liefert die Gesamtgröße. ext = WAVE_FORMAT_EXTENSIBLE. */
static size_t make_wav(uint32_t format, uint32_t channels, uint32_t rate, uint32_t bits, const void* data,
                       uint32_t bytes, bool ext) {
    uint8_t* p = g_buf;
    const uint32_t fmt_len = ext ? 40u : 16u;
    memcpy(p, "RIFF", 4);
    put32(p + 4, 4u + 8u + fmt_len + 8u + bytes);
    memcpy(p + 8, "WAVE", 4);
    memcpy(p + 12, "fmt ", 4);
    put32(p + 16, fmt_len);
    put16(p + 20, ext ? 0xFFFEu : format);
    put16(p + 22, channels);
    put32(p + 24, rate);
    put32(p + 28, rate * channels * bits / 8u);
    put16(p + 32, channels * bits / 8u);
    put16(p + 34, bits);
    size_t at = 36;
    if (ext) {
        memset(p + at, 0, 24);
        put16(p + at, 22);
        put16(p + at + 2, bits);
        put16(p + at + 8, format); /* Unterformat-GUID beginnt mit dem Format */
        at += 24;
    }
    memcpy(p + at, "data", 4);
    put32(p + at + 4, bytes);
    memcpy(p + at + 8, data, bytes);
    return at + 8 + bytes;
}

static bool approx(float a, float b) { return a - b < 1e-4f && b - a < 1e-4f; }

/* WAV als Strom: 3 Kanäle × 2000 Frames (mehrere interne Blöcke), Sprünge. */
static void wav_stream(void) {
    static int16_t pcm[2000 * 3];
    static float all[2000 * 3], part[2000 * 3];
    for (int i = 0; i < 2000 * 3; ++i) pcm[i] = (int16_t)(i * 37 - 16000);
    const size_t size = make_wav(1, 3, 48000, 16, pcm, sizeof pcm, false);
    uint64_t n = 0, k = 0, got = 0;
    CHECK_OK(D->decode(g_buf, size, all, 2000, NULL, &n));
    CHECK(n == 2000);
    nhal_audio_stream* st = NULL;
    nhal_audio_file_info fi;
    CHECK_OK(D->stream_open(g_buf, size, &fi, &st));
    if (!st) return;
    CHECK(fi.frames == 2000 && fi.channels == 3);
    do {
        CHECK_OK(D->stream_read(st, part + got * 3, 1001, &k));
        got += k;
    } while (k);
    CHECK(got == 2000 && memcmp(part, all, sizeof all) == 0 && D->stream_tell(st) == 2000);
    CHECK_OK(D->stream_seek(st, 1999));
    CHECK_OK(D->stream_read(st, part, 10, &k));
    CHECK(k == 1 && memcmp(part, all + 1999 * 3, 3 * sizeof(float)) == 0);
    CHECK_OK(D->stream_seek(st, 5));
    CHECK_OK(D->stream_read(st, part, 2, &k));
    CHECK(k == 2 && memcmp(part, all + 15, 6 * sizeof(float)) == 0 && D->stream_tell(st) == 7);
    D->stream_close(st);
    CHECK(D->stream_open("nichts", 6, NULL, &st).code == NHAL_ERR_UNSUPPORTED && !st);
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_AUDIO_DECODE, 1u, NHAL_REQUIRED };
    const nhal_manifest man = { &req, 1 };
    const nhal_init_info info = { sizeof info, &man, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    D = nhal_get_audio_decode_v1(ctx);
    if (!D) return check_report("decode_test");

    float out[16];
    nhal_audio_file_info fi;
    uint64_t n = 0;

    /* 16 Bit stereo */
    const uint8_t s16[8] = { 0x00, 0x00, 0x00, 0x40, 0x00, 0x80, 0xFF, 0x7F };
    size_t size = make_wav(1, 2, 44100, 16, s16, sizeof s16, false);
    CHECK_OK(D->probe(g_buf, size, &fi));
    CHECK(fi.container == NHAL_AUDIO_CONTAINER_WAV && fi.channels == 2 && fi.sample_rate == 44100 && fi.frames == 2 &&
          fi.bits_per_sample == 16 && !fi.is_float);
    CHECK_OK(D->decode(g_buf, size, out, 16, &fi, &n));
    CHECK(n == 2 && approx(out[0], 0.0f) && approx(out[1], 0.5f) && approx(out[2], -1.0f) && approx(out[3], 32767.0f / 32768.0f));
    /* begrenzter Platz */
    CHECK_OK(D->decode(g_buf, size, out, 1, NULL, &n));
    CHECK(n == 1);

    /* 8 Bit mono (ohne Vorzeichen) */
    const uint8_t s8[3] = { 0, 128, 255 };
    size = make_wav(1, 1, 8000, 8, s8, 3, false);
    CHECK_OK(D->decode(g_buf, size, out, 16, &fi, &n));
    CHECK(n == 3 && approx(out[0], -1.0f) && approx(out[1], 0.0f) && approx(out[2], 127.0f / 128.0f));

    /* 24 Bit mono */
    const uint8_t s24[6] = { 0x00, 0x00, 0x40, 0x00, 0x00, 0xC0 };
    size = make_wav(1, 1, 48000, 24, s24, 6, false);
    CHECK_OK(D->decode(g_buf, size, out, 16, &fi, &n));
    CHECK(n == 2 && approx(out[0], 0.5f) && approx(out[1], -0.5f));

    /* 32 Bit PCM über EXTENSIBLE */
    const uint8_t s32[4] = { 0x00, 0x00, 0x00, 0x40 };
    size = make_wav(1, 1, 48000, 32, s32, 4, true);
    CHECK_OK(D->decode(g_buf, size, out, 16, &fi, &n));
    CHECK(n == 1 && approx(out[0], 0.5f));

    /* float 32 und 64 */
    const float f32[2] = { 0.25f, -0.75f };
    size = make_wav(3, 2, 48000, 32, f32, sizeof f32, false);
    CHECK_OK(D->decode(g_buf, size, out, 16, &fi, &n));
    CHECK(n == 1 && fi.is_float && approx(out[0], 0.25f) && approx(out[1], -0.75f));
    const double f64[1] = { -0.125 };
    size = make_wav(3, 1, 48000, 64, f64, sizeof f64, false);
    CHECK_OK(D->decode(g_buf, size, out, 16, &fi, &n));
    CHECK(n == 1 && approx(out[0], -0.125f));

    /* abgeschnitten: data meldet 8 Bytes, es sind aber nur 4 da */
    size = make_wav(1, 1, 8000, 16, s16, sizeof s16, false);
    CHECK_OK(D->probe(g_buf, size - 4, &fi));
    CHECK(fi.frames == 2);
    printf("decode_test: WAV 8/16/24/32 Bit, float 32/64, EXTENSIBLE, abgeschnitten geprüft\n");

    /* erkannt, aber abgeschnitten: Fehler mit Container (Dekodierung prüft codec_test) */
    CHECK(D->probe("OggS\0\0\0\0", 8, &fi).code == NHAL_ERR_INVALID_ARGUMENT && fi.container == NHAL_AUDIO_CONTAINER_OGG);
    CHECK(D->probe("ID3\4\0\0\0\0", 8, &fi).code == NHAL_ERR_INVALID_ARGUMENT && fi.container == NHAL_AUDIO_CONTAINER_MP3);
    CHECK(D->probe("fLaC\0\0\0\0", 8, &fi).code == NHAL_ERR_INVALID_ARGUMENT);
    size = make_wav(2, 1, 8000, 4, s8, 2, false); /* ADPCM */
    CHECK(D->probe(g_buf, size, &fi).code == NHAL_ERR_UNSUPPORTED);
    CHECK(D->probe("nichts", 6, &fi).code == NHAL_ERR_UNSUPPORTED);

    /* kaputt */
    CHECK(D->probe(NULL, 0, &fi).code == NHAL_ERR_INVALID_ARGUMENT);
    size = make_wav(1, 1, 8000, 16, s16, 2, false);
    memcpy(g_buf + 12, "junk", 4); /* fmt-Chunk umbenannt */
    CHECK(D->probe(g_buf, size, &fi).code == NHAL_ERR_INVALID_ARGUMENT);
    size = make_wav(1, 2, 8000, 12, s16, 2, false);
    CHECK(D->probe(g_buf, size, &fi).code == NHAL_ERR_INVALID_ARGUMENT);
    size = make_wav(1, 0, 8000, 16, s16, 2, false);
    CHECK(D->probe(g_buf, size, &fi).code == NHAL_ERR_INVALID_ARGUMENT);

    if (D->struct_size >= sizeof *D) wav_stream();

    nhal_shutdown(ctx);
    return check_report("decode_test");
}
