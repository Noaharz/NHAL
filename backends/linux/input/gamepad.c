/*
 * input.gamepad – Linux (evdev, /dev/input/event*).
 *
 * Erkennt Geräte mit Gamepad-Tasten (BTN_GAMEPAD) und Sticks (ABS_X/ABS_Y).
 * Belegung nach der Gamepad-Schnittstelle des Kernels
 * (Documentation/input/gamepad.rst): BTN_SOUTH/EAST/NORTH/WEST nach Lage,
 * Sticks ABS_X/Y und ABS_RX/RY, Trigger ABS_Z/ABS_RZ (oder digital BTN_TL2/TR2),
 * Steuerkreuz als BTN_DPAD_* oder ABS_HAT0X/Y.
 * Neue Geräte sucht poll() höchstens einmal pro Sekunde; ein abgezogenes Gerät
 * meldet read() mit ENODEV. Ohne Leserechte (Gruppe "input") bleibt es unsichtbar.
 * Rumble über Force Feedback (FF_RUMBLE): ein Effekt je Gerät, bei jedem
 * Aufruf neu hochgeladen; dafür öffnet NHAL das Gerät zum Lesen und Schreiben
 * (geht das nicht, nur lesend – dann ohne Rumble).
 */
#define _GNU_SOURCE

#include "nhal/features/input/gamepad.h"
#include "nhal/nhal_backend.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BITS(n) (((n) + 8 * sizeof(unsigned long) - 1) / (8 * sizeof(unsigned long)))
#define TEST(bits, n) (((bits)[(n) / (8 * sizeof(unsigned long))] >> ((n) % (8 * sizeof(unsigned long)))) & 1ul)

typedef struct pad {
    int fd;
    dev_t dev; /* zum Wiedererkennen */
    struct input_absinfo abs[ABS_CNT];
    bool has_abs[ABS_CNT];
    bool hat_dpad; /* Steuerkreuz über ABS_HAT0 statt Tasten */
    bool rumble;   /* FF_RUMBLE und schreibbar */
    int effect;    /* hochgeladener Effekt, -1 = keiner */
    nhal_gamepad_state st;
} pad;

static pad g_pads[NHAL_GAMEPAD_MAX];
static double g_last_scan;

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void close_pad(pad* p) {
    if (p->fd >= 0) close(p->fd);
    memset(p, 0, sizeof *p);
    p->fd = -1;
    p->effect = -1;
}

static bool known(dev_t dev) {
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
        if (g_pads[i].fd >= 0 && g_pads[i].dev == dev) return true;
    }
    return false;
}

static void try_open(const char* path) {
    struct stat sb;
    if (stat(path, &sb) != 0 || known(sb.st_rdev)) return;
    pad* slot = NULL;
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX && !slot; ++i) {
        if (g_pads[i].fd < 0) slot = &g_pads[i];
    }
    if (!slot) return;
    bool writable = true;
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        writable = false;
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    if (fd < 0) return; /* keine Rechte oder schon weg */
    unsigned long keys[BITS(KEY_CNT)], abs[BITS(ABS_CNT)];
    memset(keys, 0, sizeof keys);
    memset(abs, 0, sizeof abs);
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
    const bool gamepad = TEST(keys, BTN_GAMEPAD) || TEST(keys, BTN_SOUTH);
    if (!gamepad || !TEST(abs, ABS_X) || !TEST(abs, ABS_Y)) {
        close(fd);
        return;
    }
    memset(slot, 0, sizeof *slot);
    slot->fd = fd;
    slot->dev = sb.st_rdev;
    for (unsigned a = 0; a < ABS_CNT; ++a) {
        if (TEST(abs, a) && ioctl(fd, EVIOCGABS(a), &slot->abs[a]) == 0) slot->has_abs[a] = true;
    }
    slot->hat_dpad = slot->has_abs[ABS_HAT0X];
    unsigned long ff[BITS(FF_CNT)];
    memset(ff, 0, sizeof ff);
    ioctl(fd, EVIOCGBIT(EV_FF, sizeof ff), ff);
    slot->rumble = writable && TEST(ff, FF_RUMBLE);
    slot->effect = -1;
    slot->st.connected = true;
    slot->st.standard_mapping = TEST(keys, BTN_SOUTH) && TEST(keys, BTN_EAST) && TEST(abs, ABS_RX);
    if (ioctl(fd, EVIOCGNAME(sizeof slot->st.name - 1), slot->st.name) < 0) strcpy(slot->st.name, "Gamepad");
}

static void scan(void) {
    DIR* d = opendir("/dev/input");
    if (!d) return;
    struct dirent* e;
    char path[288];
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        try_open(path);
    }
    closedir(d);
}

/* Achse auf −1..1 (Sticks) bzw. 0..1 (Trigger) bringen. */
static float norm(const pad* p, unsigned a, int v, bool trigger) {
    const struct input_absinfo* i = &p->abs[a];
    const float range = (float)i->maximum - (float)i->minimum;
    if (!(range > 0.0f)) return 0.0f;
    float t = ((float)v - (float)i->minimum) / range; /* 0..1 */
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return trigger ? t : t * 2.0f - 1.0f;
}

static uint32_t button_bit(unsigned code) {
    switch (code) {
    case BTN_SOUTH: return NHAL_GAMEPAD_SOUTH;
    case BTN_EAST: return NHAL_GAMEPAD_EAST;
    case BTN_NORTH: return NHAL_GAMEPAD_NORTH;
    case BTN_WEST: return NHAL_GAMEPAD_WEST;
    case BTN_TL: return NHAL_GAMEPAD_LEFT_SHOULDER;
    case BTN_TR: return NHAL_GAMEPAD_RIGHT_SHOULDER;
    case BTN_SELECT: return NHAL_GAMEPAD_BACK;
    case BTN_START: return NHAL_GAMEPAD_START;
    case BTN_MODE: return NHAL_GAMEPAD_GUIDE;
    case BTN_THUMBL: return NHAL_GAMEPAD_LEFT_STICK;
    case BTN_THUMBR: return NHAL_GAMEPAD_RIGHT_STICK;
    case BTN_DPAD_UP: return NHAL_GAMEPAD_DPAD_UP;
    case BTN_DPAD_DOWN: return NHAL_GAMEPAD_DPAD_DOWN;
    case BTN_DPAD_LEFT: return NHAL_GAMEPAD_DPAD_LEFT;
    case BTN_DPAD_RIGHT: return NHAL_GAMEPAD_DPAD_RIGHT;
    default: return 0;
    }
}

static void apply(pad* p, const struct input_event* ev) {
    nhal_gamepad_state* s = &p->st;
    if (ev->type == EV_KEY) {
        if (ev->code == BTN_TL2 && !p->has_abs[ABS_Z]) s->axes[NHAL_GAMEPAD_LEFT_TRIGGER] = ev->value ? 1.0f : 0.0f;
        if (ev->code == BTN_TR2 && !p->has_abs[ABS_RZ]) s->axes[NHAL_GAMEPAD_RIGHT_TRIGGER] = ev->value ? 1.0f : 0.0f;
        const uint32_t bit = button_bit(ev->code);
        if (ev->value) s->buttons |= bit;
        else s->buttons &= ~bit;
        return;
    }
    if (ev->type != EV_ABS || ev->code >= ABS_CNT) return;
    switch (ev->code) {
    case ABS_X: s->axes[NHAL_GAMEPAD_LEFT_X] = norm(p, ABS_X, ev->value, false); break;
    case ABS_Y: s->axes[NHAL_GAMEPAD_LEFT_Y] = norm(p, ABS_Y, ev->value, false); break;
    case ABS_RX: s->axes[NHAL_GAMEPAD_RIGHT_X] = norm(p, ABS_RX, ev->value, false); break;
    case ABS_RY: s->axes[NHAL_GAMEPAD_RIGHT_Y] = norm(p, ABS_RY, ev->value, false); break;
    case ABS_Z: s->axes[NHAL_GAMEPAD_LEFT_TRIGGER] = norm(p, ABS_Z, ev->value, true); break;
    case ABS_RZ: s->axes[NHAL_GAMEPAD_RIGHT_TRIGGER] = norm(p, ABS_RZ, ev->value, true); break;
    case ABS_HAT0X:
        s->buttons &= ~(uint32_t)(NHAL_GAMEPAD_DPAD_LEFT | NHAL_GAMEPAD_DPAD_RIGHT);
        if (ev->value < 0) s->buttons |= NHAL_GAMEPAD_DPAD_LEFT;
        if (ev->value > 0) s->buttons |= NHAL_GAMEPAD_DPAD_RIGHT;
        break;
    case ABS_HAT0Y:
        s->buttons &= ~(uint32_t)(NHAL_GAMEPAD_DPAD_UP | NHAL_GAMEPAD_DPAD_DOWN);
        if (ev->value < 0) s->buttons |= NHAL_GAMEPAD_DPAD_UP;
        if (ev->value > 0) s->buttons |= NHAL_GAMEPAD_DPAD_DOWN;
        break;
    default: break;
    }
}

static void gp_poll(void) {
    const double t = now_seconds();
    if (t - g_last_scan >= 1.0 || g_last_scan == 0.0) {
        g_last_scan = t;
        scan();
    }
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
        pad* p = &g_pads[i];
        if (p->fd < 0) continue;
        struct input_event ev[64];
        for (;;) {
            const ssize_t n = read(p->fd, ev, sizeof ev);
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR) break;
                close_pad(p); /* ENODEV: abgezogen */
                break;
            }
            if (n == 0) break;
            for (size_t k = 0; k < (size_t)n / sizeof ev[0]; ++k) apply(p, &ev[k]);
        }
    }
}

static bool gp_state(uint32_t slot, nhal_gamepad_state* out) {
    if (slot >= NHAL_GAMEPAD_MAX || !out) return false;
    if (g_pads[slot].fd < 0) {
        memset(out, 0, sizeof *out);
    } else {
        *out = g_pads[slot].st;
    }
    return true;
}

static uint32_t gp_connected(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) n += g_pads[i].fd >= 0;
    return n;
}

static uint32_t gp_features(uint32_t slot) {
    if (slot >= NHAL_GAMEPAD_MAX || g_pads[slot].fd < 0) return 0;
    return g_pads[slot].rumble ? NHAL_GAMEPAD_FEATURE_RUMBLE : 0u;
}

static float clamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }

static nhal_status slot_check(uint32_t slot) {
    if (slot >= NHAL_GAMEPAD_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Platz außerhalb von NHAL_GAMEPAD_MAX");
    if (g_pads[slot].fd < 0) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Gamepad auf diesem Platz");
    return nhal_status_ok();
}

static bool ff_play(pad* p, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = EV_FF;
    ev.code = (uint16_t)p->effect;
    ev.value = value;
    return write(p->fd, &ev, sizeof ev) == (ssize_t)sizeof ev;
}

static nhal_status gp_rumble(uint32_t slot, float low, float high, uint32_t ms) {
    const nhal_status st = slot_check(slot);
    if (st.code) return st;
    pad* p = &g_pads[slot];
    if (!p->rumble) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Gamepad ohne FF_RUMBLE oder ohne Schreibrechte");
    low = clamp01(low);
    high = clamp01(high);
    if (!ms || (low <= 0.0f && high <= 0.0f)) {
        if (p->effect >= 0) ff_play(p, 0);
        return nhal_status_ok();
    }
    struct ff_effect e;
    memset(&e, 0, sizeof e);
    e.type = FF_RUMBLE;
    e.id = (int16_t)p->effect; /* -1 = neu, sonst ersetzen */
    e.u.rumble.strong_magnitude = (uint16_t)(low * 65535.0f);
    e.u.rumble.weak_magnitude = (uint16_t)(high * 65535.0f);
    e.replay.length = (uint16_t)(ms > 65535u ? 65535u : ms);
    if (ioctl(p->fd, EVIOCSFF, &e) < 0) return nhal_status_error(NHAL_ERR_IO, "Effekt ließ sich nicht hochladen");
    p->effect = e.id;
    if (!ff_play(p, 1)) return nhal_status_error(NHAL_ERR_IO, "Effekt ließ sich nicht starten");
    return nhal_status_ok();
}

static nhal_status gp_trigger_resistance(uint32_t slot, bool right, float start, float strength) {
    (void)right, (void)start, (void)strength;
    const nhal_status st = slot_check(slot);
    if (st.code) return st;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Trigger-Widerstand gibt es über evdev nicht");
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
        memset(&g_pads[i], 0, sizeof g_pads[i]);
        g_pads[i].fd = -1;
        g_pads[i].effect = -1;
    }
    g_last_scan = 0.0;
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
        if (g_pads[i].fd >= 0) close_pad(&g_pads[i]);
    }
}

static const nhal_input_gamepad_v1 table = {
    sizeof(nhal_input_gamepad_v1), gp_poll, gp_state, gp_connected, gp_features, gp_rumble, gp_trigger_resistance,
};

const nhal_feature_impl nhal_impl_input_gamepad = { 1u, feature_init, feature_shutdown, &table };
