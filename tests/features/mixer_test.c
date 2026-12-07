/*
 * audio.mixer: Panorama, Balance, Lautstärke von Stimme und Bus, Tonhöhe,
 * Schleife, Stopp mit Ausblenden, Biquad-Filter, Mono-Ausgabe und die Regeln
 * der Steuerseite, Strom-Stimmen mit nachgereichten Puffern, Hall. Läuft ohne Audiogerät (render() direkt gerufen).
 */
#include "nhal/features/audio/mixer.h"
#include "check.h"

#include <string.h>

enum { RATE = 48000, BLK = 256 };

static const nhal_audio_mixer_v1* M;
static float g_out[BLK * 2];
static float g_dc[4800];
static float g_alt[4800];
static float g_stereo[2 * 64];

static bool approx(float a, float b, float eps) { return a - b < eps && b - a < eps; }

static void render(nhal_audio_mixer* m, uint32_t frames) {
    while (frames) {
        const uint32_t n = frames < BLK ? frames : BLK;
        M->render(m, g_out, n);
        frames -= n;
    }
}

static nhal_audio_play_desc play(uint32_t bus, float volume, float pan, float pitch, bool loop) {
    const nhal_audio_play_desc d = { bus, volume, pan, pitch, loop };
    return d;
}

static float peak(nhal_audio_mixer* m, uint32_t blocks) {
    float p = 0.0f;
    for (uint32_t b = 0; b < blocks; ++b) {
        M->render(m, g_out, BLK);
        for (int i = 0; i < BLK * 2; ++i) {
            const float v = g_out[i] < 0 ? -g_out[i] : g_out[i];
            if (b + 1 == blocks && v > p) p = v;
        }
    }
    return p;
}

/* Strom: drei Puffer krummer Länge ergeben lückenlos eine Rampe; Stille ohne
 * Nachschub, dann weiter; volle Schlange; Regeln. */
static void streams(void) {
    static float ramp[1000];
    static float got[600];
    for (int i = 0; i < 1000; ++i) ramp[i] = (float)i / 1000.0f;
    nhal_audio_mixer* m = NULL;
    const nhal_audio_mixer_desc md = { RATE, 1, 4, 1 };
    CHECK_OK(M->create(&md, &m));
    if (!m) return;
    const nhal_audio_play_desc pd = play(0, 1, 0, 1, false);
    nhal_audio_voice v = 0;
    CHECK_OK(M->stream_play(m, 1, RATE, &pd, &v));
    CHECK(v && M->voice_playing(m, v) && M->stream_played(m, v) == 0);
    M->render(m, g_out, 64); /* noch nichts da: still */
    bool silent = true;
    for (int i = 0; i < 64; ++i) silent = silent && g_out[i] == 0.0f;
    CHECK(silent && M->voice_playing(m, v));
    CHECK_OK(M->stream_queue(m, v, ramp, 100));
    CHECK_OK(M->stream_queue(m, v, ramp + 100, 37));
    CHECK_OK(M->stream_queue(m, v, ramp + 137, 300));
    for (uint32_t at = 0; at < 600; at += 100) {
        M->render(m, g_out, 100);
        memcpy(got + at, g_out, 100 * sizeof(float));
    }
    int wrong = 0;
    for (int i = 0; i < 437; ++i) wrong += !approx(got[i], ramp[i], 1e-6f);
    for (int i = 437; i < 600; ++i) wrong += got[i] != 0.0f;
    CHECK(wrong == 0);
    CHECK(M->stream_played(m, v) == 3 && M->voice_playing(m, v));
    CHECK_OK(M->stream_queue(m, v, ramp + 500, 50)); /* nach der Lücke weiter */
    M->render(m, g_out, 60);
    CHECK(approx(g_out[0], 0.5f, 1e-6f) && approx(g_out[49], 0.549f, 1e-6f) && g_out[50] == 0.0f);
    for (int k = 0; k < 8; ++k) CHECK_OK(M->stream_queue(m, v, ramp, 10));
    CHECK(M->stream_queue(m, v, ramp, 10).code == NHAL_ERR_BUSY);
    M->render(m, g_out, 25); /* zwei Puffer fertig, der dritte läuft */
    CHECK(M->stream_played(m, v) == 6);
    CHECK_OK(M->stream_queue(m, v, ramp, 10));
    CHECK_OK(M->stream_queue(m, v, ramp, 10));
    CHECK(M->stream_queue(m, v, ramp, 10).code == NHAL_ERR_BUSY);
    CHECK(M->stream_queue(m, v, NULL, 10).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(M->voice_stop(m, v));
    M->render(m, g_out, BLK);
    CHECK(!M->voice_playing(m, v));
    CHECK(M->stream_queue(m, v, ramp, 10).code == NHAL_ERR_NOT_FOUND);

    /* Regeln: Schleife, Kanäle, Rate; play()-Stimmen nehmen keine Puffer. */
    const nhal_audio_play_desc lp = play(0, 1, 0, 1, true);
    CHECK(M->stream_play(m, 1, RATE, &lp, &v).code == NHAL_ERR_INVALID_ARGUMENT && !v);
    CHECK(M->stream_play(m, 0, RATE, &pd, &v).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(M->stream_play(m, 1, 10, &pd, &v).code == NHAL_ERR_INVALID_ARGUMENT);
    const nhal_audio_sound snd = { ramp, 1000, 1, RATE };
    CHECK_OK(M->play(m, &snd, &pd, &v));
    CHECK(M->stream_queue(m, v, ramp, 10).code == NHAL_ERR_INVALID_ARGUMENT);

    /* Halbe Rate: zwischen zwei Puffern wird über die Grenze interpoliert. */
    nhal_audio_voice h = 0;
    CHECK_OK(M->voice_stop(m, v));
    M->render(m, g_out, BLK); /* ausgeblendet */
    CHECK_OK(M->stream_play(m, 1, RATE / 2, &pd, &h));
    CHECK_OK(M->stream_queue(m, h, ramp, 4));
    CHECK_OK(M->stream_queue(m, h, ramp + 4, 4));
    M->render(m, g_out, 16);
    CHECK(approx(g_out[7], 0.0035f, 1e-6f) && approx(g_out[8], 0.004f, 1e-6f));
    M->destroy(m);
    printf("mixer_test: Strom-Stimme – Puffer lückenlos, Stille ohne Nachschub, volle Schlange abgelehnt\n");
}

/* Energie je Zeitfenster nach einem Impuls; Fenster w = [w·0,1 s, (w+1)·0,1 s). */
static void impulse_energy(float room, float damping, float wet, double e[12], double* lr_diff) {
    static const float one = 1.0f;
    nhal_audio_mixer* m = NULL;
    const nhal_audio_mixer_desc md = { RATE, 2, 4, 1 };
    CHECK_OK(M->create(&md, &m));
    if (!m) return;
    CHECK_OK(M->bus_set_reverb(m, 0, room, damping, wet));
    const nhal_audio_sound imp = { &one, 1, 1, RATE };
    const nhal_audio_play_desc pd = play(0, 1, 0, 1, false);
    CHECK_OK(M->play(m, &imp, &pd, NULL));
    *lr_diff = 0.0;
    for (int w = 0; w < 12; ++w) e[w] = 0.0;
    for (uint32_t f = 0; f < RATE * 12 / 10; f += BLK) {
        M->render(m, g_out, BLK);
        for (int i = 0; i < BLK; ++i) {
            const double l = g_out[2 * i], r = g_out[2 * i + 1];
            e[(f + (uint32_t)i) / (RATE / 10)] += l * l + r * r;
            *lr_diff += (l - r) * (l - r);
        }
    }
    M->destroy(m);
}

static void reverb(void) {
    double big[12], small[12], dry[12], d_big = 0, d_dry = 0, d_small = 0;
    impulse_energy(0.9f, 0.2f, 0.5f, big, &d_big);
    impulse_energy(0.1f, 0.2f, 0.5f, small, &d_small);
    impulse_energy(0.9f, 0.2f, 0.0f, dry, &d_dry);
    double dry_tail = 0;
    for (int w = 1; w < 12; ++w) dry_tail += dry[w];
    CHECK(dry_tail == 0.0 && dry[0] > 0.9 && dry[0] < 1.1); /* nur der Impuls, gleiche Leistung */
    CHECK(big[1] > 1e-4 && big[10] > 1e-7 && big[10] < big[1]);
    CHECK(small[5] < big[5] * 0.01); /* kleiner Raum klingt schneller aus */
    CHECK(d_big > 1e-4 && d_dry < 1e-9);  /* links und rechts verschieden */
    bool finite = true;
    for (int w = 0; w < 12; ++w) finite = finite && big[w] == big[w] && big[w] < 1e6;
    CHECK(finite);
    nhal_audio_mixer* m = NULL;
    const nhal_audio_mixer_desc md = { RATE, 2, 4, 2 };
    CHECK_OK(M->create(&md, &m));
    CHECK(M->bus_set_reverb(m, 2, 0.5f, 0.5f, 0.5f).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(M->bus_set_reverb(m, 1, 1.5f, 0.5f, 0.5f).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(M->bus_set_reverb(m, 1, 0.5f, 0.5f, -0.1f).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(M->bus_set_reverb(m, 1, 0.5f, 0.5f, 0.0f)); /* aus, ohne Speicher */
    CHECK_OK(M->bus_set_reverb(m, 1, 0.5f, 0.5f, 0.3f));
    M->render(m, g_out, BLK);
    M->destroy(m);
    printf("mixer_test: Hall – Nachhall 0,1 s %.2e, 1,0 s %.2e; kleiner Raum 0,5 s %.1e statt %.1e; trocken ohne Nachhall\n",
           big[1], big[10], small[5], big[5]);
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_AUDIO_MIXER, 1u, NHAL_REQUIRED };
    const nhal_manifest man = { &req, 1 };
    const nhal_init_info info = { sizeof info, &man, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    M = nhal_get_audio_mixer_v1(ctx);
    if (!M) return check_report("mixer_test");

    for (int i = 0; i < 4800; ++i) {
        g_dc[i] = 1.0f;
        g_alt[i] = (i & 1) ? -1.0f : 1.0f;
    }
    for (int i = 0; i < 64; ++i) {
        g_stereo[2 * i] = 1.0f;
        g_stereo[2 * i + 1] = 0.0f;
    }
    const nhal_audio_sound dc = { g_dc, 4800, 1, RATE };
    const nhal_audio_sound alt = { g_alt, 4800, 1, RATE };
    const nhal_audio_sound st = { g_stereo, 64, 2, RATE };
    const nhal_audio_sound dc_st = { g_dc, 2400, 2, RATE };

    nhal_audio_mixer* m = NULL;
    const nhal_audio_mixer_desc bad = { RATE, 0, 0, 0 };
    CHECK(M->create(&bad, &m).code == NHAL_ERR_INVALID_ARGUMENT && !m);
    const nhal_audio_mixer_desc d = { RATE, 2, 8, 3 };
    CHECK_OK(M->create(&d, &m));
    if (!m) return check_report("mixer_test");

    /* Regeln */
    nhal_audio_voice v = 0;
    nhal_audio_play_desc pd = play(5, 1, 0, 1, false);
    CHECK(M->play(m, &dc, &pd, &v).code == NHAL_ERR_INVALID_ARGUMENT && v == 0);
    pd = play(0, 1, 2.0f, 1, false);
    CHECK(M->play(m, &dc, &pd, &v).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(M->bus_set_parent(m, 1, 1).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(M->bus_set_parent(m, 0, 0).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(M->bus_set_filter(m, 1, NHAL_AUDIO_FILTER_LOWPASS, 30000.0f, 0.707f).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(!M->voice_playing(m, 0) && !M->voice_playing(m, 12345));

    /* Mono, Mitte: gleiche Leistung, je cos(π/4) · 0,5 */
    pd = play(0, 0.5f, 0.0f, 0.0f, false);
    CHECK_OK(M->play(m, &dc, &pd, &v));
    CHECK(M->voice_playing(m, v));
    M->render(m, g_out, BLK);
    CHECK(approx(g_out[0], 0.35355f, 1e-3f) && approx(g_out[1], 0.35355f, 1e-3f));
    CHECK(M->voices_active(m) == 1);
    /* ganz links: nach einem Block Überblendung */
    CHECK_OK(M->voice_set(m, v, 0.5f, -1.0f, 1.0f));
    render(m, 2 * BLK);
    CHECK(approx(g_out[0], 0.5f, 1e-3f) && approx(g_out[1], 0.0f, 1e-3f));
    /* Ende des Sounds (4800 Frames) */
    render(m, 4800);
    CHECK(!M->voice_playing(m, v) && M->voices_active(m) == 0);
    CHECK(M->voice_stop(m, v).code == NHAL_ERR_NOT_FOUND);
    printf("mixer_test: Panorama, Überblendung, Ende geprüft\n");

    /* Tonhöhe 2: halbe Dauer */
    pd = play(0, 1, 0, 2.0f, false);
    CHECK_OK(M->play(m, &dc, &pd, &v));
    render(m, 2304);
    CHECK(M->voice_playing(m, v));
    render(m, BLK);
    CHECK(!M->voice_playing(m, v));

    /* Schleife, dann Stopp mit Ausblenden */
    const nhal_audio_sound short_dc = { g_dc, 100, 1, RATE };
    pd = play(0, 1, 0, 1, true);
    CHECK_OK(M->play(m, &short_dc, &pd, &v));
    render(m, 1000);
    CHECK(M->voice_playing(m, v));
    CHECK_OK(M->voice_stop(m, v));
    M->render(m, g_out, BLK);
    CHECK(approx(g_out[(BLK - 1) * 2], 0.0f, 0.01f)); /* ausgeblendet */
    CHECK(g_out[0] > 0.5f);
    CHECK(!M->voice_playing(m, v));
    printf("mixer_test: Tonhöhe, Schleife, Stopp geprüft\n");

    /* Balance (Stereo-Quelle) und Bus-Lautstärke */
    CHECK_OK(M->bus_set_volume(m, 1, 0.25f));
    pd = play(1, 1, 0.5f, 1, true);
    CHECK_OK(M->play(m, &st, &pd, &v));
    render(m, 2 * BLK);
    CHECK(approx(g_out[0], 0.125f, 1e-3f) && approx(g_out[1], 0.0f, 1e-3f)); /* L: 1 · 0,5 · 0,25 */
    CHECK_OK(M->voice_stop(m, v));
    render(m, BLK);

    /* Filter: Hochpass sperrt Gleichspannung, Tiefpass sperrt Nyquist und lässt DC durch. */
    CHECK_OK(M->bus_set_filter(m, 2, NHAL_AUDIO_FILTER_HIGHPASS, 200.0f, 0.707f));
    pd = play(2, 1, 0, 1, true);
    CHECK_OK(M->play(m, &dc_st, &pd, &v));
    const float hp = peak(m, 40);
    CHECK(hp < 0.01f);
    CHECK_OK(M->voice_stop(m, v));
    CHECK_OK(M->bus_set_filter(m, 2, NHAL_AUDIO_FILTER_LOWPASS, 1000.0f, 0.707f));
    render(m, BLK);
    CHECK_OK(M->play(m, &alt, &pd, &v));
    const float lp_alt = peak(m, 10);
    CHECK(lp_alt < 0.01f);
    CHECK_OK(M->voice_stop(m, v));
    render(m, BLK);
    pd = play(2, 0.5f, 0, 1, true);
    CHECK_OK(M->play(m, &dc_st, &pd, &v));
    const float lp_dc = peak(m, 10);
    CHECK(approx(lp_dc, 0.5f, 0.01f));
    printf("mixer_test: Filter – Hochpass DC %.4f, Tiefpass Nyquist %.4f, Tiefpass DC %.3f\n", hp, lp_alt, lp_dc);

    /* Volle Befehlsschlange ohne render(). */
    nhal_status s = { NHAL_OK, 0, "" };
    for (int i = 0; i < 2000 && s.code == NHAL_OK; ++i) s = M->voice_set(m, v, 0.5f, 0, 1);
    CHECK(s.code == NHAL_ERR_BUSY);
    render(m, BLK);
    CHECK_OK(M->voice_set(m, v, 0.5f, 0, 1));
    /* Alle Stimmen belegt. */
    s.code = NHAL_OK;
    for (int i = 0; i < 9 && s.code == NHAL_OK; ++i) s = M->play(m, &dc, &pd, NULL);
    CHECK(s.code == NHAL_ERR_BUSY);
    M->destroy(m);

    /* Mono-Ausgabe: Mittel der Quellkanäle. */
    const nhal_audio_mixer_desc mono = { RATE, 1, 4, 1 };
    CHECK_OK(M->create(&mono, &m));
    pd = play(0, 1, 0, 1, true);
    CHECK_OK(M->play(m, &st, &pd, NULL));
    M->render(m, g_out, BLK);
    CHECK(approx(g_out[0], 0.5f, 1e-3f) && approx(g_out[BLK - 1], 0.5f, 1e-3f));
    M->destroy(m);
    printf("mixer_test: Bus, Schlange, Mono geprüft\n");
    if (M->struct_size >= sizeof *M) {
        streams();
        reverb();
    }

    nhal_shutdown(ctx);
    return check_report("mixer_test");
}
