/*
 * window.basic – macOS (Cocoa, Objective-C mit ARC).
 *
 * Jedes Fenster hat eine eigene NSView (NHALView), die Tastatur, Maus, Rad,
 * Stift, Text (NSTextInputClient, also auch IME) und Drops in
 * nhal_input_event übersetzt. Alles läuft im Hauptthread.
 *
 * Tasten: keyCode von NSEvent ist die Lage auf der Tastatur (wie nhal_key),
 * unabhängig von der Belegung. Text kommt über interpretKeyEvents.
 *
 * Eigenheit von AppKit: Bei gedrückter Cmd-Taste stellt NSApp KeyUp nicht
 * zu. poll_events reicht diese Ereignisse deshalb selbst ans Fenster.
 */
#include "nhal/features/window/basic.h"
#include "common/window/key_name.h"
#include "common/window/queue.h"
#include "common/window/run.h"
#include "nhal/nhal_backend.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h> /* UCKeyTranslate, TIS (Tastaturlayout) */
#import <Foundation/Foundation.h>
#include <string.h>

#define MAX_WINDOWS 16u

typedef struct mac_window {
    uint32_t id;
    __strong NSWindow* window;
    __strong NSView* view;
    __strong id delegate;
    bool text_input;
    bool high_dpi;
    bool cursor_hidden;
    uint32_t buttons;
    bool relative;      /* Zeiger gefangen (gewünscht) */
    bool locked;        /* gerade wirklich gefangen (nur mit Fokus) */
    float lock_x, lock_y; /* gemeldete Position, solange gefangen */
    bool no_activate;     /* NHAL_WINDOW_NO_ACTIVATE */
    bool fullscreen;      /* randlos über den ganzen Bildschirm */
    NSRect before_fs;     /* Rahmen vor dem Vollbild */
    NSWindowStyleMask style_before_fs;
    bool has_text_rect;   /* set_text_input_rect gerufen */
    NSRect text_rect;     /* Punkte im (gespiegelten) View, Ursprung oben links */
    nhal_window_cursor cursor; /* set_cursor; gilt über die Cursor-Rects des Views */
    bool resizable;            /* NHAL_WINDOW_RESIZABLE */
    bool has_pending;          /* set_state bei verstecktem Fenster: gilt mit show(true) */
    nhal_window_state pending;
} mac_window;

static mac_window g_win[MAX_WINDOWS];
static uint32_t g_next_id;
static nhal_evq g_q;
static bool g_eraser;
static __strong id g_app_delegate;

/* ── Tasten ────────────────────────────────────────────────────────────── */

/* macOS keyCode (kVK_*) → nhal_key */
static const uint8_t k_keymap[128] = {
    [0x00] = NHAL_KEY_A, [0x01] = NHAL_KEY_S, [0x02] = NHAL_KEY_D, [0x03] = NHAL_KEY_F, [0x04] = NHAL_KEY_H,
    [0x05] = NHAL_KEY_G, [0x06] = NHAL_KEY_Z, [0x07] = NHAL_KEY_X, [0x08] = NHAL_KEY_C, [0x09] = NHAL_KEY_V,
    [0x0A] = NHAL_KEY_INTL_BACKSLASH, [0x0B] = NHAL_KEY_B, [0x0C] = NHAL_KEY_Q, [0x0D] = NHAL_KEY_W,
    [0x0E] = NHAL_KEY_E, [0x0F] = NHAL_KEY_R, [0x10] = NHAL_KEY_Y, [0x11] = NHAL_KEY_T, [0x12] = NHAL_KEY_1,
    [0x13] = NHAL_KEY_2, [0x14] = NHAL_KEY_3, [0x15] = NHAL_KEY_4, [0x16] = NHAL_KEY_6, [0x17] = NHAL_KEY_5,
    [0x18] = NHAL_KEY_EQUAL, [0x19] = NHAL_KEY_9, [0x1A] = NHAL_KEY_7, [0x1B] = NHAL_KEY_MINUS, [0x1C] = NHAL_KEY_8,
    [0x1D] = NHAL_KEY_0, [0x1E] = NHAL_KEY_RIGHT_BRACKET, [0x1F] = NHAL_KEY_O, [0x20] = NHAL_KEY_U,
    [0x21] = NHAL_KEY_LEFT_BRACKET, [0x22] = NHAL_KEY_I, [0x23] = NHAL_KEY_P, [0x24] = NHAL_KEY_ENTER,
    [0x25] = NHAL_KEY_L, [0x26] = NHAL_KEY_J, [0x27] = NHAL_KEY_APOSTROPHE, [0x28] = NHAL_KEY_K,
    [0x29] = NHAL_KEY_SEMICOLON, [0x2A] = NHAL_KEY_BACKSLASH, [0x2B] = NHAL_KEY_COMMA, [0x2C] = NHAL_KEY_SLASH,
    [0x2D] = NHAL_KEY_N, [0x2E] = NHAL_KEY_M, [0x2F] = NHAL_KEY_PERIOD, [0x30] = NHAL_KEY_TAB,
    [0x31] = NHAL_KEY_SPACE, [0x32] = NHAL_KEY_GRAVE, [0x33] = NHAL_KEY_BACKSPACE, [0x35] = NHAL_KEY_ESCAPE,
    [0x36] = NHAL_KEY_RIGHT_SUPER, [0x37] = NHAL_KEY_LEFT_SUPER, [0x38] = NHAL_KEY_LEFT_SHIFT,
    [0x39] = NHAL_KEY_CAPS_LOCK, [0x3A] = NHAL_KEY_LEFT_ALT, [0x3B] = NHAL_KEY_LEFT_CTRL,
    [0x3C] = NHAL_KEY_RIGHT_SHIFT, [0x3D] = NHAL_KEY_RIGHT_ALT, [0x3E] = NHAL_KEY_RIGHT_CTRL,
    [0x40] = NHAL_KEY_F17, [0x41] = NHAL_KEY_KP_DECIMAL, [0x43] = NHAL_KEY_KP_MULTIPLY, [0x45] = NHAL_KEY_KP_ADD,
    [0x47] = NHAL_KEY_NUM_LOCK, /* "Clear" auf Mac-Tastaturen sitzt dort */
    [0x4B] = NHAL_KEY_KP_DIVIDE, [0x4C] = NHAL_KEY_KP_ENTER, [0x4E] = NHAL_KEY_KP_SUBTRACT, [0x4F] = NHAL_KEY_F18,
    [0x50] = NHAL_KEY_F19, [0x51] = NHAL_KEY_KP_EQUAL, [0x52] = NHAL_KEY_KP_0, [0x53] = NHAL_KEY_KP_1,
    [0x54] = NHAL_KEY_KP_2, [0x55] = NHAL_KEY_KP_3, [0x56] = NHAL_KEY_KP_4, [0x57] = NHAL_KEY_KP_5,
    [0x58] = NHAL_KEY_KP_6, [0x59] = NHAL_KEY_KP_7, [0x5A] = NHAL_KEY_F20, [0x5B] = NHAL_KEY_KP_8,
    [0x5C] = NHAL_KEY_KP_9, [0x60] = NHAL_KEY_F5, [0x61] = NHAL_KEY_F6, [0x62] = NHAL_KEY_F7, [0x63] = NHAL_KEY_F3,
    [0x64] = NHAL_KEY_F8, [0x65] = NHAL_KEY_F9, [0x67] = NHAL_KEY_F11, [0x69] = NHAL_KEY_F13, [0x6A] = NHAL_KEY_F16,
    [0x6B] = NHAL_KEY_F14, [0x6D] = NHAL_KEY_F10, [0x6E] = NHAL_KEY_MENU, [0x6F] = NHAL_KEY_F12,
    [0x71] = NHAL_KEY_F15, [0x72] = NHAL_KEY_INSERT, /* "Help" sitzt auf PC-Tastaturen als Einfg */
    [0x73] = NHAL_KEY_HOME, [0x74] = NHAL_KEY_PAGE_UP, [0x75] = NHAL_KEY_DELETE, [0x76] = NHAL_KEY_F4,
    [0x77] = NHAL_KEY_END, [0x78] = NHAL_KEY_F2, [0x79] = NHAL_KEY_PAGE_DOWN, [0x7A] = NHAL_KEY_F1,
    [0x7B] = NHAL_KEY_LEFT, [0x7C] = NHAL_KEY_RIGHT, [0x7D] = NHAL_KEY_DOWN, [0x7E] = NHAL_KEY_UP,
};

static int keycode_for(nhal_key key) {
    for (int i = 0; i < 128; ++i) {
        if (k_keymap[i] == key) return i;
    }
    return -1;
}

/* Gerätespezifische Bits von NSEvent.modifierFlags (links/rechts getrennt). */
enum { DEV_LCTRL = 0x0001, DEV_LSHIFT = 0x0002, DEV_RSHIFT = 0x0004, DEV_LCMD = 0x0008, DEV_RCMD = 0x0010,
       DEV_LALT = 0x0020, DEV_RALT = 0x0040, DEV_RCTRL = 0x2000 };

static uint32_t device_bit(nhal_key k) {
    switch (k) {
    case NHAL_KEY_LEFT_SHIFT: return DEV_LSHIFT;
    case NHAL_KEY_RIGHT_SHIFT: return DEV_RSHIFT;
    case NHAL_KEY_LEFT_CTRL: return DEV_LCTRL;
    case NHAL_KEY_RIGHT_CTRL: return DEV_RCTRL;
    case NHAL_KEY_LEFT_ALT: return DEV_LALT;
    case NHAL_KEY_RIGHT_ALT: return DEV_RALT;
    case NHAL_KEY_LEFT_SUPER: return DEV_LCMD;
    case NHAL_KEY_RIGHT_SUPER: return DEV_RCMD;
    default: return 0;
    }
}

static uint32_t mods_of(NSEventModifierFlags f) {
    uint32_t m = 0;
    if (f & NSEventModifierFlagShift) m |= NHAL_MOD_SHIFT;
    if (f & NSEventModifierFlagControl) m |= NHAL_MOD_CTRL;
    if (f & NSEventModifierFlagOption) m |= NHAL_MOD_ALT;
    if (f & NSEventModifierFlagCommand) m |= NHAL_MOD_SUPER;
    if (f & NSEventModifierFlagCapsLock) m |= NHAL_MOD_CAPS_LOCK;
    return m;
}

static NSEventModifierFlags flags_of(uint32_t m) {
    NSEventModifierFlags f = 0;
    if (m & NHAL_MOD_SHIFT) f |= NSEventModifierFlagShift | DEV_LSHIFT;
    if (m & NHAL_MOD_CTRL) f |= NSEventModifierFlagControl | DEV_LCTRL;
    if (m & NHAL_MOD_ALT) f |= NSEventModifierFlagOption | DEV_LALT;
    if (m & NHAL_MOD_SUPER) f |= NSEventModifierFlagCommand | DEV_LCMD;
    if (m & NHAL_MOD_CAPS_LOCK) f |= NSEventModifierFlagCapsLock;
    return f;
}

/* Zeichen für inject_key (US-Belegung; die echte Belegung kennt nur das System). */
static NSString* us_chars(nhal_key k, bool shift) {
    static const char* lower = "abcdefghijklmnopqrstuvwxyz";
    static const char* upper = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const char* digits = "0123456789";
    static const char* shifted = ")!@#$%^&*(";
    char c[2] = { 0, 0 };
    if (k >= NHAL_KEY_A && k <= NHAL_KEY_Z) c[0] = (shift ? upper : lower)[k - NHAL_KEY_A];
    else if (k >= NHAL_KEY_0 && k <= NHAL_KEY_9) c[0] = (shift ? shifted : digits)[k - NHAL_KEY_0];
    else if (k == NHAL_KEY_SPACE) c[0] = ' ';
    else if (k == NHAL_KEY_ENTER || k == NHAL_KEY_KP_ENTER) c[0] = '\r';
    else if (k == NHAL_KEY_TAB) c[0] = '\t';
    else if (k == NHAL_KEY_BACKSPACE) c[0] = 0x7f;
    else if (k == NHAL_KEY_ESCAPE) c[0] = 0x1b;
    return [NSString stringWithUTF8String:c];
}

/* ── Hilfen ────────────────────────────────────────────────────────────── */

/* Strong-Felder über ARC freigeben, Rest nullen (kein memset über ARC-Felder). */
static void reset(mac_window* w) {
    w->window = nil;
    w->view = nil;
    w->delegate = nil;
    w->id = 0;
    w->text_input = false;
    w->high_dpi = false;
    w->cursor_hidden = false;
    w->cursor = NHAL_CURSOR_ARROW;
    w->buttons = 0;
    w->resizable = false;
    w->has_pending = false;
}

static mac_window* find(uint32_t id) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (id && g_win[i].id == id) return &g_win[i];
    }
    return NULL;
}

/* Zeiger fangen bzw. freigeben: unsichtbar, von der Maus entkoppelt, in die
 * Fenstermitte gesetzt. Nur das Fenster mit Fokus fängt wirklich. */
static void lock_pointer(mac_window* w, bool on) {
    if (on == w->locked) return;
    if (on) {
        const NSRect r = [w->window convertRectToScreen:[w->view convertRect:w->view.bounds toView:nil]];
        const CGFloat main_h = NSScreen.screens.count ? NSScreen.screens[0].frame.size.height : 0;
        CGWarpMouseCursorPosition(CGPointMake(NSMidX(r), main_h - NSMidY(r)));
        CGAssociateMouseAndMouseCursorPosition(false);
        if (!w->cursor_hidden) [NSCursor hide];
        w->lock_x = (float)(w->view.bounds.size.width * 0.5);
        w->lock_y = (float)(w->view.bounds.size.height * 0.5);
    } else {
        CGAssociateMouseAndMouseCursorPosition(true);
        if (!w->cursor_hidden) [NSCursor unhide];
    }
    w->locked = on;
}

static nhal_input_event base_event(nhal_event_type t, uint32_t window, NSTimeInterval time) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = t;
    e.window = window;
    e.time = time;
    return e;
}

static void push(const nhal_input_event* e) { nhal_evq_push(&g_q, e); }

static void fill_size(const mac_window* w, nhal_window_size* s) {
    const NSRect r = w->view.bounds;
    const CGFloat scale = w->high_dpi ? w->window.backingScaleFactor : 1.0;
    s->width = (uint32_t)r.size.width;
    s->height = (uint32_t)r.size.height;
    s->pixel_width = (uint32_t)(r.size.width * scale + 0.5);
    s->pixel_height = (uint32_t)(r.size.height * scale + 0.5);
    s->scale = (float)scale;
}

static void push_resize(const mac_window* w) {
    nhal_input_event e = base_event(NHAL_EVENT_WINDOW_RESIZE, w->id, NSProcessInfo.processInfo.systemUptime);
    nhal_window_size s;
    fill_size(w, &s);
    e.resize.width = s.width;
    e.resize.height = s.height;
    e.resize.pixel_width = s.pixel_width;
    e.resize.pixel_height = s.pixel_height;
    e.resize.scale = s.scale;
    push(&e);
}

/* ── View ──────────────────────────────────────────────────────────────── */

/* ── Mauszeiger ────────────────────────────────────────────────────────── */

/* Schräge Pfeile gibt es öffentlich erst ab macOS 15; davor die Zeiger, die das
 * System selbst an Fensterecken zeigt (nicht öffentlich, daher über
 * respondsToSelector), sonst das Fadenkreuz. */
static NSCursor* diagonal_cursor(bool nesw) {
    if (@available(macOS 15.0, *)) {
        return [NSCursor frameResizeCursorFromPosition:nesw ? NSCursorFrameResizePositionTopRight
                                                            : NSCursorFrameResizePositionTopLeft
                                          inDirections:NSCursorFrameResizeDirectionsAll];
    }
    SEL sel = NSSelectorFromString(nesw ? @"_windowResizeNorthEastSouthWestCursor"
                                        : @"_windowResizeNorthWestSouthEastCursor");
    if ([NSCursor respondsToSelector:sel]) {
        NSCursor* (*get)(id, SEL) = (NSCursor * (*)(id, SEL))[NSCursor methodForSelector:sel];
        NSCursor* c = get([NSCursor class], sel);
        if (c) return c;
    }
    return NSCursor.crosshairCursor;
}

static NSCursor* ns_cursor(nhal_window_cursor c) {
    switch (c) {
    case NHAL_CURSOR_TEXT: return NSCursor.IBeamCursor;
    case NHAL_CURSOR_HAND: return NSCursor.pointingHandCursor;
    case NHAL_CURSOR_RESIZE_EW: return NSCursor.resizeLeftRightCursor;
    case NHAL_CURSOR_RESIZE_NS: return NSCursor.resizeUpDownCursor;
    case NHAL_CURSOR_RESIZE_NESW: return diagonal_cursor(true);
    case NHAL_CURSOR_RESIZE_NWSE: return diagonal_cursor(false);
    case NHAL_CURSOR_RESIZE_ALL: return NSCursor.openHandCursor;
    case NHAL_CURSOR_NOT_ALLOWED: return NSCursor.operationNotAllowedCursor;
    default: return NSCursor.arrowCursor;
    }
}

@interface NHALView : NSView <NSTextInputClient, NSDraggingDestination>
@property(nonatomic) uint32_t wid;
@property(nonatomic, strong) NSString* marked;
@end

@implementation NHALView

- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)e { (void)e; return YES; }
- (BOOL)isFlipped { return YES; } /* Ursprung oben links */

- (void)updateTrackingAreas {
    for (NSTrackingArea* a in self.trackingAreas) [self removeTrackingArea:a];
    [self addTrackingArea:[[NSTrackingArea alloc]
                              initWithRect:NSZeroRect
                                   options:NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways |
                                           NSTrackingInVisibleRect
                                     owner:self
                                  userInfo:nil]];
    [super updateTrackingAreas];
}

- (mac_window*)win { return find(self.wid); }

/* set_cursor: macOS setzt den Zeiger über die Cursor-Rects bei jeder Bewegung neu. */
- (void)resetCursorRects {
    mac_window* w = [self win];
    [self addCursorRect:self.bounds cursor:ns_cursor(w ? w->cursor : NHAL_CURSOR_ARROW)];
}

- (NSPoint)pos:(NSEvent*)ev { return [self convertPoint:ev.locationInWindow fromView:nil]; }

/* Tastatur */

- (void)keyEvent:(NSEvent*)ev down:(bool)down {
    nhal_input_event e = base_event(down ? NHAL_EVENT_KEY_DOWN : NHAL_EVENT_KEY_UP, self.wid, ev.timestamp);
    e.key.native = ev.keyCode;
    e.key.key = ev.keyCode < 128 ? (nhal_key)k_keymap[ev.keyCode] : NHAL_KEY_UNKNOWN;
    e.key.mods = mods_of(ev.modifierFlags);
    e.key.repeat = down && ev.isARepeat;
    push(&e);
}

- (void)keyDown:(NSEvent*)ev {
    [self keyEvent:ev down:true];
    mac_window* w = [self win];
    if (w && w->text_input) [self interpretKeyEvents:@[ ev ]];
}

- (void)keyUp:(NSEvent*)ev { [self keyEvent:ev down:false]; }

- (void)flagsChanged:(NSEvent*)ev {
    const nhal_key k = ev.keyCode < 128 ? (nhal_key)k_keymap[ev.keyCode] : NHAL_KEY_UNKNOWN;
    nhal_input_event e = base_event(NHAL_EVENT_KEY_DOWN, self.wid, ev.timestamp);
    e.key.key = k;
    e.key.native = ev.keyCode;
    e.key.mods = mods_of(ev.modifierFlags);
    if (k == NHAL_KEY_CAPS_LOCK) { /* meldet nur den Wechsel: als Druck und Loslassen */
        push(&e);
        e.type = NHAL_EVENT_KEY_UP;
        push(&e);
        return;
    }
    const uint32_t bit = device_bit(k);
    if (!bit) return;
    e.type = (ev.modifierFlags & bit) ? NHAL_EVENT_KEY_DOWN : NHAL_EVENT_KEY_UP;
    push(&e);
}

/* Maus */

static nhal_mouse_button button_of(NSEvent* ev) {
    switch (ev.type) {
    case NSEventTypeLeftMouseDown:
    case NSEventTypeLeftMouseUp:
    case NSEventTypeLeftMouseDragged: return NHAL_MOUSE_LEFT;
    case NSEventTypeRightMouseDown:
    case NSEventTypeRightMouseUp:
    case NSEventTypeRightMouseDragged: return NHAL_MOUSE_RIGHT;
    default: break;
    }
    switch (ev.buttonNumber) {
    case 2: return NHAL_MOUSE_MIDDLE;
    case 3: return NHAL_MOUSE_X1;
    case 4: return NHAL_MOUSE_X2;
    default: return NHAL_MOUSE_MIDDLE;
    }
}

- (void)pen:(NSEvent*)ev phase:(nhal_pointer_phase)phase contact:(bool)contact {
    if (ev.subtype != NSEventSubtypeTabletPoint) return;
    const NSPoint p = [self pos:ev];
    nhal_input_event e = base_event(NHAL_EVENT_PEN, self.wid, ev.timestamp);
    e.pen.id = ev.deviceID;
    e.pen.phase = phase;
    e.pen.x = (float)p.x;
    e.pen.y = (float)p.y;
    e.pen.pressure = ev.pressure;
    e.pen.tilt_x = (float)ev.tilt.x;
    e.pen.tilt_y = (float)ev.tilt.y;
    e.pen.eraser = g_eraser;
    e.pen.contact = contact;
    e.pen.buttons = (uint32_t)ev.buttonMask;
    push(&e);
}

- (void)mouse:(NSEvent*)ev down:(bool)down {
    mac_window* w = [self win];
    if (!w) return;
    const nhal_mouse_button b = button_of(ev);
    if (down) w->buttons |= 1u << b;
    else w->buttons &= ~(1u << b);
    const NSPoint p = [self pos:ev];
    nhal_input_event e = base_event(down ? NHAL_EVENT_MOUSE_DOWN : NHAL_EVENT_MOUSE_UP, self.wid, ev.timestamp);
    e.mouse.x = (float)p.x;
    e.mouse.y = (float)p.y;
    e.mouse.button = b;
    e.mouse.buttons = w->buttons;
    e.mouse.clicks = (uint32_t)ev.clickCount;
    e.mouse.mods = mods_of(ev.modifierFlags);
    push(&e);
    [self pen:ev phase:down ? NHAL_POINTER_DOWN : NHAL_POINTER_UP contact:down];
}

- (void)moved:(NSEvent*)ev {
    mac_window* w = [self win];
    if (!w) return;
    const NSPoint p = [self pos:ev];
    nhal_input_event e = base_event(NHAL_EVENT_MOUSE_MOVE, self.wid, ev.timestamp);
    e.mouse.x = w->locked ? w->lock_x : (float)p.x;
    e.mouse.y = w->locked ? w->lock_y : (float)p.y;
    e.mouse.dx = (float)ev.deltaX;
    e.mouse.dy = (float)ev.deltaY;
    e.mouse.buttons = w->buttons;
    e.mouse.mods = mods_of(ev.modifierFlags);
    push(&e);
    [self pen:ev phase:NHAL_POINTER_MOVE contact:w->buttons != 0];
}

- (void)mouseDown:(NSEvent*)ev { [self mouse:ev down:true]; }
- (void)mouseUp:(NSEvent*)ev { [self mouse:ev down:false]; }
- (void)rightMouseDown:(NSEvent*)ev { [self mouse:ev down:true]; }
- (void)rightMouseUp:(NSEvent*)ev { [self mouse:ev down:false]; }
- (void)otherMouseDown:(NSEvent*)ev { [self mouse:ev down:true]; }
- (void)otherMouseUp:(NSEvent*)ev { [self mouse:ev down:false]; }
- (void)mouseMoved:(NSEvent*)ev { [self moved:ev]; }
- (void)mouseDragged:(NSEvent*)ev { [self moved:ev]; }
- (void)rightMouseDragged:(NSEvent*)ev { [self moved:ev]; }
- (void)otherMouseDragged:(NSEvent*)ev { [self moved:ev]; }

- (void)tabletProximity:(NSEvent*)ev {
    g_eraser = ev.pointingDeviceType == NSPointingDeviceTypeEraser;
}

- (void)scrollWheel:(NSEvent*)ev {
    const NSPoint p = [self pos:ev];
    nhal_input_event e = base_event(NHAL_EVENT_MOUSE_WHEEL, self.wid, ev.timestamp);
    e.wheel.dx = (float)ev.scrollingDeltaX;
    e.wheel.dy = (float)ev.scrollingDeltaY;
    e.wheel.precise = ev.hasPreciseScrollingDeltas;
    e.wheel.mods = mods_of(ev.modifierFlags);
    e.wheel.x = (float)p.x;
    e.wheel.y = (float)p.y;
    if (e.wheel.dx != 0.0f || e.wheel.dy != 0.0f) push(&e);
}

- (void)crossing:(NSEvent*)ev type:(nhal_event_type)t {
    const NSPoint p = [self pos:ev];
    nhal_input_event e = base_event(t, self.wid, ev.timestamp);
    e.mouse.x = (float)p.x;
    e.mouse.y = (float)p.y;
    push(&e);
}

- (void)mouseEntered:(NSEvent*)ev { [self crossing:ev type:NHAL_EVENT_MOUSE_ENTER]; }
- (void)mouseExited:(NSEvent*)ev { [self crossing:ev type:NHAL_EVENT_MOUSE_LEAVE]; }

/* Text (NSTextInputClient) */

static NSString* plain(id s) { return [s isKindOfClass:[NSAttributedString class]] ? [s string] : s; }

- (void)insertText:(id)string replacementRange:(NSRange)range {
    (void)range;
    self.marked = nil;
    const char* utf8 = plain(string).UTF8String;
    if (!utf8 || !utf8[0]) return;
    nhal_input_event e = base_event(NHAL_EVENT_TEXT_INPUT, self.wid, NSProcessInfo.processInfo.systemUptime);
    e.text.cursor = -1;
    nhal_evq_push_text(&g_q, e, utf8);
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)sel replacementRange:(NSRange)range {
    (void)range;
    NSString* s = plain(string);
    self.marked = s.length ? s : nil;
    nhal_input_event e = base_event(NHAL_EVENT_TEXT_EDITING, self.wid, NSProcessInfo.processInfo.systemUptime);
    const NSUInteger loc = sel.location <= s.length ? sel.location : s.length;
    const NSUInteger len = loc + sel.length <= s.length ? sel.length : s.length - loc;
    e.text.cursor = (int32_t)[[s substringToIndex:loc] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    e.text.selection_length =
        (int32_t)[[s substringWithRange:NSMakeRange(loc, len)] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    e.text.text = s.UTF8String ? s.UTF8String : "";
    push(&e);
}

- (void)unmarkText { self.marked = nil; }
- (BOOL)hasMarkedText { return self.marked != nil; }
- (NSRange)markedRange { return self.marked ? NSMakeRange(0, self.marked.length) : NSMakeRange(NSNotFound, 0); }
- (NSRange)selectedRange { return NSMakeRange(NSNotFound, 0); }
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r;
    (void)a;
    return nil;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return NSNotFound; }
/* Dorthin legt macOS das Kandidatenfenster: set_text_input_rect, sonst die linke obere Ecke. */
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r;
    (void)a;
    const mac_window* w = find(self.wid);
    const NSRect local = w && w->has_text_rect ? w->text_rect : NSMakeRect(0, 0, 0, 0);
    const NSRect inWindow = [self convertRect:local toView:nil];
    return [self.window convertRectToScreen:inWindow];
}
- (void)doCommandBySelector:(SEL)sel { (void)sel; } /* kein Piepton bei Pfeilen, Enter, … */

/* Drops */

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info { (void)info; return NSDragOperationCopy; }

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSArray<NSURL*>* urls = [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                                    options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
    const NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
    uint32_t index = 0;
    for (NSURL* url in urls) {
        nhal_input_event e = base_event(NHAL_EVENT_FILE_DROP, self.wid, NSProcessInfo.processInfo.systemUptime);
        e.drop.path = url.fileSystemRepresentation;
        e.drop.x = (float)p.x;
        e.drop.y = (float)p.y;
        e.drop.index = index++;
        e.drop.count = (uint32_t)urls.count;
        push(&e);
    }
    return urls.count > 0;
}

@end

/* ── Fenster- und App-Delegate ─────────────────────────────────────────── */

/* Randlose Fenster (NHAL_WINDOW_BORDERLESS, Vollbild) brauchen das, um Tastatur-Fokus zu bekommen. */
@interface NHALWindow : NSWindow
@end

@implementation NHALWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

/* Dock und Menüleiste ausblenden, solange ein Vollbild-Fenster den Fokus hat. */
static void fullscreen_chrome(bool hide) {
    const NSApplicationPresentationOptions o = NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar;
    @try {
        NSApp.presentationOptions = hide ? (NSApp.presentationOptions | o) : (NSApp.presentationOptions & ~o);
    } @catch (NSException* e) {
        (void)e; /* ungültige Kombination mit Optionen der App: dann eben sichtbar */
    }
}

@interface NHALWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic) uint32_t wid;
@end

@implementation NHALWindowDelegate
- (void)simple:(nhal_event_type)t {
    nhal_input_event e = base_event(t, self.wid, NSProcessInfo.processInfo.systemUptime);
    push(&e);
}
- (BOOL)windowShouldClose:(NSWindow*)w {
    (void)w;
    [self simple:NHAL_EVENT_WINDOW_CLOSE];
    return NO; /* die App entscheidet */
}
- (void)windowDidResize:(NSNotification*)n {
    (void)n;
    mac_window* w = find(self.wid);
    if (w) push_resize(w);
}
- (void)windowDidChangeBackingProperties:(NSNotification*)n { [self windowDidResize:n]; }
- (void)windowDidBecomeKey:(NSNotification*)n {
    (void)n;
    mac_window* w = find(self.wid);
    if (w && w->relative) lock_pointer(w, true);
    if (w && w->fullscreen) fullscreen_chrome(true);
    [self simple:NHAL_EVENT_WINDOW_FOCUS];
}
- (void)windowDidResignKey:(NSNotification*)n {
    (void)n;
    mac_window* w = find(self.wid);
    if (w && w->locked) lock_pointer(w, false);
    if (w && w->fullscreen) fullscreen_chrome(false);
    [self simple:NHAL_EVENT_WINDOW_BLUR];
}
@end

@interface NHALAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation NHALAppDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
    (void)app;
    nhal_input_event e = base_event(NHAL_EVENT_QUIT, 0, NSProcessInfo.processInfo.systemUptime);
    push(&e);
    return NSTerminateCancel; /* die App entscheidet */
}
@end

static void activate_app(void) {
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
    }
}

/* background: nur Fenster mit NHAL_WINDOW_NO_ACTIVATE – dann ohne Dock-Symbol (Accessory).
 * Ein normales Fenster macht die App wieder regulär. */
static void ensure_app(bool background) {
    [NSApplication sharedApplication];
    const NSApplicationActivationPolicy want =
        background ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular;
    if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited ||
        (!background && NSApp.activationPolicy == NSApplicationActivationPolicyAccessory))
        [NSApp setActivationPolicy:want];
    if (!NSApp.mainMenu) {
        NSMenu* bar = [NSMenu new];
        NSMenuItem* appItem = [NSMenuItem new];
        [bar addItem:appItem];
        NSMenu* appMenu = [NSMenu new];
        NSString* name = NSProcessInfo.processInfo.processName;
        [appMenu addItemWithTitle:[@"Beenden: " stringByAppendingString:name]
                           action:@selector(terminate:)
                    keyEquivalent:@"q"];
        appItem.submenu = appMenu;
        NSApp.mainMenu = bar;
    }
    if (!NSApp.delegate) {
        g_app_delegate = [NHALAppDelegate new];
        NSApp.delegate = g_app_delegate;
    }
    if (!NSRunningApplication.currentApplication.finishedLaunching) [NSApp finishLaunching];
}

/* ── Funktionen ────────────────────────────────────────────────────────── */

static nhal_status not_main(void) {
    return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "window.basic auf macOS nur im Hauptthread");
}

static nhal_status no_window(void) { return nhal_status_error(NHAL_ERR_NOT_FOUND, "Unbekanntes Fenster"); }

/* Nach vorn; mit NHAL_WINDOW_NO_ACTIVATE ohne der aktiven App den Fokus zu nehmen. */
static void bring_front(mac_window* w) {
    if (w->no_activate) {
        [w->window orderFrontRegardless];
    } else {
        [w->window makeKeyAndOrderFront:nil];
        activate_app();
    }
}

static nhal_status win_create(const nhal_window_desc* d, uint32_t* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_id ist NULL");
    *out = 0;
    if (!NSThread.isMainThread) return not_main();
    mac_window* w = NULL;
    for (uint32_t i = 0; i < MAX_WINDOWS && !w; ++i) {
        if (!g_win[i].id) w = &g_win[i];
    }
    if (!w) return nhal_status_error(NHAL_ERR_BUSY, "Zu viele Fenster (höchstens 16)");
    @autoreleasepool {
        const uint32_t flags = d ? d->flags : 0;
        ensure_app((flags & NHAL_WINDOW_NO_ACTIVATE) != 0);
        const CGFloat width = d && d->width ? d->width : 1280;
        const CGFloat height = d && d->height ? d->height : 720;
        NSWindowStyleMask style = NSWindowStyleMaskBorderless;
        if (!(flags & NHAL_WINDOW_BORDERLESS)) {
            style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
            if (flags & NHAL_WINDOW_RESIZABLE) style |= NSWindowStyleMaskResizable;
        }
        NSWindow* window = [[NHALWindow alloc] initWithContentRect:NSMakeRect(0, 0, width, height)
                                                       styleMask:style
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        if (!window) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "NSWindow ließ sich nicht anlegen");
        window.releasedWhenClosed = NO;
        /* Keine Fensterwiederherstellung des Systems: NHAL kennt keinen Zustand zum Wiederherstellen, und
         * nach einem Absturz würde macOS sonst beim nächsten Start fragen, ob Fenster wieder geöffnet
         * werden sollen – bei versteckten Fenstern und NO_ACTIVATE ein unsichtbarer Dialog, der hängt. */
        window.restorable = NO;
        window.acceptsMouseMovedEvents = YES;
        window.title = [NSString stringWithUTF8String:d && d->title ? d->title : ""];
        NHALView* view = [[NHALView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
        view.wid = ++g_next_id;
        if (!g_next_id) view.wid = g_next_id = 1;
        window.contentView = view;
        [view registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
        NHALWindowDelegate* delegate = [NHALWindowDelegate new];
        delegate.wid = view.wid;
        window.delegate = delegate;
        [window makeFirstResponder:view];
        [window center];

        w->id = view.wid;
        w->window = window;
        w->view = view;
        w->delegate = delegate;
        w->text_input = true;
        w->high_dpi = (flags & NHAL_WINDOW_HIGH_DPI) != 0;
        w->buttons = 0;
        w->cursor_hidden = false;
        w->no_activate = (flags & NHAL_WINDOW_NO_ACTIVATE) != 0;
        w->fullscreen = false;
        w->resizable = (flags & NHAL_WINDOW_RESIZABLE) != 0;
        w->has_pending = false;
        if (!(flags & NHAL_WINDOW_HIDDEN)) bring_front(w);
    }
    *out = w->id;
    return nhal_status_ok();
}

static void win_destroy(uint32_t id) {
    mac_window* w = find(id);
    if (!w || !NSThread.isMainThread) return;
    @autoreleasepool {
        if (w->locked) lock_pointer(w, false);
        if (w->cursor_hidden) [NSCursor unhide];
        if (w->fullscreen && w->window.isKeyWindow) fullscreen_chrome(false);
        [w->window orderOut:nil];
        w->window.delegate = nil;
        [w->window close];
        w->delegate = nil;
        w->view = nil;
        w->window = nil;
    }
    reset(w);
}

static void apply_state(mac_window* w, nhal_window_state s);

static nhal_status win_show(uint32_t id, bool visible) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        if (visible) {
            bring_front(w);
            if (w->has_pending) {
                w->has_pending = false;
                apply_state(w, w->pending);
            }
        } else {
            [w->window orderOut:nil];
        }
        return nhal_status_ok();
    }
}

static nhal_status win_set_title(uint32_t id, const char* title) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        w->window.title = [NSString stringWithUTF8String:title ? title : ""];
        return nhal_status_ok();
    }
}

static nhal_status win_set_size(uint32_t id, uint32_t width, uint32_t height) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        if (!width || !height) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Größe 0");
        [w->window setContentSize:NSMakeSize(width, height)];
        return nhal_status_ok();
    }
}

static nhal_status win_size(uint32_t id, nhal_window_size* out) {
    @autoreleasepool {
        if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        fill_size(w, out);
        return nhal_status_ok();
    }
}

static nhal_status win_native(uint32_t id, nhal_window_native* out) {
    @autoreleasepool {
        if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
        mac_window* w = find(id);
        if (!w) return no_window();
        out->kind = NHAL_WINDOW_NATIVE_NSVIEW;
        out->handle = (__bridge void*)w->view;
        return nhal_status_ok();
    }
}

static bool win_focused(uint32_t id) {
    @autoreleasepool {
        mac_window* w = find(id);
        return w && w->window.isKeyWindow;
    }
}

static void dispatch(NSEvent* ev) {
    /* AppKit stellt KeyUp mit Cmd nicht zu – selbst ans Fenster geben. */
    if (ev.type == NSEventTypeKeyUp && (ev.modifierFlags & NSEventModifierFlagCommand) && ev.window) {
        [ev.window sendEvent:ev];
        return;
    }
    [NSApp sendEvent:ev];
}

static void win_poll(void) {
    if (!NSThread.isMainThread || !NSApp) return;
    @autoreleasepool {
        NSEvent* ev;
        while ((ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast]
                                           inMode:NSDefaultRunLoopMode dequeue:YES])) {
            dispatch(ev);
        }
        [NSApp updateWindows];
    }
}

static bool win_wait(uint32_t timeout_ms) {
    if (!NSThread.isMainThread || !NSApp) return false;
    const uint32_t before = g_q.count;
    @autoreleasepool {
        NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                         untilDate:[NSDate dateWithTimeIntervalSinceNow:timeout_ms / 1000.0]
                                            inMode:NSDefaultRunLoopMode
                                           dequeue:YES];
        if (ev) dispatch(ev);
    }
    win_poll();
    return g_q.count > before;
}

static bool win_next(nhal_input_event* out) { return nhal_evq_pop(&g_q, out); }
static uint64_t win_dropped(void) { return g_q.dropped; }

static nhal_status win_text_input(uint32_t id, bool enabled) {
    @autoreleasepool {
        mac_window* w = find(id);
        if (!w) return no_window();
        w->text_input = enabled;
        if (!enabled) [((NHALView*)w->view) unmarkText];
        return nhal_status_ok();
    }
}

static nhal_status win_cursor(uint32_t id, bool visible) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        if (!w->locked) { /* gefangen ist er ohnehin versteckt */
            if (visible && w->cursor_hidden) [NSCursor unhide];
            if (!visible && !w->cursor_hidden) [NSCursor hide];
        }
        w->cursor_hidden = !visible;
        return nhal_status_ok();
    }
}

static nhal_status win_set_cursor(uint32_t id, nhal_window_cursor cursor) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        if ((unsigned)cursor >= NHAL_CURSOR_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannte Zeigerform");
        mac_window* w = find(id);
        if (!w) return no_window();
        if (w->cursor == cursor) return nhal_status_ok();
        w->cursor = cursor;
        [w->window invalidateCursorRectsForView:w->view];
        /* Steht der Zeiger schon über dem Fenster, sofort umstellen (die Rects greifen erst bei der nächsten Bewegung). */
        const NSPoint p = [w->view convertPoint:w->window.mouseLocationOutsideOfEventStream fromView:nil];
        if (w->window.isKeyWindow && NSPointInRect(p, w->view.bounds)) [ns_cursor(cursor) set];
        return nhal_status_ok();
    }
}

static nhal_status win_set_clipboard(const char* utf8) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        NSPasteboard* pb = NSPasteboard.generalPasteboard;
        [pb clearContents];
        if (!utf8 || !*utf8) return nhal_status_ok();
        NSString* text = [NSString stringWithUTF8String:utf8];
        if (!text) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Text ist kein gültiges UTF-8");
        if (![pb setString:text forType:NSPasteboardTypeString])
            return nhal_status_error(NHAL_ERR_IO, "Zwischenablage nimmt den Text nicht an");
        return nhal_status_ok();
    }
}

static nhal_status win_clipboard(char* out, size_t capacity, size_t* out_len) {
    @autoreleasepool {
        if (!out_len) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_len ist NULL");
        *out_len = 0;
        if (out && capacity) out[0] = '\0';
        if (!NSThread.isMainThread) return not_main();
        NSString* text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
        const char* u = text ? text.UTF8String : NULL;
        if (!u) return nhal_status_ok();
        const size_t n = strlen(u);
        *out_len = n;
        if (out && capacity) {
            const size_t k = n < capacity - 1 ? n : capacity - 1;
            memcpy(out, u, k);
            out[k] = '\0';
        }
        return nhal_status_ok();
    }
}

static nhal_status win_relative_mouse(uint32_t id, bool enabled) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        w->relative = enabled;
        if (!enabled || w->window.isKeyWindow) lock_pointer(w, enabled);
        return nhal_status_ok();
    }
}

static bool win_is_fullscreen(uint32_t id) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return false;
        mac_window* w = find(id);
        return w && w->fullscreen;
    }
}

/* Randlos über den ganzen Bildschirm, sofort und ohne eigenen Space (der grüne Knopf
 * nutzt Spaces: animiert, verzögert, eigener Desktop). Dock und Menüleiste blendet
 * NHAL aus, solange das Fenster den Fokus hat. RESIZE folgt. */
static nhal_status win_fullscreen(uint32_t id, bool enabled) {
    if (!NSThread.isMainThread) return not_main();
    mac_window* w = find(id);
    if (!w) return no_window();
    if (enabled == w->fullscreen) return nhal_status_ok();
    @autoreleasepool {
        NSWindow* win = w->window;
        if (win.styleMask & NSWindowStyleMaskFullScreen) [win toggleFullScreen:nil]; /* Spaces-Vollbild des Nutzers */
        if (enabled) {
            NSScreen* screen = win.screen ? win.screen : NSScreen.mainScreen;
            if (!screen) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Bildschirm");
            w->before_fs = win.frame;
            w->style_before_fs = win.styleMask;
            w->fullscreen = true;
            win.styleMask = NSWindowStyleMaskBorderless;
            [win setFrame:screen.frame display:YES];
            if (win.isKeyWindow) fullscreen_chrome(true);
        } else {
            w->fullscreen = false;
            if (win.isKeyWindow) fullscreen_chrome(false);
            win.styleMask = w->style_before_fs;
            [win setFrame:w->before_fs display:YES];
        }
        [win makeFirstResponder:w->view];
    }
    return nhal_status_ok();
}

static nhal_status win_raise(uint32_t id) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        if (w->window.isMiniaturized) [w->window deminiaturize:nil];
        bring_front(w);
        return nhal_status_ok();
    }
}

static nhal_status win_text_rect(uint32_t id, int32_t x, int32_t y, uint32_t w_, uint32_t h) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        w->has_text_rect = true;
        w->text_rect = NSMakeRect(x, y, w_, h); /* View ist gespiegelt: y wächst nach unten */
        [w->view.inputContext invalidateCharacterCoordinates];
        return nhal_status_ok();
    }
}

static nhal_status win_set_position(uint32_t id, int32_t x, int32_t y) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return not_main();
        mac_window* w = find(id);
        if (!w) return no_window();
        if ((x == NHAL_WINDOW_CENTERED) != (y == NHAL_WINDOW_CENTERED))
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "NHAL_WINDOW_CENTERED nur für beide Werte");
        const NSRect f = w->window.frame;
        if (x == NHAL_WINDOW_CENTERED) {
            NSScreen* screen = w->window.screen ? w->window.screen : NSScreen.mainScreen;
            const NSRect v = screen.visibleFrame;
            [w->window setFrameOrigin:NSMakePoint(NSMidX(v) - f.size.width * 0.5, NSMidY(v) - f.size.height * 0.5)];
            return nhal_status_ok();
        }
        /* Cocoa zählt von unten links; NHAL von oben links auf dem Hauptbildschirm */
        const CGFloat main_h = NSScreen.screens.count ? NSScreen.screens[0].frame.size.height : 0;
        [w->window setFrameTopLeftPoint:NSMakePoint((CGFloat)x, main_h - (CGFloat)y)];
        return nhal_status_ok();
    }
}

/* ── Fensterzustand ─────────────────────────────────────────────────────── */

static void apply_state(mac_window* w, nhal_window_state s) {
    NSWindow* win = w->window;
    if (s == NHAL_WINDOW_STATE_MINIMIZED) {
        /* Randlose Fenster haben keinen Knopf dafür; das Bit erlaubt es trotzdem. */
        if (!(win.styleMask & NSWindowStyleMaskMiniaturizable)) win.styleMask |= NSWindowStyleMaskMiniaturizable;
        if (!win.isMiniaturized) [win miniaturize:nil];
        return;
    }
    if (win.isMiniaturized) [win deminiaturize:nil];
    if ((s == NHAL_WINDOW_STATE_MAXIMIZED) != (bool)win.isZoomed) [win zoom:nil];
}

static nhal_status win_set_state(uint32_t id, nhal_window_state s) {
    if (!NSThread.isMainThread) return not_main();
    mac_window* w = find(id);
    if (!w) return no_window();
    if (s != NHAL_WINDOW_STATE_NORMAL && s != NHAL_WINDOW_STATE_MAXIMIZED && s != NHAL_WINDOW_STATE_MINIMIZED)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Zustand");
    if (s == NHAL_WINDOW_STATE_MAXIMIZED && !w->resizable)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Maximieren braucht NHAL_WINDOW_RESIZABLE");
    @autoreleasepool {
        if (w->fullscreen) win_fullscreen(id, false);
        if (!w->window.isVisible && !w->window.isMiniaturized) { /* versteckt: mit show(true) */
            w->has_pending = true;
            w->pending = s;
            return nhal_status_ok();
        }
        w->has_pending = false;
        apply_state(w, s);
    }
    return nhal_status_ok();
}

static nhal_window_state win_state(uint32_t id) {
    @autoreleasepool {
        if (!NSThread.isMainThread) return NHAL_WINDOW_STATE_NORMAL;
        mac_window* w = find(id);
        if (!w) return NHAL_WINDOW_STATE_NORMAL;
        if (w->has_pending) return w->pending;
        if (w->window.isMiniaturized) return NHAL_WINDOW_STATE_MINIMIZED;
        if (w->resizable && !w->fullscreen && w->window.isZoomed) return NHAL_WINDOW_STATE_MAXIMIZED;
        return NHAL_WINDOW_STATE_NORMAL;
    }
}

/* ── Tastennamen ────────────────────────────────────────────────────────── */

/* Zeichen der Taste im aktuellen Layout ohne Modifikatoren (Tottasten: ihr Zeichen). */
static uint32_t mac_layout_char(nhal_key key) {
    const int code = keycode_for(key);
    if (code < 0) return 0;
    uint32_t c = 0;
    TISInputSourceRef src = TISCopyCurrentKeyboardLayoutInputSource();
    CFDataRef data = src ? (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData) : NULL;
    if (!data) { /* z. B. Kana-Eingabe: die zugehörige lateinische Belegung */
        if (src) CFRelease(src);
        src = TISCopyCurrentASCIICapableKeyboardLayoutInputSource();
        data = src ? (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData) : NULL;
    }
    if (data) {
        const UCKeyboardLayout* layout = (const UCKeyboardLayout*)CFDataGetBytePtr(data);
        UInt32 dead = 0;
        UniChar chars[4];
        UniCharCount n = 0;
        const OSStatus st = UCKeyTranslate(layout, (UInt16)code, kUCKeyActionDown, 0, LMGetKbdType(),
                                           kUCKeyTranslateNoDeadKeysMask, &dead, 4, &n, chars);
        if (st == noErr && n >= 1) {
            c = chars[0];
            if (c >= 0xD800u && c <= 0xDBFFu && n >= 2) c = 0x10000u + ((c - 0xD800u) << 10) + (chars[1] - 0xDC00u);
        }
    }
    if (src) CFRelease(src);
    return c;
}

static nhal_status win_key_name(nhal_key key, char* out, size_t capacity, size_t* out_len) {
    if (!NSThread.isMainThread) return not_main();
    @autoreleasepool {
        return nhal_key_name_common(key, mac_layout_char, out, capacity, out_len);
    }
}

static nhal_status win_push(const nhal_input_event* ev) {
    nhal_status s = nhal_evq_check_synthetic(ev);
    if (s.code) return s;
    nhal_input_event e = *ev;
    e.synthetic = true;
    if (e.time == 0.0) e.time = NSProcessInfo.processInfo.systemUptime;
    if (!nhal_evq_push(&g_q, &e)) return nhal_status_error(NHAL_ERR_BUSY, "Warteschlange voll oder String zu lang");
    return nhal_status_ok();
}

static nhal_status win_inject_key(uint32_t id, nhal_key key, bool down, uint32_t mods) {
    if (!NSThread.isMainThread) return not_main();
    mac_window* w = find(id);
    if (!w) return no_window();
    const int code = keycode_for(key);
    if (code < 0) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Taste hat auf macOS keinen keyCode");
    @autoreleasepool {
        NSEventModifierFlags flags = flags_of(mods);
        const uint32_t bit = device_bit(key);
        NSEventType type = down ? NSEventTypeKeyDown : NSEventTypeKeyUp;
        if (bit || key == NHAL_KEY_CAPS_LOCK) { /* Modifier kommen als flagsChanged */
            type = NSEventTypeFlagsChanged;
            if (down) flags |= bit;
            else flags &= ~(NSEventModifierFlags)bit;
        }
        NSString* chars = type == NSEventTypeFlagsChanged ? @"" : us_chars(key, (mods & NHAL_MOD_SHIFT) != 0);
        NSEvent* ev = [NSEvent keyEventWithType:type
                                       location:NSZeroPoint
                                  modifierFlags:flags
                                      timestamp:NSProcessInfo.processInfo.systemUptime
                                   windowNumber:w->window.windowNumber
                                        context:nil
                                     characters:chars
                    charactersIgnoringModifiers:us_chars(key, false)
                                      isARepeat:NO
                                        keyCode:(unsigned short)code];
        if (!ev) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "NSEvent ließ sich nicht anlegen");
        [w->window sendEvent:ev];
    }
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) reset(&g_win[i]);
    g_next_id = 0;
    g_eraser = false;
    return nhal_evq_init(&g_q, allocator);
}

static void feature_shutdown(void) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (g_win[i].id) win_destroy(g_win[i].id);
    }
    if (g_app_delegate && NSApp.delegate == g_app_delegate) NSApp.delegate = nil;
    g_app_delegate = nil;
    nhal_evq_free(&g_q);
}

static const nhal_window_basic_v1 table = {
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

const nhal_feature_impl nhal_impl_window_basic = { 1u, feature_init, feature_shutdown, &table };
