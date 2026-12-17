/*
 * audio.input, Version 1: Aufnahme von einem Mikrofon oder Line-Eingang.
 *
 * NHAL nimmt im Hintergrund auf und legt die Samples in einen Ringpuffer. Die
 * App holt sie mit read() ab, wann sie will; kein Aufruf hier wartet auf Ton.
 * Samples sind 32-Bit-Float, verschachtelt, Wertebereich -1..1 (Umrechnen der
 * Rate kann bei voller Lautstärke knapp darüber liegen).
 *
 * Ablauf:
 *   1. permission() fragen. Bei PENDING request_permission() rufen und
 *      permission() regelmäßig (z. B. einmal pro Bild) neu fragen.
 *   2. open(), start(), dann regelmäßig read().
 *   3. stop() bzw. close().
 *
 * Semantik (gleich auf allen Plattformen):
 *   - sample_rate 0 heißt 48000, channels 0 heißt 1 (Mono, für Sprache genug).
 *     Was tatsächlich gilt, steht danach in `actual`; umrechnen muss das System.
 *   - start() nimmt nur mit Erlaubnis auf: PENDING liefert NHAL_ERR_BUSY,
 *     DENIED liefert NHAL_ERR_UNAVAILABLE. Es gibt nie stille Aufnahmen, die in
 *     Wahrheit verboten sind. open() und devices() brauchen keine Erlaubnis.
 *   - start() verwirft alte Samples. Nach stop() lassen sich die zuletzt
 *     aufgenommenen noch lesen.
 *   - Liest die App zu langsam und ist der Puffer voll, gehen die neuen Samples
 *     verloren; dropped() zählt sie (seit start()).
 *   - Kein Gerät: open() liefert NHAL_ERR_UNAVAILABLE, unbekannte device_id
 *     NHAL_ERR_NOT_FOUND.
 *   - Fällt das Gerät weg oder beendet das System die Aufnahme, wird state()
 *     NHAL_AUDIO_INPUT_LOST. Dann close() und neu öffnen.
 *   - Kein Echo- oder Rauschfilter: Die Samples kommen, wie das Gerät sie liefert.
 *   - Alle Funktionen aus einem Thread; read(), available(), dropped() und
 *     state() einer Aufnahme dürfen stattdessen aus einem anderen kommen,
 *     solange nicht gleichzeitig start(), stop() oder close() läuft.
 *   - Alle Aufnahmen vor nhal_shutdown() schließen.
 *
 * Plattformabhängig:
 *   - macOS: Das System fragt den Nutzer bei request_permission(). Eine App als
 *     .app-Bundle braucht dafür NSMicrophoneUsageDescription in der Info.plist
 *     (sonst NHAL_ERR_UNSUPPORTED, macOS würde die App beenden), mit Hardened
 *     Runtime auch das Entitlement com.apple.security.device.audio-input. Für
 *     Programme im Terminal gilt die Erlaubnis des Terminals.
 *   - Windows: Es gibt keine Nachfrage für Desktop-Apps. permission() liest den
 *     Schalter in den Datenschutz-Einstellungen; ist er aus, liefert
 *     request_permission() NHAL_ERR_UNAVAILABLE mit Hinweis.
 *   - Linux: kein Erlaubnissystem für ALSA, permission() ist immer GRANTED.
 *   - Web: nur in sicheren Kontexten (https oder localhost), sonst liefern open()
 *     und request_permission() NHAL_ERR_UNSUPPORTED. Der Browser öffnet das
 *     Mikrofon erst nach start(): so lange ist state() STARTING, scheitert es,
 *     LOST. Gerätenamen gibt es erst mit Erlaubnis, und devices() ist der Stand
 *     der letzten Abfrage (direkt nach nhal_init() noch leer).
 */
#ifndef NHAL_FEATURES_AUDIO_INPUT_H
#define NHAL_FEATURES_AUDIO_INPUT_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nhal_audio_permission {
    NHAL_AUDIO_PERMISSION_PENDING = 0, /* noch nicht entschieden */
    NHAL_AUDIO_PERMISSION_GRANTED = 1,
    NHAL_AUDIO_PERMISSION_DENIED = 2
} nhal_audio_permission;

typedef enum nhal_audio_input_state {
    NHAL_AUDIO_INPUT_STOPPED = 0,
    NHAL_AUDIO_INPUT_STARTING = 1, /* gestartet, das System öffnet das Gerät noch (Web) */
    NHAL_AUDIO_INPUT_RUNNING = 2,
    NHAL_AUDIO_INPUT_LOST = 3 /* Gerät weg oder vom System beendet */
} nhal_audio_input_state;

#define NHAL_AUDIO_DEVICE_TEXT 256

typedef struct nhal_audio_input_device {
    char id[NHAL_AUDIO_DEVICE_TEXT];   /* für nhal_audio_input_config.device_id */
    char name[NHAL_AUDIO_DEVICE_TEXT]; /* UTF-8, für Menüs; Web ohne Erlaubnis leer */
    bool is_default;
} nhal_audio_input_device;

typedef struct nhal_audio_input_config {
    uint32_t struct_size;
    uint32_t sample_rate;   /* 0 = 48000, sonst 8000..192000 */
    uint32_t channels;      /* 0 = 1, höchstens 8 */
    uint32_t buffer_frames; /* Größe des Ringpuffers; 0 = eine Sekunde */
    const char* device_id;  /* aus devices(); NULL = Standardgerät */
} nhal_audio_input_config;

typedef struct nhal_audio_input_format {
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t buffer_frames;
} nhal_audio_input_format;

typedef struct nhal_audio_capture nhal_audio_capture;

typedef struct nhal_audio_input_v1 {
    uint32_t struct_size;
    nhal_audio_permission (*permission)(void);
    /* Kehrt sofort zurück; die Antwort zeigt permission(). Schon entschieden: OK bzw. NHAL_ERR_UNAVAILABLE. */
    nhal_status (*request_permission)(void);
    /* Schreibt höchstens `capacity` Geräte nach out (NULL bei 0); *count = Zahl aller Geräte. */
    nhal_status (*devices)(nhal_audio_input_device* out, uint32_t capacity, uint32_t* count);
    nhal_status (*open)(const nhal_audio_input_config* config, nhal_audio_capture** out, nhal_audio_input_format* actual);
    void (*close)(nhal_audio_capture* capture);
    nhal_status (*start)(nhal_audio_capture* capture);
    nhal_status (*stop)(nhal_audio_capture* capture);
    nhal_audio_input_state (*state)(const nhal_audio_capture* capture);
    uint32_t (*available)(const nhal_audio_capture* capture); /* Frames, die read() sofort liefert */
    /* Holt höchstens `frames` Frames ab und liefert ihre Zahl (0 = gerade nichts da). Wartet nie. */
    uint32_t (*read)(nhal_audio_capture* capture, float* samples, uint32_t frames);
    uint64_t (*dropped)(const nhal_audio_capture* capture); /* verlorene Frames, weil der Puffer voll war */
} nhal_audio_input_v1;

static inline const nhal_audio_input_v1* nhal_get_audio_input_v1(const nhal_context* ctx) {
    return (const nhal_audio_input_v1*)nhal_get(ctx, NHAL_FEATURE_AUDIO_INPUT, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_AUDIO_INPUT_H */
