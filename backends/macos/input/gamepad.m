/*
 * input.gamepad – macOS (GameController-Framework, Objective-C mit ARC).
 *
 * Rumble: Core Haptics über GCController.haptics, je Gerät zwei Motoren
 * (linker und rechter Griff) als eigene Engines; der linke trägt low, der
 * rechte high. Gibt es die Griffe nicht einzeln, spielt eine Engine die
 * stärkere der beiden Stärken. Trigger-Widerstand über GCDualSenseAdaptiveTrigger.
 */
#include "nhal/features/input/gamepad.h"
#include "nhal/nhal_backend.h"

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>
#include <pthread.h>
#include <string.h>

static __strong GCController* g_slots[NHAL_GAMEPAD_MAX];
/* Motoren je Platz: [0] links/einzig, [1] rechts; erst beim ersten rumble() angelegt */
static __strong CHHapticEngine* g_engine[NHAL_GAMEPAD_MAX][2];
static __strong id<CHHapticPatternPlayer> g_player[NHAL_GAMEPAD_MAX][2];
static bool g_haptics_tried[NHAL_GAMEPAD_MAX];
static nhal_gamepad_state g_state[NHAL_GAMEPAD_MAX];

static void fill(uint32_t slot, GCController* c) {
    nhal_gamepad_state* s = &g_state[slot];
    memset(s, 0, sizeof *s);
    s->connected = true;
    const char* name = c.vendorName.UTF8String;
    if (name) strncpy(s->name, name, sizeof s->name - 1);
    GCExtendedGamepad* g = c.extendedGamepad;
    if (!g) return; /* z. B. Micro Gamepad: verbunden, Belegung unbekannt */
    s->standard_mapping = true;
    uint32_t b = 0;
    if (g.buttonA.pressed) b |= NHAL_GAMEPAD_SOUTH;
    if (g.buttonB.pressed) b |= NHAL_GAMEPAD_EAST;
    if (g.buttonX.pressed) b |= NHAL_GAMEPAD_WEST;
    if (g.buttonY.pressed) b |= NHAL_GAMEPAD_NORTH;
    if (g.leftShoulder.pressed) b |= NHAL_GAMEPAD_LEFT_SHOULDER;
    if (g.rightShoulder.pressed) b |= NHAL_GAMEPAD_RIGHT_SHOULDER;
    if (g.buttonOptions.pressed) b |= NHAL_GAMEPAD_BACK;
    if (g.buttonMenu.pressed) b |= NHAL_GAMEPAD_START;
    if (g.leftThumbstickButton.pressed) b |= NHAL_GAMEPAD_LEFT_STICK;
    if (g.rightThumbstickButton.pressed) b |= NHAL_GAMEPAD_RIGHT_STICK;
    if (g.dpad.up.pressed) b |= NHAL_GAMEPAD_DPAD_UP;
    if (g.dpad.down.pressed) b |= NHAL_GAMEPAD_DPAD_DOWN;
    if (g.dpad.left.pressed) b |= NHAL_GAMEPAD_DPAD_LEFT;
    if (g.dpad.right.pressed) b |= NHAL_GAMEPAD_DPAD_RIGHT;
    if (g.buttonHome.pressed) b |= NHAL_GAMEPAD_GUIDE;
    s->buttons = b;
    s->axes[NHAL_GAMEPAD_LEFT_X] = g.leftThumbstick.xAxis.value;
    s->axes[NHAL_GAMEPAD_LEFT_Y] = -g.leftThumbstick.yAxis.value; /* GameController: oben = +1 */
    s->axes[NHAL_GAMEPAD_RIGHT_X] = g.rightThumbstick.xAxis.value;
    s->axes[NHAL_GAMEPAD_RIGHT_Y] = -g.rightThumbstick.yAxis.value;
    s->axes[NHAL_GAMEPAD_LEFT_TRIGGER] = g.leftTrigger.value;
    s->axes[NHAL_GAMEPAD_RIGHT_TRIGGER] = g.rightTrigger.value;
}

static void gp_poll(void) {
    @autoreleasepool {
        if (pthread_main_np()) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
        NSArray<GCController*>* now = GCController.controllers;
        for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) { /* getrennte freigeben */
            if (g_slots[i] && ![now containsObject:g_slots[i]]) {
                g_slots[i] = nil;
                for (int k = 0; k < 2; ++k) {
                    g_player[i][k] = nil;
                    [g_engine[i][k] stopWithCompletionHandler:nil];
                    g_engine[i][k] = nil;
                }
                g_haptics_tried[i] = false;
                memset(&g_state[i], 0, sizeof g_state[i]);
            }
        }
        for (GCController* c in now) { /* neue einsortieren */
            bool known = false;
            for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX && !known; ++i) known = g_slots[i] == c;
            for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX && !known; ++i) {
                if (!g_slots[i]) {
                    g_slots[i] = c;
                    known = true;
                }
            }
        }
        for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
            if (g_slots[i]) fill(i, g_slots[i]);
        }
    }
}

static bool gp_state(uint32_t slot, nhal_gamepad_state* out) {
    if (slot >= NHAL_GAMEPAD_MAX || !out) return false;
    *out = g_state[slot];
    return true;
}

static uint32_t gp_connected_count(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) n += g_state[i].connected ? 1u : 0u;
    return n;
}

static float clamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }

static nhal_status slot_check(uint32_t slot) {
    if (slot >= NHAL_GAMEPAD_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Platz außerhalb von NHAL_GAMEPAD_MAX");
    if (!g_slots[slot]) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Gamepad auf diesem Platz");
    return nhal_status_ok();
}

static GCDualSenseGamepad* dualsense(uint32_t slot) API_AVAILABLE(macos(11.3)) {
    id g = g_slots[slot].extendedGamepad;
    return [g isKindOfClass:[GCDualSenseGamepad class]] ? (GCDualSenseGamepad*)g : nil;
}

/* Engines für den Platz anlegen (einmal). */
static void make_engines(uint32_t slot) {
    if (g_haptics_tried[slot]) return;
    g_haptics_tried[slot] = true;
    if (@available(macOS 11.0, *)) {
        GCDeviceHaptics* h = g_slots[slot].haptics;
        if (!h) return;
        NSSet<GCHapticsLocality>* where = h.supportedLocalities;
        if ([where containsObject:GCHapticsLocalityLeftHandle] && [where containsObject:GCHapticsLocalityRightHandle]) {
            g_engine[slot][0] = [h createEngineWithLocality:GCHapticsLocalityLeftHandle];
            g_engine[slot][1] = [h createEngineWithLocality:GCHapticsLocalityRightHandle];
        } else {
            g_engine[slot][0] = [h createEngineWithLocality:GCHapticsLocalityDefault];
        }
        for (int k = 0; k < 2; ++k) {
            if (g_engine[slot][k] && ![g_engine[slot][k] startAndReturnError:nil]) g_engine[slot][k] = nil;
        }
    }
}

static uint32_t gp_features(uint32_t slot) {
    @autoreleasepool {
        if (slot >= NHAL_GAMEPAD_MAX || !g_slots[slot]) return 0;
        uint32_t f = 0;
        if (@available(macOS 11.0, *)) {
            if (g_slots[slot].haptics) f |= NHAL_GAMEPAD_FEATURE_RUMBLE;
        }
        if (@available(macOS 11.3, *)) {
            if (dualsense(slot)) f |= NHAL_GAMEPAD_FEATURE_TRIGGER_RESISTANCE;
        }
        return f;
    }
}

/* Ein Motor: Dauerereignis mit intensity, oder anhalten bei 0. */
static void play(uint32_t slot, int k, float intensity, double seconds) API_AVAILABLE(macos(11.0)) {
    CHHapticEngine* e = g_engine[slot][k];
    if (!e) return;
    if (g_player[slot][k]) [g_player[slot][k] stopAtTime:CHHapticTimeImmediate error:nil];
    g_player[slot][k] = nil;
    if (intensity <= 0.0f || seconds <= 0.0) return;
    CHHapticEventParameter* in = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity
                                                                               value:intensity];
    CHHapticEvent* ev = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
                                                      parameters:@[ in ]
                                                    relativeTime:0
                                                        duration:seconds];
    CHHapticPattern* pat = [[CHHapticPattern alloc] initWithEvents:@[ ev ] parameters:@[] error:nil];
    id<CHHapticPatternPlayer> pl = pat ? [e createPlayerWithPattern:pat error:nil] : nil;
    if (pl && [pl startAtTime:CHHapticTimeImmediate error:nil]) g_player[slot][k] = pl;
}

static nhal_status gp_rumble(uint32_t slot, float low, float high, uint32_t ms) {
    const nhal_status st = slot_check(slot);
    if (st.code) return st;
    if (!(gp_features(slot) & NHAL_GAMEPAD_FEATURE_RUMBLE))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Gamepad ohne Vibration");
    if (@available(macOS 11.0, *)) {
        @autoreleasepool {
            make_engines(slot);
            if (!g_engine[slot][0]) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Core Haptics ließ sich nicht starten");
            const double sec = (double)ms / 1000.0;
            low = clamp01(low);
            high = clamp01(high);
            if (g_engine[slot][1]) {
                play(slot, 0, low, sec);
                play(slot, 1, high, sec);
            } else {
                play(slot, 0, low > high ? low : high, sec);
            }
        }
    }
    return nhal_status_ok();
}

static nhal_status gp_trigger_resistance(uint32_t slot, bool right, float start, float strength) {
    @autoreleasepool {
        const nhal_status st = slot_check(slot);
        if (st.code) return st;
        if (@available(macOS 11.3, *)) {
            GCDualSenseGamepad* ds = dualsense(slot);
            if (ds) {
                GCDualSenseAdaptiveTrigger* t = right ? ds.rightTrigger : ds.leftTrigger;
                if (strength <= 0.0f) [t setModeOff];
                else [t setModeFeedbackWithStartPosition:clamp01(start) resistiveStrength:clamp01(strength)];
                return nhal_status_ok();
            }
        }
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Trigger ohne Motor (nur DualSense)");
    }
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    memset(g_state, 0, sizeof g_state);
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) g_slots[i] = nil;
    if (@available(macOS 11.3, *)) GCController.shouldMonitorBackgroundEvents = YES;
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
        for (int k = 0; k < 2; ++k) {
            g_player[i][k] = nil;
            [g_engine[i][k] stopWithCompletionHandler:nil];
            g_engine[i][k] = nil;
        }
        g_haptics_tried[i] = false;
        g_slots[i] = nil;
    }
    memset(g_state, 0, sizeof g_state);
}

static const nhal_input_gamepad_v1 table = {
    sizeof(nhal_input_gamepad_v1), gp_poll, gp_state, gp_connected_count, gp_features, gp_rumble, gp_trigger_resistance,
};

const nhal_feature_impl nhal_impl_input_gamepad = { 1u, feature_init, feature_shutdown, &table };
