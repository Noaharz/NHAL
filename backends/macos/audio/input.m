/*
 * audio.input – macOS (AudioQueue, Objective-C mit ARC für die Berechtigung).
 *
 * AudioQueue rechnet Rate und Kanäle des Geräts selbst um (die HAL-Unit kann
 * das bei der Aufnahme nicht). Der Callback läuft auf einem Thread von
 * AudioToolbox und kopiert in den Ringpuffer. Ohne device_id folgt die Queue
 * dem Standardgerät des Systems.
 */
#include "common/audio/capture_ring.h"

#import <AVFoundation/AVFoundation.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

enum { BUFFERS = 4, MAX_DEVICES = 64 };

struct nhal_audio_capture {
    AudioQueueRef queue;
    AudioQueueBufferRef buffers[BUFFERS];
    nhal_capture_ring ring;
    nhal_atomic_u32 running; /* Puffer wieder einreihen */
    nhal_atomic_u32 seen;    /* Queue lief seit start() schon */
    nhal_atomic_u32 lost;
};

static const nhal_allocator* g_alloc;

/* ── Berechtigung ──────────────────────────────────────────────────────── */

static nhal_audio_permission permission(void) {
    @autoreleasepool {
        switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
        case AVAuthorizationStatusAuthorized: return NHAL_AUDIO_PERMISSION_GRANTED;
        case AVAuthorizationStatusNotDetermined: return NHAL_AUDIO_PERMISSION_PENDING;
        default: return NHAL_AUDIO_PERMISSION_DENIED;
        }
    }
}

static nhal_status denied(void) {
    return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Mikrofon nicht erlaubt (Systemeinstellungen, Datenschutz & Sicherheit, Mikrofon)");
}

static nhal_status request_permission(void) {
    const nhal_audio_permission p = permission();
    if (p == NHAL_AUDIO_PERMISSION_GRANTED) return nhal_status_ok();
    if (p == NHAL_AUDIO_PERMISSION_DENIED) return denied();
    @autoreleasepool {
        NSBundle* b = [NSBundle mainBundle];
        /* Ein Bundle ohne diesen Text beendet macOS beim Fragen sofort. */
        if ([b.bundlePath.pathExtension isEqualToString:@"app"] && ![b objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"])
            return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Info.plist der App braucht NSMicrophoneUsageDescription");
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
          (void)granted; /* permission() fragt das System selbst */
        }];
    }
    return nhal_status_ok();
}

/* ── Geräte ────────────────────────────────────────────────────────────── */

static AudioObjectPropertyAddress address(AudioObjectPropertySelector sel, AudioObjectPropertyScope scope) {
    const AudioObjectPropertyAddress a = { sel, scope, 0 /* Hauptelement */ };
    return a;
}

static AudioObjectID default_device(void) {
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal);
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof id;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, &id) != noErr) return kAudioObjectUnknown;
    return id;
}

static bool has_input(AudioObjectID id) {
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
    UInt32 size = 0;
    return AudioObjectGetPropertyDataSize(id, &a, 0, NULL, &size) == noErr && size > 0;
}

static NSString* device_string(AudioObjectID id, AudioObjectPropertySelector sel) {
    const AudioObjectPropertyAddress a = address(sel, kAudioObjectPropertyScopeGlobal);
    CFStringRef s = NULL;
    UInt32 size = sizeof s;
    if (AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &s) != noErr || !s) return nil;
    return (__bridge_transfer NSString*)s;
}

static uint32_t input_devices(AudioObjectID out[MAX_DEVICES]) {
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
    AudioObjectID all[256];
    UInt32 size = sizeof all;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, all) != noErr) return 0;
    uint32_t n = 0;
    for (UInt32 i = 0; i < size / sizeof all[0] && n < MAX_DEVICES; ++i) {
        if (has_input(all[i])) out[n++] = all[i];
    }
    return n;
}

static nhal_status devices(nhal_audio_input_device* out, uint32_t capacity, uint32_t* count) {
    if (!count || (capacity && !out)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "count oder out fehlt");
    @autoreleasepool {
        AudioObjectID ids[MAX_DEVICES];
        *count = input_devices(ids);
        const AudioObjectID def = default_device();
        for (uint32_t i = 0; i < *count && i < capacity; ++i) {
            nhal_capture_text(out[i].id, device_string(ids[i], kAudioDevicePropertyDeviceUID).UTF8String);
            nhal_capture_text(out[i].name, device_string(ids[i], kAudioObjectPropertyName).UTF8String);
            out[i].is_default = ids[i] == def;
        }
    }
    return nhal_status_ok();
}

static bool device_exists(NSString* uid) {
    AudioObjectID ids[MAX_DEVICES];
    const uint32_t n = input_devices(ids);
    for (uint32_t i = 0; i < n; ++i) {
        if ([device_string(ids[i], kAudioDevicePropertyDeviceUID) isEqualToString:uid]) return true;
    }
    return false;
}

/* ── Aufnahme ──────────────────────────────────────────────────────────── */

static void on_input(void* user, AudioQueueRef q, AudioQueueBufferRef b, const AudioTimeStamp* ts, UInt32 packets,
                     const AudioStreamPacketDescription* desc) {
    (void)ts;
    (void)packets;
    (void)desc;
    nhal_audio_capture* s = (nhal_audio_capture*)user;
    if (!nhal_atomic_load(&s->running)) return; /* stop() gibt die Puffer zurück */
    nhal_capture_ring_push(&s->ring, (const float*)b->mAudioData,
                           (uint32_t)(b->mAudioDataByteSize / (s->ring.channels * sizeof(float))));
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

/* Hält die Queue an, ohne dass stop() gerufen wurde, ist das Gerät weg. */
static void on_running(void* user, AudioQueueRef q, AudioQueuePropertyID id) {
    nhal_audio_capture* s = (nhal_audio_capture*)user;
    UInt32 on = 0, size = sizeof on;
    if (AudioQueueGetProperty(q, id, &on, &size) != noErr) return;
    if (on) nhal_atomic_store(&s->seen, 1);
    else if (nhal_atomic_load(&s->seen) && nhal_atomic_load(&s->running)) nhal_atomic_store(&s->lost, 1);
}

static void destroy(nhal_audio_capture* s) {
    if (s->queue) AudioQueueDispose(s->queue, true); /* gibt auch die Puffer frei */
    nhal_capture_ring_free(&s->ring, g_alloc);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status input_open(const nhal_audio_input_config* cfg, nhal_audio_capture** out, nhal_audio_input_format* actual) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_audio_input_format f;
    const nhal_status st = nhal_capture_config(cfg, &f);
    if (st.code) return st;
    @autoreleasepool {
        NSString* uid = nil;
        if (cfg->device_id) {
            uid = [NSString stringWithUTF8String:cfg->device_id];
            if (!uid || !device_exists(uid)) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Aufnahmegerät mit dieser ID");
        } else if (default_device() == kAudioObjectUnknown) {
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Standard-Aufnahmegerät");
        }
        nhal_audio_capture* s = (nhal_audio_capture*)g_alloc->alloc(g_alloc->user, sizeof *s, _Alignof(nhal_audio_capture));
        if (!s) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Aufnahme");
        memset(s, 0, sizeof *s);
        nhal_atomic_init(&s->running, 0);
        nhal_atomic_init(&s->seen, 0);
        nhal_atomic_init(&s->lost, 0);
        if (!nhal_capture_ring_init(&s->ring, g_alloc, &f)) {
            destroy(s);
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Aufnahmepuffer");
        }
        AudioStreamBasicDescription d;
        memset(&d, 0, sizeof d);
        d.mSampleRate = f.sample_rate;
        d.mFormatID = kAudioFormatLinearPCM;
        d.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        d.mChannelsPerFrame = f.channels;
        d.mBitsPerChannel = 32;
        d.mBytesPerFrame = 4u * f.channels;
        d.mFramesPerPacket = 1;
        d.mBytesPerPacket = d.mBytesPerFrame;
        OSStatus err = AudioQueueNewInput(&d, on_input, s, NULL, NULL, 0, &s->queue);
        if (err == noErr && uid) {
            CFStringRef ref = (__bridge CFStringRef)uid;
            err = AudioQueueSetProperty(s->queue, kAudioQueueProperty_CurrentDevice, &ref, sizeof ref);
        }
        if (err == noErr) err = AudioQueueAddPropertyListener(s->queue, kAudioQueueProperty_IsRunning, on_running, s);
        const UInt32 bytes = f.sample_rate / 100u * d.mBytesPerFrame; /* 10 ms */
        for (int i = 0; i < BUFFERS && err == noErr; ++i) err = AudioQueueAllocateBuffer(s->queue, bytes, &s->buffers[i]);
        if (err != noErr) {
            destroy(s);
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahmegerät lehnt das Format ab oder ist nicht verfügbar");
        }
        if (actual) *actual = f;
        *out = s;
    }
    return nhal_status_ok();
}

static nhal_status input_stop(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    nhal_atomic_store(&s->running, 0);
    AudioQueueStop(s->queue, true); /* wartet auf laufende Callbacks */
    nhal_atomic_store(&s->lost, 0);
    return nhal_status_ok();
}

static nhal_status input_start(nhal_audio_capture* s) {
    if (!s) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Aufnahme ist NULL");
    if (nhal_atomic_load(&s->lost)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gerät ist weg, Aufnahme neu öffnen");
    if (nhal_atomic_load(&s->running)) return nhal_status_ok();
    const nhal_audio_permission p = permission();
    if (p == NHAL_AUDIO_PERMISSION_DENIED) return denied();
    if (p == NHAL_AUDIO_PERMISSION_PENDING) return nhal_status_error(NHAL_ERR_BUSY, "Erst request_permission() und auf die Antwort warten");
    nhal_capture_ring_clear(&s->ring);
    nhal_atomic_store(&s->seen, 0);
    nhal_atomic_store(&s->running, 1);
    OSStatus err = noErr;
    for (int i = 0; i < BUFFERS && err == noErr; ++i) err = AudioQueueEnqueueBuffer(s->queue, s->buffers[i], 0, NULL);
    if (err == noErr) err = AudioQueueStart(s->queue, NULL);
    if (err != noErr) {
        input_stop(s);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Aufnahme ließ sich nicht starten");
    }
    return nhal_status_ok();
}

static void input_close(nhal_audio_capture* s) {
    if (!s) return;
    input_stop(s);
    destroy(s);
}

static nhal_audio_input_state input_state(const nhal_audio_capture* s) {
    nhal_audio_capture* m = (nhal_audio_capture*)s;
    if (!m || !nhal_atomic_load(&m->running)) return NHAL_AUDIO_INPUT_STOPPED;
    return nhal_atomic_load(&m->lost) ? NHAL_AUDIO_INPUT_LOST : NHAL_AUDIO_INPUT_RUNNING;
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
