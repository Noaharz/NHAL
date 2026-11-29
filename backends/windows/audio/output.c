/*
 * audio.output – Windows (WASAPI, Shared Mode, ereignisgesteuert).
 *
 * NHAL fordert float32 mit der gewünschten Rate und Kanalzahl an und lässt
 * Windows umrechnen (AUTOCONVERTPCM | SRC_DEFAULT_QUALITY). Ein eigener Thread
 * (MMCSS-Aufgabe "Pro Audio") wartet auf das Ereignis des Geräts und ruft
 * render() der App für den freien Teil des Puffers. frames_per_buffer ist die
 * Periode des Geräts (meist 10 ms); ein Wunsch bestimmt nur die Puffergröße.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>

#include "nhal/features/audio/output.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

/* Eigene GUIDs, damit kein uuid.lib nötig ist. */
DEFINE_GUID(NHAL_CLSID_MMDeviceEnumerator, 0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
DEFINE_GUID(NHAL_IID_IMMDeviceEnumerator, 0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
DEFINE_GUID(NHAL_IID_IAudioClient, 0x1CB9AD4C, 0xDBFA, 0x4C32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
DEFINE_GUID(NHAL_IID_IAudioRenderClient, 0xF294ACFC, 0x3146, 0x4483, 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2);
DEFINE_GUID(NHAL_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);

struct nhal_audio_stream {
    IAudioClient* client;
    IAudioRenderClient* render_client;
    HANDLE event;
    HANDLE thread;
    nhal_audio_render_fn render;
    void* user;
    uint32_t channels, rate, period, buffer_frames;
    volatile LONG running;
    volatile LONG quit;
    volatile LONG64 frames;
    bool com;
};

static const nhal_allocator* g_alloc;

static DWORD WINAPI pump(LPVOID arg) {
    nhal_audio_stream* s = (nhal_audio_stream*)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    while (!s->quit) {
        if (WaitForSingleObject(s->event, 200) != WAIT_OBJECT_0 || !s->running) continue;
        UINT32 padding = 0;
        if (FAILED(IAudioClient_GetCurrentPadding(s->client, &padding))) continue;
        const UINT32 free_frames = s->buffer_frames - padding;
        if (!free_frames) continue;
        BYTE* data = NULL;
        if (FAILED(IAudioRenderClient_GetBuffer(s->render_client, free_frames, &data))) continue;
        float* out = (float*)data;
        memset(out, 0, (size_t)free_frames * s->channels * sizeof(float));
        s->render(s->user, out, free_frames, s->channels);
        IAudioRenderClient_ReleaseBuffer(s->render_client, free_frames, 0);
        InterlockedAdd64(&s->frames, (LONG64)free_frames);
    }
    if (av) AvRevertMmThreadCharacteristics(av);
    CoUninitialize();
    return 0;
}

static void release(nhal_audio_stream* s) {
    if (s->render_client) IAudioRenderClient_Release(s->render_client);
    if (s->client) IAudioClient_Release(s->client);
    if (s->event) CloseHandle(s->event);
    if (s->com) CoUninitialize();
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status audio_open(const nhal_audio_config* cfg, nhal_audio_stream** out, nhal_audio_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!cfg || !cfg->render) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "config.render fehlt");
    const uint32_t channels = cfg->channels ? cfg->channels : 2u;
    if (channels > 32) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Kanäle");

    nhal_audio_stream* s = (nhal_audio_stream*)g_alloc->alloc(g_alloc->user, sizeof *s, 16);
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Audio-Stream");
    memset(s, 0, sizeof *s);
    const HRESULT ci = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    s->com = SUCCEEDED(ci); /* RPC_E_CHANGED_MODE: App nutzt STA, auch gut */

    IMMDeviceEnumerator* en = NULL;
    IMMDevice* dev = NULL;
    HRESULT hr = CoCreateInstance(&NHAL_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &NHAL_IID_IMMDeviceEnumerator, (void**)&en);
    if (SUCCEEDED(hr)) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    if (en) IMMDeviceEnumerator_Release(en);
    if (FAILED(hr) || !dev) {
        release(s);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Standard-Ausgabegerät");
    }
    hr = IMMDevice_Activate(dev, &NHAL_IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&s->client);
    IMMDevice_Release(dev);
    if (FAILED(hr)) {
        release(s);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "IAudioClient ließ sich nicht öffnen");
    }
    uint32_t rate = cfg->sample_rate;
    if (!rate) {
        WAVEFORMATEX* mix = NULL;
        if (SUCCEEDED(IAudioClient_GetMixFormat(s->client, &mix)) && mix) {
            rate = mix->nSamplesPerSec;
            CoTaskMemFree(mix);
        }
        if (!rate) rate = 48000u;
    }
    WAVEFORMATEXTENSIBLE fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = (WORD)channels;
    fmt.Format.nSamplesPerSec = rate;
    fmt.Format.wBitsPerSample = 32;
    fmt.Format.nBlockAlign = (WORD)(channels * 4u);
    fmt.Format.nAvgBytesPerSec = rate * fmt.Format.nBlockAlign;
    fmt.Format.cbSize = sizeof fmt - sizeof fmt.Format;
    fmt.Samples.wValidBitsPerSample = 32;
    fmt.dwChannelMask = channels == 1 ? SPEAKER_FRONT_CENTER : channels == 2 ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : 0;
    fmt.SubFormat = NHAL_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    /* Puffer: Wunsch × 3, mindestens 30 ms (in 100 ns). */
    REFERENCE_TIME dur = 300000;
    if (cfg->frames_per_buffer) {
        const REFERENCE_TIME want = (REFERENCE_TIME)cfg->frames_per_buffer * 3 * 10000000 / rate;
        if (want > dur) dur = want;
    }
    hr = IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                 dur, 0, (const WAVEFORMATEX*)&fmt, NULL);
    if (FAILED(hr)) {
        release(s);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gerät nimmt float32 mit dieser Kanalzahl nicht an");
    }
    UINT32 frames = 0;
    REFERENCE_TIME def = 0, min = 0;
    IAudioClient_GetBufferSize(s->client, &frames);
    IAudioClient_GetDevicePeriod(s->client, &def, &min);
    s->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->event || FAILED(IAudioClient_SetEventHandle(s->client, s->event)) ||
        FAILED(IAudioClient_GetService(s->client, &NHAL_IID_IAudioRenderClient, (void**)&s->render_client))) {
        release(s);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "WASAPI-Ausgabe ließ sich nicht einrichten");
    }
    s->render = cfg->render;
    s->user = cfg->user;
    s->channels = channels;
    s->rate = rate;
    s->buffer_frames = frames;
    s->period = def ? (uint32_t)((uint64_t)def * rate / 10000000u) : frames / 3u;
    s->thread = CreateThread(NULL, 0, pump, s, 0, NULL);
    if (!s->thread) {
        release(s);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Audio-Thread ließ sich nicht anlegen");
    }
    if (actual) {
        actual->sample_rate = rate;
        actual->channels = channels;
        actual->frames_per_buffer = s->period;
    }
    *out = s;
    return nhal_status_ok();
}

static nhal_status audio_start(nhal_audio_stream* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Stream ist NULL");
    if (s->running) return nhal_status_ok();
    InterlockedExchange(&s->running, 1);
    if (FAILED(IAudioClient_Start(s->client))) {
        InterlockedExchange(&s->running, 0);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "IAudioClient::Start fehlgeschlagen");
    }
    SetEvent(s->event); /* erste Füllung sofort */
    return nhal_status_ok();
}

static nhal_status audio_stop(nhal_audio_stream* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Stream ist NULL");
    InterlockedExchange(&s->running, 0);
    IAudioClient_Stop(s->client);
    IAudioClient_Reset(s->client);
    return nhal_status_ok();
}

static void audio_close(nhal_audio_stream* s) {
    if (!s) return;
    InterlockedExchange(&s->quit, 1);
    InterlockedExchange(&s->running, 0);
    SetEvent(s->event);
    WaitForSingleObject(s->thread, INFINITE);
    CloseHandle(s->thread);
    IAudioClient_Stop(s->client);
    release(s);
}

static nhal_audio_state audio_state(const nhal_audio_stream* s) {
    return s && s->running ? NHAL_AUDIO_RUNNING : NHAL_AUDIO_STOPPED;
}

static uint64_t audio_frames(const nhal_audio_stream* s) {
    return s ? (uint64_t)InterlockedCompareExchange64((volatile LONG64*)&s->frames, 0, 0) : 0u;
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_audio_output_v1 table = {
    sizeof(nhal_audio_output_v1), audio_open, audio_close, audio_start, audio_stop, audio_state, audio_frames,
};

const nhal_feature_impl nhal_impl_audio_output = { 1u, feature_init, feature_shutdown, &table };
