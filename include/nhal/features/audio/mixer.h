/*
 * audio.mixer, Version 1: Stimmen, Busse und Filter in reinem C.
 *
 * Der Mischer erzeugt Samples; ausgegeben werden sie über audio.output (oder
 * jede andere Senke). Typisch: in der Render-Funktion von audio.output
 * render() des Mischers rufen.
 *
 *   Sound: PCM als float, verschachtelt, beliebige Rate und Kanalzahl. Der
 *          Speicher gehört der App und muss leben, solange eine Stimme ihn spielt.
 *   Stimme (voice): spielt einen Sound mit Lautstärke, Panorama, Tonhöhe und
 *          optionaler Schleife auf einem Bus. Fremde Raten werden linear
 *          umgerechnet.
 *   Bus:   summiert Stimmen und Kind-Busse, wendet einen Filter (Biquad:
 *          Tief- oder Hochpass) und eine Lautstärke an. Bus 0 ist der Master;
 *          jeder andere Bus hängt an einem Bus mit kleinerer Nummer.
 *
 * Threads (gleich auf allen Plattformen):
 *   render() läuft auf dem Audio-Thread, alles andere auf genau einem
 *   Steuer-Thread. Dazwischen liegt eine Befehlsschlange ohne Sperren;
 *   render() allokiert nicht und blockiert nicht. Änderungen wirken ab dem
 *   nächsten render() und werden über einen Block weich übergeblendet.
 *   Ist die Schlange voll, liefern Steuerfunktionen NHAL_ERR_BUSY.
 *
 * Ströme (neu, hinten an die Tabelle gehängt; vorher struct_size prüfen):
 *   stream_play() startet eine Stimme ohne festen Sound; stream_queue()
 *   hängt Puffer der App an (gleiche Kanalzahl und Rate), die lückenlos
 *   nacheinander gespielt werden – auch über die Grenze interpoliert. Höchstens
 *   NHAL_AUDIO_STREAM_QUEUE Puffer stehen aus (sonst NHAL_ERR_BUSY); ein Puffer
 *   muss leben, bis stream_played() ihn als gespielt zählt (Puffer k, ab 0
 *   gezählt, ist frei, sobald stream_played() > k), oder bis die Stimme endet.
 *   Fehlt Nachschub, bleibt die Stimme still und spielt weiter, sobald ein
 *   Puffer kommt; sie endet nur über voice_stop(). Typisch mit
 *   audio.decode: stream_read() auf dem Steuer-Thread in rotierende Puffer.
 *
 * Hall (neu, hinten an der Tabelle): bus_set_reverb() legt auf einen Bus
 *   einen Hall (8 gedämpfte Kammfilter, 4 Allpässe, je Kanal versetzt).
 *   room 0..1 bestimmt die Nachhallzeit, damping 0..1 dämpft Höhen im
 *   Nachhall, wet 0..1 mischt: Ausgang = (1 − wet)·trocken + wet·Hall.
 *   wet 0 schaltet ab. Beim ersten Einschalten holt die Funktion den Speicher
 *   (je Kanal ~50 KB bei 44,1 kHz) auf dem Steuer-Thread; er bleibt bis
 *   destroy(). Der Hall liegt im Bus vor Filter und Lautstärke.
 *
 * Kanäle: Ausgabe mono – Mittel der Quellkanäle; stereo – Mono-Quellen mit
 * gleicher Leistung gepannt, Stereo-Quellen als Balance; mehr Kanäle –
 * Kanal c bekommt Quellkanal c (Mono auf alle), ohne Panorama.
 * Am Ende wird auf −1..1 begrenzt (harte Begrenzung, kein Limiter).
 */
#ifndef NHAL_FEATURES_AUDIO_MIXER_H
#define NHAL_FEATURES_AUDIO_MIXER_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NHAL_AUDIO_MAX_VOICES 256u
#define NHAL_AUDIO_MAX_BUSES 16u
#define NHAL_AUDIO_MAX_CHANNELS 8u
#define NHAL_AUDIO_STREAM_QUEUE 8u

typedef struct nhal_audio_mixer nhal_audio_mixer;
typedef uint32_t nhal_audio_voice; /* 0 = keine Stimme */

typedef struct nhal_audio_sound {
    const float* samples; /* frames × channels, verschachtelt */
    uint32_t frames;
    uint32_t channels;    /* 1..NHAL_AUDIO_MAX_CHANNELS */
    uint32_t sample_rate;
} nhal_audio_sound;

typedef struct nhal_audio_mixer_desc {
    uint32_t sample_rate; /* Rate der Ausgabe, z. B. actual.sample_rate von audio.output */
    uint32_t channels;    /* 1..NHAL_AUDIO_MAX_CHANNELS */
    uint32_t max_voices;  /* 0 = 64 */
    uint32_t buses;       /* 0 = 1 (nur Master) */
} nhal_audio_mixer_desc;

typedef struct nhal_audio_play_desc {
    uint32_t bus;
    float volume; /* linear, 1 = unverändert */
    float pan;    /* −1 links … 0 Mitte … 1 rechts */
    float pitch;  /* 0 = 1 (Originaltonhöhe); 2 = eine Oktave höher */
    bool loop;
} nhal_audio_play_desc;

typedef enum nhal_audio_filter {
    NHAL_AUDIO_FILTER_NONE = 0,
    NHAL_AUDIO_FILTER_LOWPASS,
    NHAL_AUDIO_FILTER_HIGHPASS
} nhal_audio_filter;

typedef struct nhal_audio_mixer_v1 {
    uint32_t struct_size;
    nhal_status (*create)(const nhal_audio_mixer_desc* desc, nhal_audio_mixer** out);
    void (*destroy)(nhal_audio_mixer* mixer); /* erst, wenn render() nicht mehr läuft */

    /* Steuer-Thread */
    nhal_status (*play)(nhal_audio_mixer* mixer, const nhal_audio_sound* sound, const nhal_audio_play_desc* desc,
                        nhal_audio_voice* out);
    nhal_status (*voice_stop)(nhal_audio_mixer* mixer, nhal_audio_voice voice);
    nhal_status (*voice_set)(nhal_audio_mixer* mixer, nhal_audio_voice voice, float volume, float pan, float pitch);
    /* false, sobald die Stimme fertig, gestoppt oder unbekannt ist. */
    bool (*voice_playing)(const nhal_audio_mixer* mixer, nhal_audio_voice voice);
    nhal_status (*bus_set_volume)(nhal_audio_mixer* mixer, uint32_t bus, float volume);
    /* cutoff in Hz (unter halber Rate), q > 0 (0,707 = ohne Überhöhung). */
    nhal_status (*bus_set_filter)(nhal_audio_mixer* mixer, uint32_t bus, nhal_audio_filter type, float cutoff, float q);
    /* parent < bus; Bus 0 hat keinen. Standard: jeder Bus hängt am Master. */
    nhal_status (*bus_set_parent)(nhal_audio_mixer* mixer, uint32_t bus, uint32_t parent);

    /* Audio-Thread: schreibt frames × channels Samples (überschreibt out). */
    void (*render)(nhal_audio_mixer* mixer, float* out, uint32_t frames);
    uint32_t (*voices_active)(const nhal_audio_mixer* mixer);

    /* Ströme (neu, Steuer-Thread). desc.loop muss false sein. */
    nhal_status (*stream_play)(nhal_audio_mixer* mixer, uint32_t channels, uint32_t sample_rate,
                               const nhal_audio_play_desc* desc, nhal_audio_voice* out);
    nhal_status (*stream_queue)(nhal_audio_mixer* mixer, nhal_audio_voice voice, const float* samples, uint32_t frames);
    /* Zahl der fertig gespielten Puffer seit stream_play(). */
    uint32_t (*stream_played)(const nhal_audio_mixer* mixer, nhal_audio_voice voice);
    /* Hall (neu, Steuer-Thread): room, damping, wet je 0..1; wet 0 = aus. */
    nhal_status (*bus_set_reverb)(nhal_audio_mixer* mixer, uint32_t bus, float room, float damping, float wet);
} nhal_audio_mixer_v1;

static inline const nhal_audio_mixer_v1* nhal_get_audio_mixer_v1(const nhal_context* ctx) {
    return (const nhal_audio_mixer_v1*)nhal_get(ctx, NHAL_FEATURE_AUDIO_MIXER, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_AUDIO_MIXER_H */
