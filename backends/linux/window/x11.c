/*
 * window.basic – Linux unter X11 (Xlib). Unter Wayland gilt wayland.c, außer
 * NHAL_WINDOW_BACKEND=x11 (dann über XWayland); siehe basic.c.
 *
 * Tasten: X-Keycode − 8 = evdev-Code (physische Position), daraus nhal_key –
 * WASD bleibt WASD auch auf AZERTY. Text getrennt davon über XIM bzw.
 * XLookupString. Wiederholungen kommen dank XkbSetDetectableAutoRepeat als
 * KeyPress ohne KeyRelease dazwischen.
 * inject_key schickt ein KeyPress/KeyRelease mit XSendEvent an das Fenster;
 * es läuft also durch den X-Server und dieselbe Übersetzung.
 * Datei-Drops über XDND (Version 5, text/uri-list, nur lokale Dateien);
 * Übertragungen in Stücken (INCR) gibt es nicht, die Liste darf also nicht
 * größer sein, als der X-Server in einer Eigenschaft erlaubt.
 * Zeiger fangen: XGrabPointer auf das Fenster, unsichtbarer Zeiger, nach jeder
 * Bewegung zurück in die Mitte (XWarpPointer); die Rücksprünge selbst werden
 * nicht gemeldet. Vollbild und Aktivieren über EWMH (_NET_WM_STATE,
 * _NET_ACTIVE_WINDOW); ohne Fenstermanager haben sie keine Wirkung.
 * Zwischenablage: ein unsichtbares Hilfsfenster besitzt die Selection CLIPBOARD und beantwortet
 * SelectionRequest (TARGETS, UTF8_STRING, STRING). Lesen fragt den Besitzer mit XConvertSelection und
 * wartet bis zu einer Sekunde auf SelectionNotify; die übrigen Ereignisse bleiben dabei in der Schlange.
 * Übertragungen in Stücken (INCR) gibt es auch hier nicht: zu große Texte meldet NHAL als Fehler.
 * Noch nicht: Touch und Stift (XInput2), HiDPI (scale 1).
 * Threads: alle Aufrufe aus einem Thread.
 */
#define _GNU_SOURCE

#include "linux/window/backends.h"
#include "common/window/key_name.h"
#include "common/window/queue.h"
#include "common/window/run.h"
#include "common/window/uri_list.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_WINDOWS 16u

typedef struct x_window {
    uint32_t id;
    Window xid;
    XIC xic;
    uint32_t width, height;
    bool focused, text_input, cursor_hidden;
    nhal_window_cursor cursor;         /* set_cursor */
    bool relative, locked, fullscreen; /* Zeiger fangen gewünscht / aktiv; Vollbild gewünscht */
    bool no_activate;                  /* NHAL_WINDOW_NO_ACTIVATE */
    bool has_text_rect;                /* set_text_input_rect gerufen */
    bool resizable, shown;             /* NHAL_WINDOW_RESIZABLE; show(true) bzw. ohne HIDDEN angelegt */
    bool has_pending;                  /* set_state bei verstecktem Fenster: gilt mit show(true) */
    nhal_window_state pending;
    int32_t text_x, text_y;            /* Punkte = Pixel (scale 1) */
    uint32_t text_h;
    float mx, my;
    uint32_t buttons;
    uint32_t last_button, clicks;
    double last_click;
    float last_cx, last_cy;
    nhal_window_xlib native;
} x_window;

static struct {
    Display* dpy;
    XIM xim;
    Atom wm_delete, wm_protocols, net_wm_name, utf8, motif_hints;
    Atom xdnd_aware, xdnd_enter, xdnd_position, xdnd_status, xdnd_leave, xdnd_drop, xdnd_finished, xdnd_selection,
        xdnd_copy, xdnd_type_list, uri_list, drop_prop;
    Window dnd_source;
    long dnd_version;
    bool dnd_uris;
    uint32_t dnd_window;
    float dnd_x, dnd_y;
    Cursor blank;
    Cursor shapes[NHAL_CURSOR_COUNT]; /* Font-Zeiger je Form, beim ersten Gebrauch angelegt */
    x_window win[MAX_WINDOWS];
    uint32_t next_id;
    bool down[256]; /* gedrückte X-Keycodes für repeat */
    nhal_evq q;
    const nhal_allocator* alloc;
    Window clip_win;              /* Hilfsfenster für die Zwischenablage (beim ersten Gebrauch) */
    Atom clipboard, targets, incr, clip_prop;
    char* clip_text;              /* eigener Inhalt, solange wir Besitzer sind */
    size_t clip_len;
} X;

/* evdev-Code → nhal_key */
nhal_key nhal_linux_key_from_evdev(unsigned code) {
    switch (code) {
    case KEY_A: return NHAL_KEY_A; case KEY_B: return NHAL_KEY_B; case KEY_C: return NHAL_KEY_C;
    case KEY_D: return NHAL_KEY_D; case KEY_E: return NHAL_KEY_E; case KEY_F: return NHAL_KEY_F;
    case KEY_G: return NHAL_KEY_G; case KEY_H: return NHAL_KEY_H; case KEY_I: return NHAL_KEY_I;
    case KEY_J: return NHAL_KEY_J; case KEY_K: return NHAL_KEY_K; case KEY_L: return NHAL_KEY_L;
    case KEY_M: return NHAL_KEY_M; case KEY_N: return NHAL_KEY_N; case KEY_O: return NHAL_KEY_O;
    case KEY_P: return NHAL_KEY_P; case KEY_Q: return NHAL_KEY_Q; case KEY_R: return NHAL_KEY_R;
    case KEY_S: return NHAL_KEY_S; case KEY_T: return NHAL_KEY_T; case KEY_U: return NHAL_KEY_U;
    case KEY_V: return NHAL_KEY_V; case KEY_W: return NHAL_KEY_W; case KEY_X: return NHAL_KEY_X;
    case KEY_Y: return NHAL_KEY_Y; case KEY_Z: return NHAL_KEY_Z;
    case KEY_1: return NHAL_KEY_1; case KEY_2: return NHAL_KEY_2; case KEY_3: return NHAL_KEY_3;
    case KEY_4: return NHAL_KEY_4; case KEY_5: return NHAL_KEY_5; case KEY_6: return NHAL_KEY_6;
    case KEY_7: return NHAL_KEY_7; case KEY_8: return NHAL_KEY_8; case KEY_9: return NHAL_KEY_9;
    case KEY_0: return NHAL_KEY_0;
    case KEY_F1: return NHAL_KEY_F1; case KEY_F2: return NHAL_KEY_F2; case KEY_F3: return NHAL_KEY_F3;
    case KEY_F4: return NHAL_KEY_F4; case KEY_F5: return NHAL_KEY_F5; case KEY_F6: return NHAL_KEY_F6;
    case KEY_F7: return NHAL_KEY_F7; case KEY_F8: return NHAL_KEY_F8; case KEY_F9: return NHAL_KEY_F9;
    case KEY_F10: return NHAL_KEY_F10; case KEY_F11: return NHAL_KEY_F11; case KEY_F12: return NHAL_KEY_F12;
    case KEY_F13: return NHAL_KEY_F13; case KEY_F14: return NHAL_KEY_F14; case KEY_F15: return NHAL_KEY_F15;
    case KEY_F16: return NHAL_KEY_F16; case KEY_F17: return NHAL_KEY_F17; case KEY_F18: return NHAL_KEY_F18;
    case KEY_F19: return NHAL_KEY_F19; case KEY_F20: return NHAL_KEY_F20;
    case KEY_ENTER: return NHAL_KEY_ENTER; case KEY_ESC: return NHAL_KEY_ESCAPE;
    case KEY_BACKSPACE: return NHAL_KEY_BACKSPACE; case KEY_TAB: return NHAL_KEY_TAB;
    case KEY_SPACE: return NHAL_KEY_SPACE; case KEY_MINUS: return NHAL_KEY_MINUS;
    case KEY_EQUAL: return NHAL_KEY_EQUAL; case KEY_LEFTBRACE: return NHAL_KEY_LEFT_BRACKET;
    case KEY_RIGHTBRACE: return NHAL_KEY_RIGHT_BRACKET; case KEY_BACKSLASH: return NHAL_KEY_BACKSLASH;
    case KEY_SEMICOLON: return NHAL_KEY_SEMICOLON; case KEY_APOSTROPHE: return NHAL_KEY_APOSTROPHE;
    case KEY_GRAVE: return NHAL_KEY_GRAVE; case KEY_COMMA: return NHAL_KEY_COMMA;
    case KEY_DOT: return NHAL_KEY_PERIOD; case KEY_SLASH: return NHAL_KEY_SLASH;
    case KEY_102ND: return NHAL_KEY_INTL_BACKSLASH; case KEY_CAPSLOCK: return NHAL_KEY_CAPS_LOCK;
    case KEY_LEFTSHIFT: return NHAL_KEY_LEFT_SHIFT; case KEY_RIGHTSHIFT: return NHAL_KEY_RIGHT_SHIFT;
    case KEY_LEFTCTRL: return NHAL_KEY_LEFT_CTRL; case KEY_RIGHTCTRL: return NHAL_KEY_RIGHT_CTRL;
    case KEY_LEFTALT: return NHAL_KEY_LEFT_ALT; case KEY_RIGHTALT: return NHAL_KEY_RIGHT_ALT;
    case KEY_LEFTMETA: return NHAL_KEY_LEFT_SUPER; case KEY_RIGHTMETA: return NHAL_KEY_RIGHT_SUPER;
    case KEY_UP: return NHAL_KEY_UP; case KEY_DOWN: return NHAL_KEY_DOWN;
    case KEY_LEFT: return NHAL_KEY_LEFT; case KEY_RIGHT: return NHAL_KEY_RIGHT;
    case KEY_HOME: return NHAL_KEY_HOME; case KEY_END: return NHAL_KEY_END;
    case KEY_PAGEUP: return NHAL_KEY_PAGE_UP; case KEY_PAGEDOWN: return NHAL_KEY_PAGE_DOWN;
    case KEY_INSERT: return NHAL_KEY_INSERT; case KEY_DELETE: return NHAL_KEY_DELETE;
    case KEY_SYSRQ: return NHAL_KEY_PRINT_SCREEN; case KEY_SCROLLLOCK: return NHAL_KEY_SCROLL_LOCK;
    case KEY_PAUSE: return NHAL_KEY_PAUSE; case KEY_COMPOSE: return NHAL_KEY_MENU;
    case KEY_NUMLOCK: return NHAL_KEY_NUM_LOCK;
    case KEY_KP0: return NHAL_KEY_KP_0; case KEY_KP1: return NHAL_KEY_KP_1; case KEY_KP2: return NHAL_KEY_KP_2;
    case KEY_KP3: return NHAL_KEY_KP_3; case KEY_KP4: return NHAL_KEY_KP_4; case KEY_KP5: return NHAL_KEY_KP_5;
    case KEY_KP6: return NHAL_KEY_KP_6; case KEY_KP7: return NHAL_KEY_KP_7; case KEY_KP8: return NHAL_KEY_KP_8;
    case KEY_KP9: return NHAL_KEY_KP_9; case KEY_KPDOT: return NHAL_KEY_KP_DECIMAL;
    case KEY_KPSLASH: return NHAL_KEY_KP_DIVIDE; case KEY_KPASTERISK: return NHAL_KEY_KP_MULTIPLY;
    case KEY_KPMINUS: return NHAL_KEY_KP_SUBTRACT; case KEY_KPPLUS: return NHAL_KEY_KP_ADD;
    case KEY_KPENTER: return NHAL_KEY_KP_ENTER; case KEY_KPEQUAL: return NHAL_KEY_KP_EQUAL;
    default: return NHAL_KEY_UNKNOWN;
    }
}

uint32_t nhal_linux_keysym_char(uint32_t sym) {
    const uint32_t c = xkb_keysym_to_utf32((xkb_keysym_t)sym);
    if (c) return c;
    switch (sym) { /* Tottasten */
    case XKB_KEY_dead_grave: return 0x60u;
    case XKB_KEY_dead_acute: return 0xB4u;
    case XKB_KEY_dead_circumflex: return 0x5Eu;
    case XKB_KEY_dead_tilde: return 0x7Eu;
    case XKB_KEY_dead_macron: return 0xAFu;
    case XKB_KEY_dead_breve: return 0x2D8u;
    case XKB_KEY_dead_abovedot: return 0x2D9u;
    case XKB_KEY_dead_diaeresis: return 0xA8u;
    case XKB_KEY_dead_abovering: return 0xB0u;
    case XKB_KEY_dead_doubleacute: return 0x2DDu;
    case XKB_KEY_dead_caron: return 0x2C7u;
    case XKB_KEY_dead_cedilla: return 0xB8u;
    case XKB_KEY_dead_ogonek: return 0x2DBu;
    default: return 0;
    }
}

unsigned nhal_linux_evdev_from_key(nhal_key k) {
    for (unsigned c = 1; c < 248u; ++c) {
        if (nhal_linux_key_from_evdev(c) == k) return c;
    }
    return 0;
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t mods_from_state(unsigned state) {
    uint32_t m = 0;
    if (state & ShiftMask) m |= NHAL_MOD_SHIFT;
    if (state & ControlMask) m |= NHAL_MOD_CTRL;
    if (state & Mod1Mask) m |= NHAL_MOD_ALT;
    if (state & Mod4Mask) m |= NHAL_MOD_SUPER;
    if (state & LockMask) m |= NHAL_MOD_CAPS_LOCK;
    return m;
}

/* X meldet den Zustand vor dem Ereignis; die Schnittstelle will den danach. */
static uint32_t mods_after(unsigned state, nhal_key k, bool down) {
    uint32_t m = mods_from_state(state), bit = 0;
    switch (k) {
    case NHAL_KEY_LEFT_SHIFT: case NHAL_KEY_RIGHT_SHIFT: bit = NHAL_MOD_SHIFT; break;
    case NHAL_KEY_LEFT_CTRL: case NHAL_KEY_RIGHT_CTRL: bit = NHAL_MOD_CTRL; break;
    case NHAL_KEY_LEFT_ALT: case NHAL_KEY_RIGHT_ALT: bit = NHAL_MOD_ALT; break;
    case NHAL_KEY_LEFT_SUPER: case NHAL_KEY_RIGHT_SUPER: bit = NHAL_MOD_SUPER; break;
    case NHAL_KEY_CAPS_LOCK: m ^= NHAL_MOD_CAPS_LOCK; return m;
    default: return m;
    }
    return down ? (m | bit) : (m & ~bit);
}

static void lock_pointer(x_window* w, bool on);

static x_window* find(uint32_t id) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (id && X.win[i].id == id) return &X.win[i];
    }
    return NULL;
}

static x_window* find_x(Window w) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (X.win[i].id && X.win[i].xid == w) return &X.win[i];
    }
    return NULL;
}

static nhal_status no_window(void) { return nhal_status_error(NHAL_ERR_NOT_FOUND, "Unbekanntes Fenster"); }

static nhal_status ensure_display(void) {
    if (X.dpy) return nhal_status_ok();
    X.dpy = XOpenDisplay(NULL);
    if (!X.dpy) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein X-Server (DISPLAY nicht gesetzt oder nicht erreichbar)");
    Bool supported = False;
    XkbSetDetectableAutoRepeat(X.dpy, True, &supported);
    X.wm_delete = XInternAtom(X.dpy, "WM_DELETE_WINDOW", False);
    X.wm_protocols = XInternAtom(X.dpy, "WM_PROTOCOLS", False);
    X.net_wm_name = XInternAtom(X.dpy, "_NET_WM_NAME", False);
    X.utf8 = XInternAtom(X.dpy, "UTF8_STRING", False);
    X.motif_hints = XInternAtom(X.dpy, "_MOTIF_WM_HINTS", False);
    X.xdnd_aware = XInternAtom(X.dpy, "XdndAware", False);
    X.xdnd_enter = XInternAtom(X.dpy, "XdndEnter", False);
    X.xdnd_position = XInternAtom(X.dpy, "XdndPosition", False);
    X.xdnd_status = XInternAtom(X.dpy, "XdndStatus", False);
    X.xdnd_leave = XInternAtom(X.dpy, "XdndLeave", False);
    X.xdnd_drop = XInternAtom(X.dpy, "XdndDrop", False);
    X.xdnd_finished = XInternAtom(X.dpy, "XdndFinished", False);
    X.xdnd_selection = XInternAtom(X.dpy, "XdndSelection", False);
    X.xdnd_copy = XInternAtom(X.dpy, "XdndActionCopy", False);
    X.xdnd_type_list = XInternAtom(X.dpy, "XdndTypeList", False);
    X.uri_list = XInternAtom(X.dpy, "text/uri-list", False);
    X.drop_prop = XInternAtom(X.dpy, "NHAL_DROP", False);
    X.xim = XOpenIM(X.dpy, NULL, NULL, NULL); /* ohne Eingabemethode: XLookupString */
    static const char empty[8] = { 0 };
    const Pixmap pm = XCreateBitmapFromData(X.dpy, DefaultRootWindow(X.dpy), empty, 8, 8);
    XColor black;
    memset(&black, 0, sizeof black);
    X.blank = XCreatePixmapCursor(X.dpy, pm, pm, &black, &black, 0, 0);
    XFreePixmap(X.dpy, pm);
    return nhal_status_ok();
}

static void set_title(x_window* w, const char* title) {
    const char* t = title ? title : "";
    XStoreName(X.dpy, w->xid, t);
    XChangeProperty(X.dpy, w->xid, X.net_wm_name, X.utf8, 8, PropModeReplace, (const unsigned char*)t, (int)strlen(t));
}

static void fixed_size(x_window* w, bool resizable) {
    XSizeHints* h = XAllocSizeHints();
    if (!h) return;
    if (!resizable) {
        h->flags = PMinSize | PMaxSize;
        h->min_width = h->max_width = (int)w->width;
        h->min_height = h->max_height = (int)w->height;
    }
    XSetWMNormalHints(X.dpy, w->xid, h);
    XFree(h);
}

static nhal_status win_create(const nhal_window_desc* d, uint32_t* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_id ist NULL");
    *out = 0;
    nhal_status s = ensure_display();
    if (s.code) return s;
    x_window* w = NULL;
    for (uint32_t i = 0; i < MAX_WINDOWS && !w; ++i) {
        if (!X.win[i].id) w = &X.win[i];
    }
    if (!w) return nhal_status_error(NHAL_ERR_BUSY, "Zu viele Fenster (höchstens 16)");
    memset(w, 0, sizeof *w);
    w->width = d && d->width ? d->width : 1280u;
    w->height = d && d->height ? d->height : 720u;
    const uint32_t flags = d ? d->flags : 0;
    const int screen = DefaultScreen(X.dpy);
    XSetWindowAttributes a;
    memset(&a, 0, sizeof a);
    a.background_pixel = BlackPixel(X.dpy, screen);
    a.event_mask = KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                   EnterWindowMask | LeaveWindowMask | FocusChangeMask | StructureNotifyMask | ExposureMask;
    w->xid = XCreateWindow(X.dpy, RootWindow(X.dpy, screen), 0, 0, w->width, w->height, 0, CopyFromParent,
                           InputOutput, CopyFromParent, CWBackPixel | CWEventMask, &a);
    if (!w->xid) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "XCreateWindow fehlgeschlagen");
    XSetWMProtocols(X.dpy, w->xid, &X.wm_delete, 1);
    const Atom xdnd_version = 5;
    XChangeProperty(X.dpy, w->xid, X.xdnd_aware, XA_ATOM, 32, PropModeReplace, (const unsigned char*)&xdnd_version, 1);
    set_title(w, d ? d->title : NULL);
    fixed_size(w, (flags & NHAL_WINDOW_RESIZABLE) != 0);
    if (flags & NHAL_WINDOW_BORDERLESS) {
        const long hints[5] = { 2, 0, 0, 0, 0 }; /* MWM_HINTS_DECORATIONS, keine Dekoration */
        XChangeProperty(X.dpy, w->xid, X.motif_hints, X.motif_hints, 32, PropModeReplace, (const unsigned char*)hints, 5);
    }
    if (X.xim) {
        w->xic = XCreateIC(X.xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, w->xid,
                           XNFocusWindow, w->xid, (char*)NULL);
    }
    w->no_activate = (flags & NHAL_WINDOW_NO_ACTIVATE) != 0;
    if (w->no_activate) { /* EWMH: Nutzerzeit 0 = beim Abbilden keinen Fokus geben */
        const long zero = 0;
        XChangeProperty(X.dpy, w->xid, XInternAtom(X.dpy, "_NET_WM_USER_TIME", False), XA_CARDINAL, 32,
                        PropModeReplace, (const unsigned char*)&zero, 1);
    }
    w->resizable = (flags & NHAL_WINDOW_RESIZABLE) != 0;
    w->shown = !(flags & NHAL_WINDOW_HIDDEN);
    if (w->shown) XMapWindow(X.dpy, w->xid);
    XFlush(X.dpy);
    uint32_t id = ++X.next_id;
    if (!id) id = X.next_id = 1;
    w->id = id;
    w->text_input = true;
    w->native = (nhal_window_xlib){ X.dpy, (unsigned long)w->xid };
    *out = id;
    return nhal_status_ok();
}

static void win_destroy(uint32_t id) {
    x_window* w = find(id);
    if (!w) return;
    if (X.dnd_window == w->id) X.dnd_window = 0;
    lock_pointer(w, false);
    if (w->xic) XDestroyIC(w->xic);
    XDestroyWindow(X.dpy, w->xid);
    XFlush(X.dpy);
    memset(w, 0, sizeof *w);
}

static void prepare_state(x_window* w, nhal_window_state s);

static nhal_status win_show(uint32_t id, bool visible) {
    x_window* w = find(id);
    if (!w) return no_window();
    if (visible) {
        if (w->has_pending) { /* gewünschten Zustand vor dem Mappen eintragen: kein Flackern */
            w->has_pending = false;
            prepare_state(w, w->pending);
        }
        w->shown = true;
        XMapWindow(X.dpy, w->xid);
    } else {
        w->shown = false;
        XUnmapWindow(X.dpy, w->xid);
    }
    XFlush(X.dpy);
    return nhal_status_ok();
}

static nhal_status win_set_title(uint32_t id, const char* title) {
    x_window* w = find(id);
    if (!w) return no_window();
    set_title(w, title);
    XFlush(X.dpy);
    return nhal_status_ok();
}

static nhal_status win_set_size(uint32_t id, uint32_t width, uint32_t height) {
    x_window* w = find(id);
    if (!w) return no_window();
    if (!width || !height) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Größe 0");
    XResizeWindow(X.dpy, w->xid, width, height);
    XFlush(X.dpy);
    return nhal_status_ok(); /* die neue Größe meldet RESIZE */
}

static nhal_status win_size(uint32_t id, nhal_window_size* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    x_window* w = find(id);
    if (!w) return no_window();
    *out = (nhal_window_size){ w->width, w->height, w->width, w->height, 1.0f };
    return nhal_status_ok();
}

static nhal_status win_native(uint32_t id, nhal_window_native* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    x_window* w = find(id);
    if (!w) return no_window();
    out->kind = NHAL_WINDOW_NATIVE_XLIB;
    out->handle = &w->native;
    return nhal_status_ok();
}

static bool win_focused(uint32_t id) {
    const x_window* w = find(id);
    return w && w->focused;
}

/* Latin-1 aus XLookupString nach UTF-8. */
static void latin1_to_utf8(const char* in, int n, char* out, size_t cap) {
    size_t o = 0;
    for (int i = 0; i < n && o + 3 < cap; ++i) {
        const unsigned char c = (unsigned char)in[i];
        if (c < 0x80) {
            out[o++] = (char)c;
        } else {
            out[o++] = (char)(0xC0 | (c >> 6));
            out[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[o] = '\0';
}

static void key_event(x_window* w, XKeyEvent* k, bool down) {
    const unsigned code = k->keycode >= 8 ? k->keycode - 8 : 0;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = down ? NHAL_EVENT_KEY_DOWN : NHAL_EVENT_KEY_UP;
    e.window = w->id;
    e.time = now_seconds();
    e.key.key = nhal_linux_key_from_evdev(code);
    e.key.mods = mods_after(k->state, e.key.key, down);
    e.key.native = code;
    const unsigned kc = k->keycode & 0xFFu;
    e.key.repeat = down && X.down[kc];
    X.down[kc] = down;
    nhal_evq_push(&X.q, &e);
    if (!down || !w->text_input || (k->state & (ControlMask | Mod4Mask))) return;
    char buf[64], utf8[200];
    KeySym sym;
    int n;
    if (w->xic) {
        Status st;
        n = Xutf8LookupString(w->xic, k, buf, (int)sizeof buf - 1, &sym, &st);
        if (st != XLookupChars && st != XLookupBoth) n = 0;
        buf[n > 0 ? n : 0] = '\0';
        snprintf(utf8, sizeof utf8, "%s", buf);
    } else {
        n = XLookupString(k, buf, (int)sizeof buf - 1, &sym, NULL);
        latin1_to_utf8(buf, n, utf8, sizeof utf8);
    }
    if (n <= 0 || (unsigned char)utf8[0] < 0x20 || utf8[0] == 0x7F) return; /* Steuerzeichen sind keine Texteingabe */
    nhal_input_event t;
    memset(&t, 0, sizeof t);
    t.type = NHAL_EVENT_TEXT_INPUT;
    t.window = w->id;
    t.time = e.time;
    t.text.cursor = -1;
    nhal_evq_push_text(&X.q, t, utf8);
}

/* Zeiger fangen bzw. freigeben (siehe Kopf). */
static void lock_pointer(x_window* w, bool on) {
    if (on == w->locked) return;
    if (on) {
        const int cx = (int)w->width / 2, cy = (int)w->height / 2;
        const int r = XGrabPointer(X.dpy, w->xid, True, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
                                   GrabModeAsync, w->xid, X.blank, CurrentTime);
        if (r != GrabSuccess) return; /* später erneut, etwa beim nächsten Fokus */
        XWarpPointer(X.dpy, None, w->xid, 0, 0, 0, 0, cx, cy);
        w->mx = (float)cx;
        w->my = (float)cy;
    } else {
        XUngrabPointer(X.dpy, CurrentTime);
    }
    XFlush(X.dpy);
    w->locked = on;
}

/* EWMH-Nachricht an den Fenstermanager. */
static void wm_message(x_window* w, const char* type, long a0, long a1, long a2) {
    XEvent e;
    memset(&e, 0, sizeof e);
    e.xclient.type = ClientMessage;
    e.xclient.window = w->xid;
    e.xclient.message_type = XInternAtom(X.dpy, type, False);
    e.xclient.format = 32;
    e.xclient.data.l[0] = a0;
    e.xclient.data.l[1] = a1;
    e.xclient.data.l[2] = a2;
    XSendEvent(X.dpy, DefaultRootWindow(X.dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    XFlush(X.dpy);
}

static void mouse_event(x_window* w, nhal_event_type type, float x, float y, int button, unsigned state) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    e.window = w->id;
    e.time = now_seconds();
    e.mouse.x = x;
    e.mouse.y = y;
    e.mouse.dx = x - w->mx;
    e.mouse.dy = y - w->my;
    e.mouse.mods = mods_from_state(state);
    if (button >= 0) {
        e.mouse.button = (nhal_mouse_button)button;
        if (type == NHAL_EVENT_MOUSE_DOWN) {
            w->buttons |= 1u << button;
            const bool again = w->last_button == (uint32_t)button && e.time - w->last_click < 0.4 &&
                               (x - w->last_cx) * (x - w->last_cx) + (y - w->last_cy) * (y - w->last_cy) < 25.0f;
            w->clicks = again ? w->clicks + 1u : 1u;
            w->last_button = (uint32_t)button;
            w->last_click = e.time;
            w->last_cx = x;
            w->last_cy = y;
            e.mouse.clicks = w->clicks;
        } else {
            w->buttons &= ~(1u << button);
        }
    }
    e.mouse.buttons = w->buttons;
    w->mx = x;
    w->my = y;
    nhal_evq_push(&X.q, &e);
}

/* ── Datei-Drops (XDND) ────────────────────────────────────────────────── */

static void xdnd_reply(Window target, Atom type, long l1, long l2, long l3, long l4, Window self) {
    XClientMessageEvent m;
    memset(&m, 0, sizeof m);
    m.type = ClientMessage;
    m.display = X.dpy;
    m.window = target;
    m.message_type = type;
    m.format = 32;
    m.data.l[0] = (long)self;
    m.data.l[1] = l1;
    m.data.l[2] = l2;
    m.data.l[3] = l3;
    m.data.l[4] = l4;
    XSendEvent(X.dpy, target, False, NoEventMask, (XEvent*)&m);
    XFlush(X.dpy);
}

static bool source_offers_uris(const XClientMessageEvent* c) {
    if (!(c->data.l[1] & 1)) { /* bis zu drei Typen in der Nachricht */
        for (int i = 2; i < 5; ++i) {
            if ((Atom)c->data.l[i] == X.uri_list) return true;
        }
        return false;
    }
    Atom type;
    int format;
    unsigned long n = 0, after = 0;
    unsigned char* data = NULL;
    bool found = false;
    if (XGetWindowProperty(X.dpy, (Window)c->data.l[0], X.xdnd_type_list, 0, 1024, False, XA_ATOM, &type, &format, &n,
                           &after, &data) == Success && data && format == 32) {
        for (unsigned long i = 0; i < n && !found; ++i) found = ((Atom*)data)[i] == X.uri_list;
    }
    if (data) XFree(data);
    return found;
}

static void xdnd_message(x_window* w, const XClientMessageEvent* c) {
    const Window source = (Window)c->data.l[0];
    if (c->message_type == X.xdnd_enter) {
        X.dnd_source = source;
        X.dnd_version = (long)((unsigned long)c->data.l[1] >> 24);
        X.dnd_uris = source_offers_uris(c);
        X.dnd_window = w->id;
    } else if (c->message_type == X.xdnd_position) {
        if (source != X.dnd_source) return;
        const int rx = (int)(((unsigned long)c->data.l[2] >> 16) & 0xFFFFu), ry = (int)((unsigned long)c->data.l[2] & 0xFFFFu);
        int x = 0, y = 0;
        Window child;
        XTranslateCoordinates(X.dpy, DefaultRootWindow(X.dpy), w->xid, rx, ry, &x, &y, &child);
        X.dnd_x = (float)x;
        X.dnd_y = (float)y;
        X.dnd_window = w->id;
        xdnd_reply(source, X.xdnd_status, X.dnd_uris ? 1L : 0L, 0, 0, X.dnd_uris ? (long)X.xdnd_copy : 0L, w->xid);
    } else if (c->message_type == X.xdnd_leave) {
        if (source == X.dnd_source) X.dnd_source = 0;
    } else if (c->message_type == X.xdnd_drop) {
        if (source != X.dnd_source) return;
        if (X.dnd_uris) {
            /* Antwort kommt als SelectionNotify, dann XdndFinished */
            XConvertSelection(X.dpy, X.xdnd_selection, X.uri_list, X.drop_prop, w->xid,
                              X.dnd_version >= 1 ? (Time)c->data.l[2] : CurrentTime);
            XFlush(X.dpy);
        } else {
            if (X.dnd_version >= 2) xdnd_reply(source, X.xdnd_finished, 0, 0, 0, 0, w->xid);
            X.dnd_source = 0;
        }
    }
}

static void xdnd_selection(x_window* w, const XSelectionEvent* sel) {
    if (sel->property != X.drop_prop || !X.dnd_source) return;
    Atom type;
    int format;
    unsigned long n = 0, after = 0;
    unsigned char* data = NULL;
    bool ok = false;
    if (XGetWindowProperty(X.dpy, w->xid, X.drop_prop, 0, 1L << 18, True, AnyPropertyType, &type, &format, &n, &after,
                           &data) == Success && data && format == 8) {
        static char path[NHAL_EVQ_STR]; /* längere Pfade passen nicht in die Warteschlange */
        const char* list = (const char*)data;
        uint32_t count = 0, index = 0;
        const char* c = list;
        while (nhal_uri_list_next(&c, list + n, path, sizeof path)) ++count;
        c = list;
        while (nhal_uri_list_next(&c, list + n, path, sizeof path)) {
            nhal_input_event e;
            memset(&e, 0, sizeof e);
            e.type = NHAL_EVENT_FILE_DROP;
            e.window = X.dnd_window ? X.dnd_window : w->id;
            e.time = now_seconds();
            e.drop.path = path;
            e.drop.x = X.dnd_x;
            e.drop.y = X.dnd_y;
            e.drop.index = index++;
            e.drop.count = count;
            nhal_evq_push(&X.q, &e); /* die Warteschlange kopiert den Pfad */
        }
        ok = count > 0;
    }
    if (data) XFree(data);
    if (X.dnd_version >= 2) xdnd_reply(X.dnd_source, X.xdnd_finished, ok ? 1L : 0L, ok ? (long)X.xdnd_copy : 0L, 0, 0, w->xid);
    X.dnd_source = 0;
}

static void clip_free(void) {
    if (X.clip_text) X.alloc->free(X.alloc->user, X.clip_text, X.clip_len + 1);
    X.clip_text = NULL;
    X.clip_len = 0;
}

/* Andere Programme fragen unseren Inhalt ab. */
static void clip_request(const XSelectionRequestEvent* r) {
    XEvent reply;
    memset(&reply, 0, sizeof reply);
    reply.xselection.type = SelectionNotify;
    reply.xselection.requestor = r->requestor;
    reply.xselection.selection = r->selection;
    reply.xselection.target = r->target;
    reply.xselection.time = r->time;
    reply.xselection.property = None; /* abgelehnt, bis unten etwas geschrieben ist */
    const Atom prop = r->property != None ? r->property : r->target; /* alte Clients ohne Eigenschaft */
    if (r->selection == X.clipboard && X.clip_text) {
        const long max_bytes = (XExtendedMaxRequestSize(X.dpy) ? XExtendedMaxRequestSize(X.dpy) : XMaxRequestSize(X.dpy)) * 4 - 256;
        if (r->target == X.targets) {
            const Atom list[] = { X.targets, X.utf8, XA_STRING };
            XChangeProperty(X.dpy, r->requestor, prop, XA_ATOM, 32, PropModeReplace, (const unsigned char*)list, 3);
            reply.xselection.property = prop;
        } else if ((r->target == X.utf8 || r->target == XA_STRING) && (long)X.clip_len <= max_bytes) {
            XChangeProperty(X.dpy, r->requestor, prop, r->target, 8, PropModeReplace, (const unsigned char*)X.clip_text,
                            (int)X.clip_len);
            reply.xselection.property = prop;
        }
    }
    XSendEvent(X.dpy, r->requestor, False, NoEventMask, &reply);
    XFlush(X.dpy);
}

static bool clip_event(XEvent* ev) {
    if (!X.clip_win || ev->xany.window != X.clip_win) return false;
    if (ev->type == SelectionRequest) clip_request(&ev->xselectionrequest);
    else if (ev->type == SelectionClear && ev->xselectionclear.selection == X.clipboard) clip_free();
    return true; /* SelectionNotify holt win_clipboard selbst ab */
}

static void handle(XEvent* ev) {
    if (XFilterEvent(ev, None)) return; /* Eingabemethode hat es verbraucht */
    if (clip_event(ev)) return;
    x_window* w = find_x(ev->xany.window);
    if (!w) return;
    switch (ev->type) {
    case KeyPress: key_event(w, &ev->xkey, true); break;
    case KeyRelease: key_event(w, &ev->xkey, false); break;
    case ButtonPress:
    case ButtonRelease: {
        const XButtonEvent* b = &ev->xbutton;
        const bool down = ev->type == ButtonPress;
        if (b->button >= 4 && b->button <= 7) { /* Rad: 4/5 senkrecht, 6/7 waagrecht */
            if (!down) break;
            nhal_input_event e;
            memset(&e, 0, sizeof e);
            e.type = NHAL_EVENT_MOUSE_WHEEL;
            e.window = w->id;
            e.time = now_seconds();
            e.wheel.dy = b->button == 4 ? 1.0f : b->button == 5 ? -1.0f : 0.0f;
            e.wheel.dx = b->button == 6 ? -1.0f : b->button == 7 ? 1.0f : 0.0f;
            e.wheel.x = (float)b->x;
            e.wheel.y = (float)b->y;
            e.wheel.mods = mods_from_state(b->state);
            nhal_evq_push(&X.q, &e);
            break;
        }
        const int button = b->button == 1 ? NHAL_MOUSE_LEFT : b->button == 2 ? NHAL_MOUSE_MIDDLE
                         : b->button == 3 ? NHAL_MOUSE_RIGHT : b->button == 8 ? NHAL_MOUSE_X1
                         : b->button == 9 ? NHAL_MOUSE_X2 : -1;
        if (button >= 0)
            mouse_event(w, down ? NHAL_EVENT_MOUSE_DOWN : NHAL_EVENT_MOUSE_UP, (float)b->x, (float)b->y, button, b->state);
        break;
    }
    case MotionNotify:
        if (w->locked) {
            const int cx = (int)w->width / 2, cy = (int)w->height / 2;
            const int dx = ev->xmotion.x - cx, dy = ev->xmotion.y - cy;
            if (!dx && !dy) break; /* unser eigener Rücksprung */
            nhal_input_event e;
            memset(&e, 0, sizeof e);
            e.type = NHAL_EVENT_MOUSE_MOVE;
            e.window = w->id;
            e.time = now_seconds();
            e.mouse.x = w->mx;
            e.mouse.y = w->my;
            e.mouse.dx = (float)dx;
            e.mouse.dy = (float)dy;
            e.mouse.buttons = w->buttons;
            e.mouse.mods = mods_from_state(ev->xmotion.state);
            nhal_evq_push(&X.q, &e);
            XWarpPointer(X.dpy, None, w->xid, 0, 0, 0, 0, cx, cy);
            break;
        }
        mouse_event(w, NHAL_EVENT_MOUSE_MOVE, (float)ev->xmotion.x, (float)ev->xmotion.y, -1, ev->xmotion.state);
        break;
    case EnterNotify:
        mouse_event(w, NHAL_EVENT_MOUSE_ENTER, (float)ev->xcrossing.x, (float)ev->xcrossing.y, -1, ev->xcrossing.state);
        break;
    case LeaveNotify:
        mouse_event(w, NHAL_EVENT_MOUSE_LEAVE, (float)ev->xcrossing.x, (float)ev->xcrossing.y, -1, ev->xcrossing.state);
        break;
    case FocusIn:
    case FocusOut: {
        const bool in = ev->type == FocusIn;
        if (w->focused == in) break;
        w->focused = in;
        if (w->xic) {
            if (in) XSetICFocus(w->xic); else XUnsetICFocus(w->xic);
        }
        if (in && w->relative) lock_pointer(w, true);
        if (!in) lock_pointer(w, false);
        nhal_input_event e;
        memset(&e, 0, sizeof e);
        e.type = in ? NHAL_EVENT_WINDOW_FOCUS : NHAL_EVENT_WINDOW_BLUR;
        e.window = w->id;
        e.time = now_seconds();
        nhal_evq_push(&X.q, &e);
        if (!in) memset(X.down, 0, sizeof X.down);
        break;
    }
    case ConfigureNotify: {
        const uint32_t nw = (uint32_t)ev->xconfigure.width, nh = (uint32_t)ev->xconfigure.height;
        if (nw == w->width && nh == w->height) break;
        w->width = nw;
        w->height = nh;
        nhal_input_event e;
        memset(&e, 0, sizeof e);
        e.type = NHAL_EVENT_WINDOW_RESIZE;
        e.window = w->id;
        e.time = now_seconds();
        e.resize = (nhal_resize_event){ nw, nh, nw, nh, 1.0f };
        nhal_evq_push(&X.q, &e);
        break;
    }
    case SelectionNotify: xdnd_selection(w, &ev->xselection); break;
    case ClientMessage:
        xdnd_message(w, &ev->xclient);
        if (ev->xclient.message_type == X.wm_protocols && (Atom)ev->xclient.data.l[0] == X.wm_delete) {
            nhal_input_event e;
            memset(&e, 0, sizeof e);
            e.type = NHAL_EVENT_WINDOW_CLOSE;
            e.window = w->id;
            e.time = now_seconds();
            nhal_evq_push(&X.q, &e);
        }
        break;
    default: break;
    }
}

static void win_poll(void) {
    if (!X.dpy) return;
    while (XPending(X.dpy)) {
        XEvent ev;
        XNextEvent(X.dpy, &ev);
        handle(&ev);
    }
}

static bool win_wait(uint32_t timeout_ms) {
    const uint32_t before = X.q.count;
    win_poll();
    if (X.q.count > before || !X.dpy) return X.q.count > before;
    struct pollfd p = { ConnectionNumber(X.dpy), POLLIN, 0 };
    if (poll(&p, 1, (int)timeout_ms) > 0) win_poll();
    return X.q.count > before;
}

static bool win_next(nhal_input_event* out) { return nhal_evq_pop(&X.q, out); }
static uint64_t win_dropped(void) { return X.q.dropped; }

static nhal_status win_text_input(uint32_t id, bool enabled) {
    x_window* w = find(id);
    if (!w) return no_window();
    w->text_input = enabled;
    return nhal_status_ok();
}

/* set_cursor: Zeiger aus dem Cursor-Font (gibt es auf jedem X-Server). Schräg: die Eckpfeile. */
static Cursor shape_cursor(nhal_window_cursor c) {
    static const unsigned font[NHAL_CURSOR_COUNT] = {
        XC_left_ptr, XC_xterm, XC_hand2, XC_sb_h_double_arrow, XC_sb_v_double_arrow,
        XC_top_right_corner, XC_top_left_corner, XC_fleur, XC_X_cursor,
    };
    if ((unsigned)c >= NHAL_CURSOR_COUNT) c = NHAL_CURSOR_ARROW;
    if (!X.shapes[c]) X.shapes[c] = XCreateFontCursor(X.dpy, font[c]);
    return X.shapes[c];
}

static void apply_cursor(x_window* w) {
    if (w->cursor_hidden) {
        XDefineCursor(X.dpy, w->xid, X.blank);
    } else if (w->cursor == NHAL_CURSOR_ARROW) {
        XUndefineCursor(X.dpy, w->xid);
    } else {
        XDefineCursor(X.dpy, w->xid, shape_cursor(w->cursor));
    }
    XFlush(X.dpy);
}

static nhal_status win_cursor(uint32_t id, bool visible) {
    x_window* w = find(id);
    if (!w) return no_window();
    w->cursor_hidden = !visible;
    apply_cursor(w);
    return nhal_status_ok();
}

static nhal_status win_set_cursor(uint32_t id, nhal_window_cursor cursor) {
    if ((unsigned)cursor >= NHAL_CURSOR_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannte Zeigerform");
    x_window* w = find(id);
    if (!w) return no_window();
    w->cursor = cursor;
    apply_cursor(w);
    return nhal_status_ok();
}

/* Zwischenablage über die Selection CLIPBOARD (siehe Kopf). */
static nhal_status clip_setup(void) {
    nhal_status s = ensure_display();
    if (s.code) return s;
    if (X.clip_win) return nhal_status_ok();
    X.clip_win = XCreateSimpleWindow(X.dpy, DefaultRootWindow(X.dpy), -10, -10, 1, 1, 0, 0, 0); /* nie gezeigt */
    if (!X.clip_win) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Hilfsfenster für die Zwischenablage fehlt");
    X.clipboard = XInternAtom(X.dpy, "CLIPBOARD", False);
    X.targets = XInternAtom(X.dpy, "TARGETS", False);
    X.incr = XInternAtom(X.dpy, "INCR", False);
    X.clip_prop = XInternAtom(X.dpy, "NHAL_CLIPBOARD", False);
    return nhal_status_ok();
}

static void copy_out(const char* text, size_t len, char* out, size_t capacity, size_t* out_len) {
    *out_len = len;
    if (!out || !capacity) return;
    size_t n = len < capacity - 1 ? len : capacity - 1;
    while (n > 0 && n < len && ((unsigned char)text[n] & 0xC0u) == 0x80u) --n; /* nicht mitten im Zeichen */
    memcpy(out, text, n);
    out[n] = '\0';
}

static nhal_status win_set_clipboard(const char* utf8) {
    nhal_status s = clip_setup();
    if (s.code) return s;
    clip_free();
    if (!utf8 || !*utf8) {
        if (XGetSelectionOwner(X.dpy, X.clipboard) == X.clip_win) XSetSelectionOwner(X.dpy, X.clipboard, None, CurrentTime);
        XFlush(X.dpy);
        return nhal_status_ok();
    }
    const size_t len = strlen(utf8);
    X.clip_text = (char*)X.alloc->alloc(X.alloc->user, len + 1, 1);
    if (!X.clip_text) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Zwischenablage");
    memcpy(X.clip_text, utf8, len + 1);
    X.clip_len = len;
    XSetSelectionOwner(X.dpy, X.clipboard, X.clip_win, CurrentTime);
    XFlush(X.dpy);
    if (XGetSelectionOwner(X.dpy, X.clipboard) != X.clip_win) {
        clip_free();
        return nhal_status_error(NHAL_ERR_BUSY, "X-Server hat den Besitz der Zwischenablage nicht übergeben");
    }
    return nhal_status_ok();
}

static nhal_status win_clipboard(char* out, size_t capacity, size_t* out_len) {
    if (!out_len) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_len ist NULL");
    *out_len = 0;
    if (out && capacity) out[0] = '\0';
    nhal_status s = clip_setup();
    if (s.code) return s;
    const Window owner = XGetSelectionOwner(X.dpy, X.clipboard);
    if (owner == None) return nhal_status_ok(); /* leer */
    if (owner == X.clip_win) {
        if (X.clip_text) copy_out(X.clip_text, X.clip_len, out, capacity, out_len);
        return nhal_status_ok();
    }
    XDeleteProperty(X.dpy, X.clip_win, X.clip_prop);
    XConvertSelection(X.dpy, X.clipboard, X.utf8, X.clip_prop, X.clip_win, CurrentTime);
    XFlush(X.dpy);
    XEvent ev;
    const double until = now_seconds() + 1.0;
    bool got = false;
    while (!(got = XCheckTypedWindowEvent(X.dpy, X.clip_win, SelectionNotify, &ev))) {
        const double left = until - now_seconds();
        if (left <= 0) break;
        struct pollfd p = { ConnectionNumber(X.dpy), POLLIN, 0 };
        poll(&p, 1, (int)(left * 1000.0) + 1);
        XPending(X.dpy); /* liest vom Server, ohne fremde Ereignisse zu verbrauchen */
    }
    if (!got) return nhal_status_error(NHAL_ERR_BUSY, "Besitzer der Zwischenablage antwortet nicht (1 s)");
    if (ev.xselection.property == None) return nhal_status_ok(); /* kein Text in der Ablage */
    Atom type;
    int format;
    unsigned long n = 0, after = 0;
    unsigned char* data = NULL;
    if (XGetWindowProperty(X.dpy, X.clip_win, X.clip_prop, 0, 1L << 22, True, AnyPropertyType, &type, &format, &n, &after,
                           &data) != Success) {
        return nhal_status_error(NHAL_ERR_IO, "Inhalt der Zwischenablage nicht lesbar");
    }
    if (type == X.incr) {
        if (data) XFree(data);
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Text in der Zwischenablage zu groß (INCR gibt es unter X11 noch nicht)");
    }
    if (data && format == 8) copy_out((const char*)data, (size_t)n, out, capacity, out_len);
    if (data) XFree(data);
    return nhal_status_ok();
}

static nhal_status win_relative_mouse(uint32_t id, bool enabled) {
    x_window* w = find(id);
    if (!w) return no_window();
    w->relative = enabled;
    if (!enabled || w->focused) lock_pointer(w, enabled);
    return nhal_status_ok();
}

static bool win_is_fullscreen(uint32_t id) {
    const x_window* w = find(id);
    return w && w->fullscreen;
}

static nhal_status win_fullscreen(uint32_t id, bool enabled) {
    x_window* w = find(id);
    if (!w) return no_window();
    w->fullscreen = enabled;
    /* _NET_WM_STATE: 1 = hinzufügen, 0 = entfernen; 1 = Quelle normale Anwendung */
    wm_message(w, "_NET_WM_STATE", enabled ? 1 : 0, (long)XInternAtom(X.dpy, "_NET_WM_STATE_FULLSCREEN", False), 0);
    return nhal_status_ok();
}

/* ── Fensterzustand ─────────────────────────────────────────────────────── */

static Atom atom(const char* name) { return XInternAtom(X.dpy, name, False); }

/* Vor dem Mappen: Wünsche als Eigenschaften, die der Fenstermanager beim Mappen liest. */
static void prepare_state(x_window* w, nhal_window_state s) {
    XWMHints* hints = XGetWMHints(X.dpy, w->xid);
    XWMHints fresh;
    memset(&fresh, 0, sizeof fresh);
    XWMHints* h = hints ? hints : &fresh;
    h->flags |= StateHint;
    h->initial_state = s == NHAL_WINDOW_STATE_MINIMIZED ? IconicState : NormalState;
    XSetWMHints(X.dpy, w->xid, h);
    if (hints) XFree(hints);
    if (s == NHAL_WINDOW_STATE_MAXIMIZED) {
        const Atom max[2] = { atom("_NET_WM_STATE_MAXIMIZED_VERT"), atom("_NET_WM_STATE_MAXIMIZED_HORZ") };
        XChangeProperty(X.dpy, w->xid, atom("_NET_WM_STATE"), XA_ATOM, 32, PropModeReplace, (const unsigned char*)max, 2);
    } else {
        XDeleteProperty(X.dpy, w->xid, atom("_NET_WM_STATE"));
    }
}

static bool iconic(const x_window* w) {
    Atom type = None;
    int format = 0;
    unsigned long n = 0, rest = 0;
    unsigned char* data = NULL;
    const Atom wm_state = atom("WM_STATE");
    bool r = false;
    if (XGetWindowProperty(X.dpy, w->xid, wm_state, 0, 2, False, wm_state, &type, &format, &n, &rest, &data) == Success &&
        data && format == 32 && n >= 1)
        r = ((const long*)(const void*)data)[0] == IconicState;
    if (data) XFree(data);
    return r;
}

static bool maximized(const x_window* w) {
    Atom type = None;
    int format = 0;
    unsigned long n = 0, rest = 0;
    unsigned char* data = NULL;
    bool vert = false, horz = false;
    if (XGetWindowProperty(X.dpy, w->xid, atom("_NET_WM_STATE"), 0, 64, False, XA_ATOM, &type, &format, &n, &rest, &data) ==
            Success && data && format == 32) {
        const Atom v = atom("_NET_WM_STATE_MAXIMIZED_VERT"), hz = atom("_NET_WM_STATE_MAXIMIZED_HORZ");
        for (unsigned long i = 0; i < n; ++i) {
            const Atom a = (Atom)((const long*)(const void*)data)[i];
            vert = vert || a == v;
            horz = horz || a == hz;
        }
    }
    if (data) XFree(data);
    return vert && horz;
}

static nhal_status win_set_state(uint32_t id, nhal_window_state s) {
    x_window* w = find(id);
    if (!w) return no_window();
    if (s != NHAL_WINDOW_STATE_NORMAL && s != NHAL_WINDOW_STATE_MAXIMIZED && s != NHAL_WINDOW_STATE_MINIMIZED)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Zustand");
    if (s == NHAL_WINDOW_STATE_MAXIMIZED && !w->resizable)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Maximieren braucht NHAL_WINDOW_RESIZABLE");
    if (w->fullscreen) win_fullscreen(id, false);
    if (!w->shown) { /* versteckt: mit show(true) */
        w->has_pending = true;
        w->pending = s;
        return nhal_status_ok();
    }
    w->has_pending = false;
    if (s == NHAL_WINDOW_STATE_MINIMIZED) {
        XIconifyWindow(X.dpy, w->xid, DefaultScreen(X.dpy));
        XFlush(X.dpy);
        return nhal_status_ok();
    }
    if (iconic(w)) { /* zurückholen */
        XMapWindow(X.dpy, w->xid);
        if (!w->no_activate) wm_message(w, "_NET_ACTIVE_WINDOW", 1, CurrentTime, 0);
    }
    /* _NET_WM_STATE: 1 = hinzufügen, 0 = entfernen; zwei Eigenschaften in einer Nachricht */
    XEvent e;
    memset(&e, 0, sizeof e);
    e.xclient.type = ClientMessage;
    e.xclient.window = w->xid;
    e.xclient.message_type = atom("_NET_WM_STATE");
    e.xclient.format = 32;
    e.xclient.data.l[0] = s == NHAL_WINDOW_STATE_MAXIMIZED ? 1 : 0;
    e.xclient.data.l[1] = (long)atom("_NET_WM_STATE_MAXIMIZED_VERT");
    e.xclient.data.l[2] = (long)atom("_NET_WM_STATE_MAXIMIZED_HORZ");
    e.xclient.data.l[3] = 1; /* Quelle: normale Anwendung */
    XSendEvent(X.dpy, DefaultRootWindow(X.dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    XFlush(X.dpy);
    return nhal_status_ok();
}

static nhal_window_state win_state(uint32_t id) {
    const x_window* w = find(id);
    if (!w) return NHAL_WINDOW_STATE_NORMAL;
    if (w->has_pending) return w->pending;
    if (iconic(w)) return NHAL_WINDOW_STATE_MINIMIZED;
    if (!w->fullscreen && maximized(w)) return NHAL_WINDOW_STATE_MAXIMIZED;
    return NHAL_WINDOW_STATE_NORMAL;
}

/* ── Tastennamen ────────────────────────────────────────────────────────── */

static uint32_t x_layout_char(nhal_key key) {
    const unsigned code = nhal_linux_evdev_from_key(key);
    if (!code || code + 8u > 255u || ensure_display().code) return 0;
    XkbStateRec st;
    memset(&st, 0, sizeof st);
    XkbGetState(X.dpy, XkbUseCoreKbd, &st);
    const KeySym sym = XkbKeycodeToKeysym(X.dpy, (KeyCode)(code + 8u), st.group, 0);
    return sym == NoSymbol ? 0u : nhal_linux_keysym_char((uint32_t)sym);
}

static nhal_status win_key_name(nhal_key key, char* out, size_t capacity, size_t* out_len) {
    return nhal_key_name_common(key, x_layout_char, out, capacity, out_len);
}

static nhal_status win_raise(uint32_t id) {
    x_window* w = find(id);
    if (!w) return no_window();
    XMapRaised(X.dpy, w->xid);
    if (!w->no_activate) wm_message(w, "_NET_ACTIVE_WINDOW", 1, CurrentTime, 0);
    XFlush(X.dpy);
    return nhal_status_ok();
}

/* XIM: Lage für die Vorschau bzw. Kandidaten (unter dem Cursor). */
static void apply_text_rect(x_window* w) {
    if (!w->xic || !w->has_text_rect) return;
    XPoint p;
    p.x = (short)w->text_x;
    p.y = (short)(w->text_y + (int32_t)w->text_h);
    XVaNestedList l = XVaCreateNestedList(0, XNSpotLocation, &p, (char*)NULL);
    if (!l) return;
    XSetICValues(w->xic, XNPreeditAttributes, l, (char*)NULL);
    XFree(l);
    XFlush(X.dpy);
}

static nhal_status win_text_rect(uint32_t id, int32_t x, int32_t y, uint32_t cw, uint32_t ch) {
    (void)cw;
    x_window* w = find(id);
    if (!w) return no_window();
    w->has_text_rect = true;
    w->text_x = x;
    w->text_y = y;
    w->text_h = ch;
    apply_text_rect(w);
    return nhal_status_ok();
}

static nhal_status win_set_position(uint32_t id, int32_t x, int32_t y) {
    x_window* w = find(id);
    if (!w) return no_window();
    if ((x == NHAL_WINDOW_CENTERED) != (y == NHAL_WINDOW_CENTERED))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "NHAL_WINDOW_CENTERED nur für beide Werte");
    if (x == NHAL_WINDOW_CENTERED) {
        const int screen = DefaultScreen(X.dpy);
        x = (DisplayWidth(X.dpy, screen) - (int)w->width) / 2;
        y = (DisplayHeight(X.dpy, screen) - (int)w->height) / 2;
    }
    XMoveWindow(X.dpy, w->xid, x, y);
    XFlush(X.dpy);
    return nhal_status_ok();
}

static nhal_status win_push(const nhal_input_event* ev) {
    nhal_status s = nhal_evq_check_synthetic(ev);
    if (s.code) return s;
    nhal_input_event e = *ev;
    e.synthetic = true;
    if (e.time == 0.0) e.time = now_seconds();
    if (!nhal_evq_push(&X.q, &e)) return nhal_status_error(NHAL_ERR_BUSY, "Warteschlange voll oder String zu lang");
    return nhal_status_ok();
}

static nhal_status win_inject_key(uint32_t id, nhal_key key, bool down, uint32_t mods) {
    x_window* w = find(id);
    if (!w) return no_window();
    if (key <= NHAL_KEY_UNKNOWN || key >= NHAL_KEY_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Taste");
    const unsigned code = nhal_linux_evdev_from_key(key);
    if (!code) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Taste hat unter X11 keinen evdev-Code");
    XKeyEvent k;
    memset(&k, 0, sizeof k);
    k.type = down ? KeyPress : KeyRelease;
    k.display = X.dpy;
    k.window = w->xid;
    k.root = DefaultRootWindow(X.dpy);
    k.time = CurrentTime;
    k.same_screen = True;
    k.keycode = code + 8u;
    k.state = ((mods & NHAL_MOD_SHIFT) ? ShiftMask : 0u) | ((mods & NHAL_MOD_CTRL) ? ControlMask : 0u) |
              ((mods & NHAL_MOD_ALT) ? Mod1Mask : 0u) | ((mods & NHAL_MOD_SUPER) ? Mod4Mask : 0u) |
              ((mods & NHAL_MOD_CAPS_LOCK) ? LockMask : 0u);
    if (!XSendEvent(X.dpy, w->xid, True, down ? KeyPressMask : KeyReleaseMask, (XEvent*)&k))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "XSendEvent fehlgeschlagen");
    XSync(X.dpy, False); /* Ereignis ist jetzt beim Client: sofort übersetzen, mit dem aktuellen text_input */
    win_poll();
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    memset(&X, 0, sizeof X);
    X.alloc = allocator;
    return nhal_evq_init(&X.q, allocator); /* der X-Server wird erst beim ersten Fenster geöffnet */
}

static void feature_shutdown(void) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (X.win[i].id) win_destroy(X.win[i].id);
    }
    clip_free();
    if (X.dpy) {
        if (X.clip_win) XDestroyWindow(X.dpy, X.clip_win);
        if (X.blank) XFreeCursor(X.dpy, X.blank);
        for (unsigned c = 0; c < NHAL_CURSOR_COUNT; ++c) {
            if (X.shapes[c]) XFreeCursor(X.dpy, X.shapes[c]);
        }
        if (X.xim) XCloseIM(X.xim);
        XCloseDisplay(X.dpy);
    }
    nhal_evq_free(&X.q);
    memset(&X, 0, sizeof X);
}

const nhal_window_basic_v1 nhal_linux_x11_window = {
    sizeof(nhal_window_basic_v1),
    win_create, win_destroy, win_show, win_set_title, win_set_size, win_size, win_native, win_focused,
    win_poll, win_wait, win_next, win_dropped,
    win_text_input, win_cursor,
    win_push, win_inject_key,
    nhal_window_run_loop,
    win_relative_mouse, win_fullscreen, win_is_fullscreen, win_raise, win_set_position, win_text_rect,
    win_set_cursor, win_set_clipboard, win_clipboard,
    win_set_state, win_state,
    win_key_name,
};

nhal_status nhal_linux_x11_init(const nhal_allocator* allocator) { return feature_init(allocator); }
void nhal_linux_x11_shutdown(void) { feature_shutdown(); }
