/*
 * input.gamepad – Windows (XInput, bis zu vier Geräte).
 * xinput1_4.dll wird zur Laufzeit geladen; fehlt sie, sind alle Plätze leer.
 * Nicht verbundene Plätze fragt NHAL höchstens einmal pro Sekunde ab, weil
 * XInputGetState dort teuer ist.
 * Rumble über XInputSetState; die Dauer überwacht poll() (und jeder neue
 * Aufruf), XInput selbst kennt keine.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>

#include "nhal/features/input/gamepad.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

typedef DWORD(WINAPI* get_state_fn)(DWORD, XINPUT_STATE*);
typedef DWORD(WINAPI* set_state_fn)(DWORD, XINPUT_VIBRATION*);

static HMODULE g_lib;
static get_state_fn g_get;
static set_state_fn g_set;
static ULONGLONG g_rumble_until[XUSER_MAX_COUNT]; /* 0 = läuft nicht */

static void stop_rumble(DWORD i) {
    XINPUT_VIBRATION v = { 0, 0 };
    if (g_set) g_set(i, &v);
    g_rumble_until[i] = 0;
}
static nhal_gamepad_state g_pads[NHAL_GAMEPAD_MAX];
static ULONGLONG g_next_probe[XUSER_MAX_COUNT];

static float stick(SHORT v) { return v < 0 ? (float)v / 32768.0f : (float)v / 32767.0f; }

static void gp_poll(void) {
    if (!g_get) return;
    const ULONGLONG now = GetTickCount64();
    for (DWORD i = 0; i < XUSER_MAX_COUNT && i < NHAL_GAMEPAD_MAX; ++i) {
        nhal_gamepad_state* s = &g_pads[i];
        if (g_rumble_until[i] && now >= g_rumble_until[i]) stop_rumble(i);
        if (!s->connected && now < g_next_probe[i]) continue;
        XINPUT_STATE x;
        memset(&x, 0, sizeof x);
        if (g_get(i, &x) != ERROR_SUCCESS) {
            memset(s, 0, sizeof *s);
            g_next_probe[i] = now + 1000u;
            continue;
        }
        const WORD b = x.Gamepad.wButtons;
        uint32_t m = 0;
        if (b & XINPUT_GAMEPAD_A) m |= NHAL_GAMEPAD_SOUTH;
        if (b & XINPUT_GAMEPAD_B) m |= NHAL_GAMEPAD_EAST;
        if (b & XINPUT_GAMEPAD_X) m |= NHAL_GAMEPAD_WEST;
        if (b & XINPUT_GAMEPAD_Y) m |= NHAL_GAMEPAD_NORTH;
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) m |= NHAL_GAMEPAD_LEFT_SHOULDER;
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) m |= NHAL_GAMEPAD_RIGHT_SHOULDER;
        if (b & XINPUT_GAMEPAD_BACK) m |= NHAL_GAMEPAD_BACK;
        if (b & XINPUT_GAMEPAD_START) m |= NHAL_GAMEPAD_START;
        if (b & XINPUT_GAMEPAD_LEFT_THUMB) m |= NHAL_GAMEPAD_LEFT_STICK;
        if (b & XINPUT_GAMEPAD_RIGHT_THUMB) m |= NHAL_GAMEPAD_RIGHT_STICK;
        if (b & XINPUT_GAMEPAD_DPAD_UP) m |= NHAL_GAMEPAD_DPAD_UP;
        if (b & XINPUT_GAMEPAD_DPAD_DOWN) m |= NHAL_GAMEPAD_DPAD_DOWN;
        if (b & XINPUT_GAMEPAD_DPAD_LEFT) m |= NHAL_GAMEPAD_DPAD_LEFT;
        if (b & XINPUT_GAMEPAD_DPAD_RIGHT) m |= NHAL_GAMEPAD_DPAD_RIGHT;
        s->connected = true;
        s->standard_mapping = true;
        s->buttons = m;
        s->axes[NHAL_GAMEPAD_LEFT_X] = stick(x.Gamepad.sThumbLX);
        s->axes[NHAL_GAMEPAD_LEFT_Y] = -stick(x.Gamepad.sThumbLY); /* XInput: oben positiv, NHAL: oben negativ */
        s->axes[NHAL_GAMEPAD_RIGHT_X] = stick(x.Gamepad.sThumbRX);
        s->axes[NHAL_GAMEPAD_RIGHT_Y] = -stick(x.Gamepad.sThumbRY);
        s->axes[NHAL_GAMEPAD_LEFT_TRIGGER] = (float)x.Gamepad.bLeftTrigger / 255.0f;
        s->axes[NHAL_GAMEPAD_RIGHT_TRIGGER] = (float)x.Gamepad.bRightTrigger / 255.0f;
        snprintf(s->name, sizeof s->name, "XInput-Controller %lu", (unsigned long)i + 1u);
    }
}

static bool gp_state(uint32_t slot, nhal_gamepad_state* out) {
    if (slot >= NHAL_GAMEPAD_MAX || !out) return false;
    *out = g_pads[slot];
    return true;
}

static uint32_t gp_connected(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) n += g_pads[i].connected;
    return n;
}

static uint32_t gp_features(uint32_t slot) {
    if (slot >= NHAL_GAMEPAD_MAX || !g_pads[slot].connected) return 0;
    return g_set ? NHAL_GAMEPAD_FEATURE_RUMBLE : 0u; /* XInput-Geräte haben zwei Motoren */
}

static float clamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }

static nhal_status slot_check(uint32_t slot) {
    if (slot >= NHAL_GAMEPAD_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Platz außerhalb von NHAL_GAMEPAD_MAX");
    if (!g_pads[slot].connected) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Gamepad auf diesem Platz");
    return nhal_status_ok();
}

static nhal_status gp_rumble(uint32_t slot, float low, float high, uint32_t ms) {
    const nhal_status st = slot_check(slot);
    if (st.code) return st;
    if (!g_set) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "XInputSetState fehlt");
    low = clamp01(low);
    high = clamp01(high);
    if (!ms || (low <= 0.0f && high <= 0.0f)) {
        stop_rumble((DWORD)slot);
        return nhal_status_ok();
    }
    XINPUT_VIBRATION v = { (WORD)(low * 65535.0f), (WORD)(high * 65535.0f) }; /* links schwer, rechts leicht */
    if (g_set((DWORD)slot, &v) != ERROR_SUCCESS) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Gamepad ist weg");
    g_rumble_until[slot] = GetTickCount64() + ms;
    return nhal_status_ok();
}

static nhal_status gp_trigger_resistance(uint32_t slot, bool right, float start, float strength) {
    (void)right, (void)start, (void)strength;
    const nhal_status st = slot_check(slot);
    if (st.code) return st;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "XInput kennt keinen Trigger-Widerstand");
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    memset(g_pads, 0, sizeof g_pads);
    memset(g_next_probe, 0, sizeof g_next_probe);
    g_lib = LoadLibraryW(L"xinput1_4.dll");
    g_get = g_lib ? (get_state_fn)(void*)GetProcAddress(g_lib, "XInputGetState") : NULL;
    g_set = g_lib ? (set_state_fn)(void*)GetProcAddress(g_lib, "XInputSetState") : NULL;
    memset(g_rumble_until, 0, sizeof g_rumble_until);
    return nhal_status_ok(); /* ohne XInput gibt es einfach keine Gamepads */
}

static void feature_shutdown(void) {
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
        if (g_rumble_until[i]) stop_rumble(i);
    }
    if (g_lib) FreeLibrary(g_lib);
    g_lib = NULL;
    g_get = NULL;
    g_set = NULL;
}

static const nhal_input_gamepad_v1 table = {
    sizeof(nhal_input_gamepad_v1), gp_poll, gp_state, gp_connected, gp_features, gp_rumble, gp_trigger_resistance,
};

const nhal_feature_impl nhal_impl_input_gamepad = { 1u, feature_init, feature_shutdown, &table };
