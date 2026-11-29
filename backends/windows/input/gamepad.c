/*
 * input.gamepad – Windows (XInput, bis zu vier Geräte).
 * xinput1_4.dll wird zur Laufzeit geladen; fehlt sie, sind alle Plätze leer.
 * Nicht verbundene Plätze fragt NHAL höchstens einmal pro Sekunde ab, weil
 * XInputGetState dort teuer ist.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>

#include "nhal/features/input/gamepad.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

typedef DWORD(WINAPI* get_state_fn)(DWORD, XINPUT_STATE*);

static HMODULE g_lib;
static get_state_fn g_get;
static nhal_gamepad_state g_pads[NHAL_GAMEPAD_MAX];
static ULONGLONG g_next_probe[XUSER_MAX_COUNT];

static float stick(SHORT v) { return v < 0 ? (float)v / 32768.0f : (float)v / 32767.0f; }

static void gp_poll(void) {
    if (!g_get) return;
    const ULONGLONG now = GetTickCount64();
    for (DWORD i = 0; i < XUSER_MAX_COUNT && i < NHAL_GAMEPAD_MAX; ++i) {
        nhal_gamepad_state* s = &g_pads[i];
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

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    memset(g_pads, 0, sizeof g_pads);
    memset(g_next_probe, 0, sizeof g_next_probe);
    g_lib = LoadLibraryW(L"xinput1_4.dll");
    g_get = g_lib ? (get_state_fn)(void*)GetProcAddress(g_lib, "XInputGetState") : NULL;
    return nhal_status_ok(); /* ohne XInput gibt es einfach keine Gamepads */
}

static void feature_shutdown(void) {
    if (g_lib) FreeLibrary(g_lib);
    g_lib = NULL;
    g_get = NULL;
}

static const nhal_input_gamepad_v1 table = { sizeof(nhal_input_gamepad_v1), gp_poll, gp_state, gp_connected };

const nhal_feature_impl nhal_impl_input_gamepad = { 1u, feature_init, feature_shutdown, &table };
