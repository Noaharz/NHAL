/*
 * audio.input – Windows (WASAPI, Shared Mode, ereignisgesteuert).
 *
 * Wie bei audio.output rechnet Windows Rate und Kanäle um (AUTOCONVERTPCM).
 * Ein Thread je laufender Aufnahme leert die Pakete des Geräts in den
 * Ringpuffer. Desktop-Apps fragt Windows nicht nach Erlaubnis; die Schalter
 * der Datenschutz-Einstellungen stehen in der Registry (ConsentStore).
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <propidl.h>
#include <propsys.h>

#include "common/audio/capture_ring.h"

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

/* Eigene GUIDs, damit kein uuid.lib nötig ist. */
DEFINE_GUID(NHAL_IN_CLSID_Enumerator, 0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
DEFINE_GUID(NHAL_IN_IID_IMMDeviceEnumerator, 0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
DEFINE_GUID(NHAL_IN_IID_IAudioClient, 0x1CB9AD4C, 0xDBFA, 0x4C32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
DEFINE_GUID(NHAL_IN_IID_IAudioCaptureClient, 0xC8ADBD64, 0xE71E, 0x48A0, 0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17);
DEFINE_GUID(NHAL_IN_SUBTYPE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);

/* PKEY_Device_FriendlyName */
static const PROPERTYKEY k_friendly_name = {
    { 0xA45C254E, 0xDF1C, 0x4EFD, { 0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0 } }, 14
};

struct nhal_audio_capture {
    IAudioClient* client;
    IAudioCaptureClient* capture;
    HANDLE event;
    HANDLE thread;
    nhal_capture_ring ring;
    nhal_atomic_u32 quit;
    nhal_atomic_u32 lost;
    bool com;
};

static const nhal_allocator* g_alloc;

/* ── Berechtigung ──────────────────────────────────────────────────────── */

static bool denied_in(HKEY root, const wchar_t* key) {
    wchar_t v[32];
    DWORD size = sizeof v;
    return RegGetValueW(root, key, L"Value", RRF_RT_REG_SZ, NULL, v, &size) == ERROR_SUCCESS && !lstrcmpiW(v, L"Deny");
}

#define CONSENT L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone"

static nhal_audio_permission permission(void) {
    const bool no = denied_in(HKEY_LOCAL_MACHINE, CONSENT) || denied_in(HKEY_CURRENT_USER, CONSENT) ||
                    denied_in(HKEY_CURRENT_USER, CONSENT L"\\NonPackaged");
    return no ? NHAL_AUDIO_PERMISSION_DENIED : NHAL_AUDIO_PERMISSION_GRANTED;
}

static nhal_status denied(void) {
    return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Mikrofon nicht erlaubt (Einstellungen, Datenschutz, Mikrofon, Desktop-Apps)");
}

static nhal_status request_permission(void) {
    return permission() == NHAL_AUDIO_PERMISSION_GRANTED ? nhal_status_ok() : denied();
}

/* ── Geräte ────────────────────────────────────────────────────────────── */

static IMMDeviceEnumerator* enumerator(void) {
    IMMDeviceEnumerator* en = NULL;
    const HRESULT hr = CoCreateInstance(&NHAL_IN_CLSID_Enumerator, NULL, CLSCTX_ALL, &NHAL_IN_IID_IMMDeviceEnumerator, (void**)&en);
    return SUCCEEDED(hr) ? en : NULL;
}

static void text_from_wide(char out[NHAL_AUDIO_DEVICE_TEXT], const wchar_t* w) {
    char tmp[NHAL_AUDIO_DEVICE_TEXT * 4];
    if (!w || !WideCharToMultiByte(CP_UTF8, 0, w, -1, tmp, (int)sizeof tmp, NULL, NULL)) tmp[0] = '\0';
    nhal_capture_text(out, tmp);
}

static void describe(IMMDevice* dev, const wchar_t* def, nhal_audio_input_device* d) {
    memset(d, 0, sizeof *d);
    LPWSTR id = NULL;
    if (SUCCEEDED(IMMDevice_GetId(dev, &id)) && id) {
        text_from_wide(d->id, id);
        d->is_default = def && !lstrcmpW(id, def);
        CoTaskMemFree(id);
    }
    IPropertyStore* ps = NULL;
    if (FAILED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &ps)) || !ps) return;
    PROPVARIANT v;
    memset(&v, 0, sizeof v); /* VT_EMPTY */
    if (SUCCEEDED(IPropertyStore_GetValue(ps, &k_friendly_name, &v)) && v.vt == VT_LPWSTR) text_from_wide(d->name, v.pwszVal);
    PropVariantClear(&v);
    IPropertyStore_Release(ps);
}

static nhal_status devices(nhal_audio_input_device* out, uint32_t capacity, uint32_t* count) {
    if (!count || (capacity && !out)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "count oder out fehlt");
    *count = 0;
    const bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    IMMDeviceEnumerator* en = enumerator();
    IMMDeviceCollection* list = NULL;
    const bool ok = en && SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eCapture, DEVICE_STATE_ACTIVE, &list)) && list;
    if (ok) {
        IMMDevice* d = NULL;
        LPWSTR def = NULL;
        if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eCapture, eConsole, &d)) && d) {
            IMMDevice_GetId(d, &def);
            IMMDevice_Release(d);
        }
        UINT n = 0;
        IMMDeviceCollection_GetCount(list, &n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = NULL;
            if (FAILED(IMMDeviceCollection_Item(list, i, &dev)) || !dev) continue;
            if (*count < capacity) describe(dev, def, &out[*count]);
            ++*count;
            IMMDevice_Release(dev);
        }
        CoTaskMemFree(def);
        IMMDeviceCollection_Release(list);
    }
    if (en) IMMDeviceEnumerator_Release(en);
    if (com) CoUninitialize();
    return ok ? nhal_status_ok() : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Geräteliste nicht lesbar");
}

/* ── Aufnahme ──────────────────────────────────────────────────────────── */

static DWORD WINAPI pump(LPVOID arg) {
    nhal_audio_capture* s = (nhal_audio_capture*)arg;
    const bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    DWORD task = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    while (!nhal_atomic_load(&s->quit)) {
        WaitForSingleObject(s->event, 200);
        UINT32 packet = 0;
        HRESULT hr = IAudioCaptureClient_GetNextPacketSize(s->capture, &packet);
        while (SUCCEEDED(hr) && packet && !nhal_atomic_load(&s->quit)) {
            BYTE* data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = IAudioCaptureClient_GetBuffer(s->capture, &data, &frames, &flags, NULL, NULL);
            if (hr != S_OK) break; /* Fehler oder AUDCLNT_S_BUFFER_EMPTY */
            nhal_capture_ring_push(&s->ring, (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? NULL : (const float*)data, frames);
            IAudioCaptureClient_ReleaseBuffer(s->capture, frames);
            hr = IAudioCaptureClient_GetNextPacketSize(s->capture, &packet);
        }
        if (FAILED(hr)) { /* z. B. AUDCLNT_E_DEVICE_INVALIDATED: abgezogen */
            nhal_atomic_store(&s->lost, 1);
            break;
        }
    }
    if (av) AvRevertMmThreadCharacteristics(av);
    if (com) CoUninitialize();
    return 0;
}

static void release(nhal_audio_capture* s) {
    if (s->capture) IAudioCaptureClient_Release(s->capture);
    if (s->client) IAudioClient_Release(s->client);
    if (s->event) CloseHandle(s->event);
    if (s->com) CoUninitialize();
    nhal_capture_ring_free(&s->ring, g_alloc);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status open_device(const char* id, IMMDevice** dev) {
    IMMDeviceEnumerator* en = enumerator();
    if (!en) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Audiogeräte nicht erreichbar");
    nhal_status st = nhal_status_ok();
    if (id) {
        wchar_t w[NHAL_AUDIO_DEVICE_TEXT];
        DWORD state = 0;
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, id, -1, w, NHAL_AUDIO_DEVICE_TEXT) ||
            FAILED(IMMDeviceEnumerator_GetDevice(en, w, dev)) || !*dev || FAILED(IMMDevice_GetState(*dev, &state)) ||
            state != DEVICE_STATE_ACTIVE) {
            st = nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Aufnahmegerät mit dieser ID");
        }
    } else if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eCapture, eConsole, dev)) || !*dev) {
        st = nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Standard-Aufnahmegerät");
    }
    IMMDeviceEnumerator_Release(en);
    return st;
}

static nhal_status input_open(const nhal_audio_input_config* cfg, nhal_audio_capture** out, nhal_audio_input_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_audio_input_format f;
    nhal_status st = nhal_capture_config(cfg, &f);
    if (st.code) return st;
    nhal_audio_capture* s = (nhal_audio_capture*)g_alloc->alloc(g_alloc->user, sizeof *s, 16);
    if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Aufnahme");
    memset(s, 0, sizeof *s);
    nhal_atomic_init(&s->quit, 0);
    nhal_atomic_init(&s->lost, 0);
    s->com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)); /* RPC_E_CHANGED_MODE: App nutzt STA, auch gut */
    if (!nhal_capture_ring_init(&s->ring, g_alloc, &f)) {
        release(s);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Aufnahmepuffer");
    }
    IMMDevice* dev = NULL;
    st = open_device(cfg->device_id, &dev);
    if (st.code) {
        if (dev) IMMDevice_Release(dev);
        release(s);
        return st;
    }
    HRESULT hr = IMMDevice_Activate(dev, &NHAL_IN_IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&s->client);
    IMMDevice_Release(dev);
    if (SUCCEEDED(hr)) {
        WAVEFORMATEXTENSIBLE w;
        memset(&w, 0, sizeof w);
        w.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        w.Format.nChannels = (WORD)f.channels;
        w.Format.nSamplesPerSec = f.sample_rate;
        w.Format.wBitsPerSample = 32;
        w.Format.nBlockAlign = (WORD)(f.channels * 4u);
        w.Format.nAvgBytesPerSec = f.sample_rate * w.Format.nBlockAlign;
        w.Format.cbSize = sizeof w - sizeof w.Format;
        w.Samples.wValidBitsPerSample = 32;
        w.dwChannelMask = f.channels == 1 ? SPEAKER_FRONT_CENTER : f.channels == 2 ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : 0;
        w.SubFormat = NHAL_IN_SUBTYPE_FLOAT;
        hr = IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED,
                                     AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                         AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                     1000000 /* 100 ms */, 0, (const WAVEFORMATEX*)&w, NULL);
    }
    if (SUCCEEDED(hr)) {
        s->event = CreateEventW(NULL, FALSE, FALSE, NULL);
        hr = s->event ? IAudioClient_SetEventHandle(s->client, s->event) : E_FAIL;
    }
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(s->client, &NHAL_IN_IID_IAudioCaptureClient, (void**)&s->capture);
    if (FAILED(hr)) {
        release(s);
        return hr == E_ACCESSDENIED ? denied()
                                    : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahmegerät lehnt das Format ab oder ist belegt");
    }
    if (actual) *actual = f;
    *out = s;
    return nhal_status_ok();
}

static nhal_status input_stop(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (!s->thread) return nhal_status_ok();
    nhal_atomic_store(&s->quit, 1);
    SetEvent(s->event);
    WaitForSingleObject(s->thread, INFINITE);
    CloseHandle(s->thread);
    s->thread = NULL;
    IAudioClient_Stop(s->client);
    IAudioClient_Reset(s->client);
    nhal_atomic_store(&s->lost, 0);
    return nhal_status_ok();
}

static nhal_status input_start(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (nhal_atomic_load(&s->lost)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gerät ist weg, Aufnahme neu öffnen");
    if (s->thread) return nhal_status_ok();
    if (permission() != NHAL_AUDIO_PERMISSION_GRANTED) return denied();
    nhal_capture_ring_clear(&s->ring);
    nhal_atomic_store(&s->quit, 0);
    const HRESULT hr = IAudioClient_Start(s->client);
    if (FAILED(hr)) {
        return hr == E_ACCESSDENIED ? denied() : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahme ließ sich nicht starten");
    }
    s->thread = CreateThread(NULL, 0, pump, s, 0, NULL);
    if (!s->thread) {
        IAudioClient_Stop(s->client);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Audio-Thread ließ sich nicht anlegen");
    }
    return nhal_status_ok();
}

static void input_close(nhal_audio_capture* s) {
    if (!s) return;
    input_stop(s);
    release(s);
}

static nhal_audio_input_state input_state(const nhal_audio_capture* s) {
    if (!s || !s->thread) return NHAL_AUDIO_INPUT_STOPPED;
    return nhal_atomic_load(&((nhal_audio_capture*)s)->lost) ? NHAL_AUDIO_INPUT_LOST : NHAL_AUDIO_INPUT_RUNNING;
}

static uint32_t input_available(const nhal_audio_capture* s) { return s ? nhal_capture_ring_available(&s->ring) : 0u; }
static uint32_t input_read(nhal_audio_capture* s, float* out, uint32_t n) { return s ? nhal_capture_ring_read(&s->ring, out, n) : 0u; }
static uint64_t input_dropped(const nhal_audio_capture* s) { return s ? nhal_capture_ring_dropped(&s->ring) : 0u; }

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_audio_input_v1 table = {
    sizeof(nhal_audio_input_v1), permission, request_permission, devices, input_open, input_close, input_start, input_stop,
    input_state, input_available, input_read, input_dropped,
};

const nhal_feature_impl nhal_impl_audio_input = { 1u, feature_init, feature_shutdown, &table };
