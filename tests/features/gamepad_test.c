/*
 * input.gamepad: Plätze, Abfragen, Grenzen (ohne angeschlossenes Pad prüfbar).
 * Linux: Ist /dev/uinput beschreibbar, legt der Test ein virtuelles Gamepad an
 * und prüft Tasten, Sticks, Trigger, Steuerkreuz und das Abziehen über evdev.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE
#endif

#include "nhal/features/input/gamepad.h"
#include "check.h"

#if defined(__linux__)
#include <fcntl.h>
#include <linux/uinput.h>
#include <string.h>
#include <sys/ioctl.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static void emit(int fd, int type, int code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = (unsigned short)type;
    ev.code = (unsigned short)code;
    ev.value = value;
    if (write(fd, &ev, sizeof ev) != (ssize_t)sizeof ev) fprintf(stderr, "gamepad_test: uinput-Schreiben fehlgeschlagen\n");
}

static int find_virtual(const nhal_input_gamepad_v1* G, nhal_gamepad_state* out) {
    for (int t = 0; t < 300; ++t) { /* neue Geräte sucht poll() höchstens einmal pro Sekunde */
        G->poll();
        for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
            if (G->state(i, out) && out->connected && strstr(out->name, "NHAL-Testpad")) return (int)i;
        }
        usleep(10000);
    }
    return -1;
}

static void virtual_pad(const nhal_input_gamepad_v1* G) {
    const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        printf("gamepad_test: /dev/uinput nicht beschreibbar – virtuelles Gamepad übersprungen\n");
        return;
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    const int keys[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_SELECT, BTN_START };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; ++i) ioctl(fd, UI_SET_KEYBIT, keys[i]);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    struct uinput_user_dev d;
    memset(&d, 0, sizeof d);
    snprintf(d.name, sizeof d.name, "NHAL-Testpad");
    d.id.bustype = BUS_VIRTUAL;
    const int sticks[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };
    for (size_t i = 0; i < 4; ++i) {
        ioctl(fd, UI_SET_ABSBIT, sticks[i]);
        d.absmin[sticks[i]] = -32768;
        d.absmax[sticks[i]] = 32767;
    }
    const int triggers[] = { ABS_Z, ABS_RZ };
    for (size_t i = 0; i < 2; ++i) {
        ioctl(fd, UI_SET_ABSBIT, triggers[i]);
        d.absmin[triggers[i]] = 0;
        d.absmax[triggers[i]] = 255;
    }
    ioctl(fd, UI_SET_ABSBIT, ABS_HAT0X);
    ioctl(fd, UI_SET_ABSBIT, ABS_HAT0Y);
    d.absmin[ABS_HAT0X] = d.absmin[ABS_HAT0Y] = -1;
    d.absmax[ABS_HAT0X] = d.absmax[ABS_HAT0Y] = 1;
    if (write(fd, &d, sizeof d) != (ssize_t)sizeof d || ioctl(fd, UI_DEV_CREATE) != 0) {
        printf("gamepad_test: uinput-Gerät ließ sich nicht anlegen – übersprungen\n");
        close(fd);
        return;
    }
    nhal_gamepad_state s;
    const int slot = find_virtual(G, &s);
    CHECK(slot >= 0);
    if (slot >= 0) {
        CHECK(s.standard_mapping && s.buttons == 0);
        emit(fd, EV_KEY, BTN_SOUTH, 1);
        emit(fd, EV_ABS, ABS_X, 32767);
        emit(fd, EV_ABS, ABS_Y, -32768);
        emit(fd, EV_ABS, ABS_Z, 255);
        emit(fd, EV_ABS, ABS_HAT0Y, -1);
        emit(fd, EV_SYN, SYN_REPORT, 0);
        for (int t = 0; t < 100; ++t) {
            G->poll();
            G->state((uint32_t)slot, &s);
            if (s.buttons & NHAL_GAMEPAD_SOUTH) break;
            usleep(5000);
        }
        CHECK(s.buttons == (NHAL_GAMEPAD_SOUTH | NHAL_GAMEPAD_DPAD_UP));
        CHECK(s.axes[NHAL_GAMEPAD_LEFT_X] > 0.99f && s.axes[NHAL_GAMEPAD_LEFT_Y] < -0.99f);
        CHECK(s.axes[NHAL_GAMEPAD_LEFT_TRIGGER] > 0.99f && s.axes[NHAL_GAMEPAD_RIGHT_TRIGGER] == 0.0f);
        printf("gamepad_test: virtuelles Gamepad über evdev geprüft (Platz %d)\n", slot);
    }
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    if (slot >= 0) {
        bool gone = false;
        for (int t = 0; t < 100 && !gone; ++t) {
            G->poll();
            G->state((uint32_t)slot, &s);
            gone = !s.connected;
            usleep(5000);
        }
        CHECK(gone); /* abgezogen */
    }
}
#endif

int main(void) {
    const nhal_request req = { NHAL_FEATURE_INPUT_GAMEPAD, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_input_gamepad_v1* G = nhal_get_input_gamepad_v1(ctx);
    if (!G) return check_report("gamepad_test");

    for (int frame = 0; frame < 3; ++frame) G->poll();
    uint32_t seen = 0;
    for (uint32_t i = 0; i < NHAL_GAMEPAD_MAX; ++i) {
        nhal_gamepad_state s;
        CHECK(G->state(i, &s));
        if (!s.connected) {
            CHECK(s.buttons == 0);
            continue;
        }
        ++seen;
        printf("gamepad_test: Platz %u: %s (%s)\n", i, s.name, s.standard_mapping ? "Standard" : "unbekannte Belegung");
        for (int a = 0; a < NHAL_GAMEPAD_AXIS_COUNT; ++a) CHECK(s.axes[a] >= -1.0f && s.axes[a] <= 1.0f);
        CHECK(s.axes[NHAL_GAMEPAD_LEFT_TRIGGER] >= 0.0f);
    }
    CHECK(seen == G->connected_count());
    nhal_gamepad_state s;
    CHECK(!G->state(NHAL_GAMEPAD_MAX, &s));
    CHECK(!G->state(0, NULL));
    printf("gamepad_test: %u Gamepad(s) verbunden\n", seen);
#if defined(__linux__)
    virtual_pad(G);
#endif
    nhal_shutdown(ctx);
    return check_report("gamepad_test");
}
