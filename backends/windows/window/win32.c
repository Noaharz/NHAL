/*
 * window.basic – Windows (Win32).
 *
 * Tasten nach Scancode (Set 1, Bit 0x100 = erweitert), also nach physischer
 * Lage: WASD bleibt WASD auch auf AZERTY. Text getrennt davon aus WM_CHAR
 * (UTF-16, Ersatzpaare werden zusammengesetzt).
 * HiDPI: Per-Monitor-v2, wenn verfügbar; Größen in Punkten = Pixel / (DPI/96).
 * inject_key läuft durch dieselbe Übersetzung wie WM_KEYDOWN; den Text bildet
 * ToUnicodeEx mit den angegebenen Modifikatoren, ohne den Tastaturzustand
 * des Systems zu ändern.
 * Datei-Drops über WM_DROPFILES (je Datei ein FILE_DROP, Pfade mit '/').
 * Eingabemethoden: WM_IME_COMPOSITION liefert die laufende Komposition als
 * TEXT_EDITING (Cursor in Bytes), der fertige Text kommt wie sonst über
 * WM_CHAR; das Kompositionsfenster des Systems ist aus, die App zeichnet die
 * Vorschau selbst (wie unter macOS und Wayland). text_input(false) schaltet
 * die Eingabemethode für das Fenster ab.
 * Touch und Stift über WM_POINTER* (ab Windows 8, zur Laufzeit gesucht):
 * Touch nur als TOUCH (keine Mausereignisse, wie unter Wayland), der Stift als
 * PEN und zusätzlich als Maus (wie unter macOS und Wayland).
 * Threads: alle Aufrufe aus dem Thread, der die Fenster anlegt.
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00 /* Zeiger-Typen (POINTER_INFO …) aus winuser.h */
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <imm.h>
#include <shellapi.h>

#include "common/window/key_name.h"

#include "nhal/features/window/basic.h"
#include "common/window/queue.h"
#include "common/window/run.h"

#include <stdlib.h>
#include <string.h>

#define MAX_WINDOWS 16u
#define CLASS_NAME L"nhal_window"

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

typedef struct w_window {
    uint32_t id;
    HWND hwnd;
    uint32_t width, height;    /* Punkte */
    uint32_t pwidth, pheight;  /* Pixel */
    float scale;
    bool focused, text_input, cursor_hidden, tracking, resizable;
    bool relative, locked;     /* Zeiger fangen: gewünscht, gerade aktiv */
    bool fullscreen;
    bool no_activate; /* NHAL_WINDOW_NO_ACTIVATE */
    bool has_pending;             /* set_state bei verstecktem Fenster: gilt mit show(true) */
    nhal_window_state pending;
    bool has_text_rect;          /* set_text_input_rect gerufen */
    nhal_window_cursor cursor;   /* set_cursor; WM_SETCURSOR setzt ihn im Inhalt */
    int32_t text_x, text_y;      /* Punkte */
    uint32_t text_w, text_h;
    WINDOWPLACEMENT before_fs; /* Lage vor dem Vollbild */
    LONG_PTR style_before_fs;
    float mx, my;
    uint32_t buttons;
    uint32_t last_button, clicks;
    double last_click;
    float last_cx, last_cy;
    wchar_t high_surrogate;
} w_window;

static struct {
    HINSTANCE inst;
    bool registered;
    w_window win[MAX_WINDOWS];
    uint32_t next_id;
    bool down[0x200];
    LARGE_INTEGER freq;
    nhal_evq q;
    UINT (WINAPI* dpi_for_window)(HWND);
    BOOL (WINAPI* pointer_type)(UINT32, POINTER_INPUT_TYPE*);
    BOOL (WINAPI* pointer_touch)(UINT32, POINTER_TOUCH_INFO*);
    BOOL (WINAPI* pointer_pen)(UINT32, POINTER_PEN_INFO*);
    BOOL (WINAPI* adjust_for_dpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
} X;

/* Scancode (Set 1, 0x100 = erweitert) → nhal_key */
static nhal_key key_from_scan(unsigned c) {
    static const nhal_key letters_q[] = { NHAL_KEY_Q, NHAL_KEY_W, NHAL_KEY_E, NHAL_KEY_R, NHAL_KEY_T,
                                          NHAL_KEY_Y, NHAL_KEY_U, NHAL_KEY_I, NHAL_KEY_O, NHAL_KEY_P };
    static const nhal_key letters_a[] = { NHAL_KEY_A, NHAL_KEY_S, NHAL_KEY_D, NHAL_KEY_F, NHAL_KEY_G,
                                          NHAL_KEY_H, NHAL_KEY_J, NHAL_KEY_K, NHAL_KEY_L };
    static const nhal_key letters_z[] = { NHAL_KEY_Z, NHAL_KEY_X, NHAL_KEY_C, NHAL_KEY_V, NHAL_KEY_B, NHAL_KEY_N, NHAL_KEY_M };
    static const nhal_key digits[] = { NHAL_KEY_1, NHAL_KEY_2, NHAL_KEY_3, NHAL_KEY_4, NHAL_KEY_5,
                                       NHAL_KEY_6, NHAL_KEY_7, NHAL_KEY_8, NHAL_KEY_9, NHAL_KEY_0 };
    static const nhal_key f1_10[] = { NHAL_KEY_F1, NHAL_KEY_F2, NHAL_KEY_F3, NHAL_KEY_F4, NHAL_KEY_F5,
                                      NHAL_KEY_F6, NHAL_KEY_F7, NHAL_KEY_F8, NHAL_KEY_F9, NHAL_KEY_F10 };
    static const nhal_key f13_20[] = { NHAL_KEY_F13, NHAL_KEY_F14, NHAL_KEY_F15, NHAL_KEY_F16,
                                       NHAL_KEY_F17, NHAL_KEY_F18, NHAL_KEY_F19, NHAL_KEY_F20 };
    if (c >= 0x10 && c <= 0x19) return letters_q[c - 0x10];
    if (c >= 0x1E && c <= 0x26) return letters_a[c - 0x1E];
    if (c >= 0x2C && c <= 0x32) return letters_z[c - 0x2C];
    if (c >= 0x02 && c <= 0x0B) return digits[c - 0x02];
    if (c >= 0x3B && c <= 0x44) return f1_10[c - 0x3B];
    if (c >= 0x64 && c <= 0x6B) return f13_20[c - 0x64];
    switch (c) {
    case 0x01: return NHAL_KEY_ESCAPE; case 0x0C: return NHAL_KEY_MINUS; case 0x0D: return NHAL_KEY_EQUAL;
    case 0x0E: return NHAL_KEY_BACKSPACE; case 0x0F: return NHAL_KEY_TAB;
    case 0x1A: return NHAL_KEY_LEFT_BRACKET; case 0x1B: return NHAL_KEY_RIGHT_BRACKET;
    case 0x1C: return NHAL_KEY_ENTER; case 0x11C: return NHAL_KEY_KP_ENTER;
    case 0x1D: return NHAL_KEY_LEFT_CTRL; case 0x11D: return NHAL_KEY_RIGHT_CTRL;
    case 0x27: return NHAL_KEY_SEMICOLON; case 0x28: return NHAL_KEY_APOSTROPHE; case 0x29: return NHAL_KEY_GRAVE;
    case 0x2A: return NHAL_KEY_LEFT_SHIFT; case 0x2B: return NHAL_KEY_BACKSLASH;
    case 0x33: return NHAL_KEY_COMMA; case 0x34: return NHAL_KEY_PERIOD;
    case 0x35: return NHAL_KEY_SLASH; case 0x135: return NHAL_KEY_KP_DIVIDE;
    case 0x36: return NHAL_KEY_RIGHT_SHIFT;
    case 0x37: return NHAL_KEY_KP_MULTIPLY; case 0x137: return NHAL_KEY_PRINT_SCREEN;
    case 0x38: return NHAL_KEY_LEFT_ALT; case 0x138: return NHAL_KEY_RIGHT_ALT;
    case 0x39: return NHAL_KEY_SPACE; case 0x3A: return NHAL_KEY_CAPS_LOCK;
    case 0x45: return NHAL_KEY_PAUSE; case 0x145: return NHAL_KEY_NUM_LOCK;
    case 0x46: return NHAL_KEY_SCROLL_LOCK;
    case 0x47: return NHAL_KEY_KP_7; case 0x147: return NHAL_KEY_HOME;
    case 0x48: return NHAL_KEY_KP_8; case 0x148: return NHAL_KEY_UP;
    case 0x49: return NHAL_KEY_KP_9; case 0x149: return NHAL_KEY_PAGE_UP;
    case 0x4A: return NHAL_KEY_KP_SUBTRACT;
    case 0x4B: return NHAL_KEY_KP_4; case 0x14B: return NHAL_KEY_LEFT;
    case 0x4C: return NHAL_KEY_KP_5;
    case 0x4D: return NHAL_KEY_KP_6; case 0x14D: return NHAL_KEY_RIGHT;
    case 0x4E: return NHAL_KEY_KP_ADD;
    case 0x4F: return NHAL_KEY_KP_1; case 0x14F: return NHAL_KEY_END;
    case 0x50: return NHAL_KEY_KP_2; case 0x150: return NHAL_KEY_DOWN;
    case 0x51: return NHAL_KEY_KP_3; case 0x151: return NHAL_KEY_PAGE_DOWN;
    case 0x52: return NHAL_KEY_KP_0; case 0x152: return NHAL_KEY_INSERT;
    case 0x53: return NHAL_KEY_KP_DECIMAL; case 0x153: return NHAL_KEY_DELETE;
    case 0x56: return NHAL_KEY_INTL_BACKSLASH;
    case 0x57: return NHAL_KEY_F11; case 0x58: return NHAL_KEY_F12;
    case 0x59: return NHAL_KEY_KP_EQUAL;
    case 0x15B: return NHAL_KEY_LEFT_SUPER; case 0x15C: return NHAL_KEY_RIGHT_SUPER;
    case 0x15D: return NHAL_KEY_MENU;
    default: return NHAL_KEY_UNKNOWN;
    }
}

static unsigned scan_from_key(nhal_key k) {
    for (unsigned c = 1; c < 0x200u; ++c) {
        if (key_from_scan(c) == k) return c;
    }
    return 0;
}

static double now_seconds(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)X.freq.QuadPart;
}

static uint32_t mods_now(void) {
    uint32_t m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= NHAL_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= NHAL_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= NHAL_MOD_ALT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= NHAL_MOD_SUPER;
    if (GetKeyState(VK_CAPITAL) & 1) m |= NHAL_MOD_CAPS_LOCK;
    return m;
}

static uint32_t mods_with(uint32_t m, nhal_key k, bool down) {
    uint32_t bit = 0;
    switch (k) {
    case NHAL_KEY_LEFT_SHIFT: case NHAL_KEY_RIGHT_SHIFT: bit = NHAL_MOD_SHIFT; break;
    case NHAL_KEY_LEFT_CTRL: case NHAL_KEY_RIGHT_CTRL: bit = NHAL_MOD_CTRL; break;
    case NHAL_KEY_LEFT_ALT: case NHAL_KEY_RIGHT_ALT: bit = NHAL_MOD_ALT; break;
    case NHAL_KEY_LEFT_SUPER: case NHAL_KEY_RIGHT_SUPER: bit = NHAL_MOD_SUPER; break;
    default: return m;
    }
    return down ? (m | bit) : (m & ~bit);
}

static w_window* find(uint32_t id) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (id && X.win[i].id == id) return &X.win[i];
    }
    return NULL;
}

static w_window* find_hwnd(HWND h) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (X.win[i].id && X.win[i].hwnd == h) return &X.win[i];
    }
    return NULL;
}

static nhal_status no_window(void) { return nhal_status_error(NHAL_ERR_NOT_FOUND, "Unbekanntes Fenster"); }

/* set_cursor: Systemzeiger je Form (IDC_* gibt es für alle Formen). */
static HCURSOR form_cursor(nhal_window_cursor c) {
    LPCWSTR id = (LPCWSTR)IDC_ARROW;
    switch (c) {
    case NHAL_CURSOR_TEXT: id = (LPCWSTR)IDC_IBEAM; break;
    case NHAL_CURSOR_HAND: id = (LPCWSTR)IDC_HAND; break;
    case NHAL_CURSOR_RESIZE_EW: id = (LPCWSTR)IDC_SIZEWE; break;
    case NHAL_CURSOR_RESIZE_NS: id = (LPCWSTR)IDC_SIZENS; break;
    case NHAL_CURSOR_RESIZE_NESW: id = (LPCWSTR)IDC_SIZENESW; break;
    case NHAL_CURSOR_RESIZE_NWSE: id = (LPCWSTR)IDC_SIZENWSE; break;
    case NHAL_CURSOR_RESIZE_ALL: id = (LPCWSTR)IDC_SIZEALL; break;
    case NHAL_CURSOR_NOT_ALLOWED: id = (LPCWSTR)IDC_NO; break;
    default: break;
    }
    return LoadCursorW(NULL, id);
}

static float dpi_scale(HWND h) {
    const UINT dpi = X.dpi_for_window && h ? X.dpi_for_window(h) : 96u;
    return dpi ? (float)dpi / 96.0f : 1.0f;
}

static DWORD style_for(bool resizable, bool borderless) {
    if (borderless) return WS_POPUP;
    return resizable ? WS_OVERLAPPEDWINDOW : (WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX));
}

static void outer_size(HWND h, uint32_t pw, uint32_t ph, int* ow, int* oh) {
    RECT r = { 0, 0, (LONG)pw, (LONG)ph };
    const DWORD style = (DWORD)GetWindowLongPtrW(h, GWL_STYLE);
    if (X.adjust_for_dpi) {
        X.adjust_for_dpi(&r, style, FALSE, 0, X.dpi_for_window ? X.dpi_for_window(h) : 96u);
    } else {
        AdjustWindowRectEx(&r, style, FALSE, 0);
    }
    *ow = r.right - r.left;
    *oh = r.bottom - r.top;
}

static void push_simple(w_window* w, nhal_event_type t) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = t;
    e.window = w->id;
    e.time = now_seconds();
    nhal_evq_push(&X.q, &e);
}

static void push_text_utf16(w_window* w, const wchar_t* s, int n) {
    char utf8[64];
    const int len = WideCharToMultiByte(CP_UTF8, 0, s, n, utf8, (int)sizeof utf8 - 1, NULL, NULL);
    if (len <= 0) return;
    utf8[len] = '\0';
    if ((unsigned char)utf8[0] < 0x20 || utf8[0] == 0x7F) return; /* Steuerzeichen sind keine Texteingabe */
    nhal_input_event t;
    memset(&t, 0, sizeof t);
    t.type = NHAL_EVENT_TEXT_INPUT;
    t.window = w->id;
    t.time = now_seconds();
    t.text.cursor = -1;
    nhal_evq_push_text(&X.q, t, utf8);
}

static void key_event(w_window* w, unsigned scan, bool down, uint32_t mods_before) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = down ? NHAL_EVENT_KEY_DOWN : NHAL_EVENT_KEY_UP;
    e.window = w->id;
    e.time = now_seconds();
    e.key.key = key_from_scan(scan);
    e.key.mods = mods_with(mods_before, e.key.key, down);
    e.key.native = scan;
    e.key.repeat = down && X.down[scan & 0x1FFu];
    X.down[scan & 0x1FFu] = down;
    nhal_evq_push(&X.q, &e);
}

static void on_mouse(w_window* w, nhal_event_type type, LPARAM lp, int button) {
    const float x = (float)(short)LOWORD(lp) / w->scale, y = (float)(short)HIWORD(lp) / w->scale;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    e.window = w->id;
    e.time = now_seconds();
    e.mouse.x = x;
    e.mouse.y = y;
    e.mouse.dx = x - w->mx;
    e.mouse.dy = y - w->my;
    e.mouse.mods = mods_now();
    if (button >= 0) {
        e.mouse.button = (nhal_mouse_button)button;
        if (type == NHAL_EVENT_MOUSE_DOWN) {
            w->buttons |= 1u << button;
            const double limit = (double)GetDoubleClickTime() / 1000.0;
            const bool again = w->last_button == (uint32_t)button && e.time - w->last_click < limit &&
                               (x - w->last_cx) * (x - w->last_cx) + (y - w->last_cy) * (y - w->last_cy) < 25.0f;
            w->clicks = again ? w->clicks + 1u : 1u;
            w->last_button = (uint32_t)button;
            w->last_click = e.time;
            w->last_cx = x;
            w->last_cy = y;
            e.mouse.clicks = w->clicks;
            SetCapture(w->hwnd);
        } else {
            w->buttons &= ~(1u << button);
            if (!w->buttons) ReleaseCapture();
        }
    }
    e.mouse.buttons = w->buttons;
    w->mx = x;
    w->my = y;
    nhal_evq_push(&X.q, &e);
}

/* Zeiger fangen: Raw Input für die Bewegung, Zeiger auf die Fenstermitte geklemmt. */
static void lock_pointer(w_window* w, bool on) {
    if (on == w->locked) return;
    RAWINPUTDEVICE dev = { 0x01, 0x02, on ? 0u : RIDEV_REMOVE, on ? w->hwnd : NULL }; /* generische Maus */
    RegisterRawInputDevices(&dev, 1, sizeof dev);
    if (on) {
        RECT r;
        GetClientRect(w->hwnd, &r);
        POINT c = { (r.right - r.left) / 2, (r.bottom - r.top) / 2 };
        w->mx = (float)c.x / w->scale;
        w->my = (float)c.y / w->scale;
        ClientToScreen(w->hwnd, &c);
        SetCursorPos(c.x, c.y);
        const RECT clip = { c.x, c.y, c.x + 1, c.y + 1 };
        ClipCursor(&clip);
        SetCursor(NULL);
    } else {
        ClipCursor(NULL);
        if (!w->cursor_hidden) SetCursor(form_cursor(w->cursor));
    }
    w->locked = on;
}

static void on_raw_input(w_window* w, HRAWINPUT h) {
    RAWINPUT ri;
    UINT size = sizeof ri;
    if (GetRawInputData(h, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    if (ri.header.dwType != RIM_TYPEMOUSE || (ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
    if (!ri.data.mouse.lLastX && !ri.data.mouse.lLastY) return;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_MOUSE_MOVE;
    e.window = w->id;
    e.time = now_seconds();
    e.mouse.x = w->mx;
    e.mouse.y = w->my;
    e.mouse.dx = (float)ri.data.mouse.lLastX;
    e.mouse.dy = (float)ri.data.mouse.lLastY;
    e.mouse.buttons = w->buttons;
    e.mouse.mods = mods_now();
    nhal_evq_push(&X.q, &e);
}

static void wheel_event(w_window* w, WPARAM wp, LPARAM lp, bool horizontal) {
    POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) }; /* Bildschirmkoordinaten */
    ScreenToClient(w->hwnd, &p);
    const float d = (float)(short)HIWORD(wp) / (float)WHEEL_DELTA;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_MOUSE_WHEEL;
    e.window = w->id;
    e.time = now_seconds();
    e.wheel.dx = horizontal ? d : 0.0f;
    e.wheel.dy = horizontal ? 0.0f : d;
    e.wheel.x = (float)p.x / w->scale;
    e.wheel.y = (float)p.y / w->scale;
    e.wheel.mods = mods_now();
    nhal_evq_push(&X.q, &e);
}

static void update_size(w_window* w, bool notify) {
    RECT r;
    GetClientRect(w->hwnd, &r);
    const uint32_t pw = (uint32_t)(r.right - r.left), ph = (uint32_t)(r.bottom - r.top);
    if (!pw || !ph) return; /* minimiert */
    const float sc = dpi_scale(w->hwnd);
    const uint32_t nw = (uint32_t)((float)pw / sc + 0.5f), nh = (uint32_t)((float)ph / sc + 0.5f);
    if (pw == w->pwidth && ph == w->pheight && sc == w->scale) return;
    w->pwidth = pw;
    w->pheight = ph;
    w->width = nw;
    w->height = nh;
    w->scale = sc;
    if (!notify) return;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_WINDOW_RESIZE;
    e.window = w->id;
    e.time = now_seconds();
    e.resize = (nhal_resize_event){ nw, nh, pw, ph, sc };
    nhal_evq_push(&X.q, &e);
}

/* UTF-16 → UTF-8; Länge ohne Nullbyte, 0 bei Fehler. */
static int utf8_of(const wchar_t* s, int n, char* out, int cap) {
    if (n == 0) {
        out[0] = '\0';
        return 0;
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, s, n, out, cap - 1, NULL, NULL);
    out[len > 0 ? len : 0] = '\0';
    return len > 0 ? len : 0;
}

static void on_drop(w_window* w, HDROP d) {
    POINT p = { 0, 0 };
    DragQueryPoint(d, &p);
    const UINT count = DragQueryFileW(d, 0xFFFFFFFFu, NULL, 0);
    for (UINT i = 0; i < count; ++i) {
        wchar_t wide[1024];
        if (!DragQueryFileW(d, i, wide, 1024)) continue;
        char path[NHAL_EVQ_STR];
        if (!utf8_of(wide, -1, path, (int)sizeof path) || !path[0]) continue;
        for (char* c = path; *c; ++c)
            if (*c == '\\') *c = '/'; /* wie überall in NHAL */
        nhal_input_event e;
        memset(&e, 0, sizeof e);
        e.type = NHAL_EVENT_FILE_DROP;
        e.window = w->id;
        e.time = now_seconds();
        e.drop.path = path;
        e.drop.x = (float)p.x / w->scale;
        e.drop.y = (float)p.y / w->scale;
        e.drop.index = i;
        e.drop.count = count;
        nhal_evq_push(&X.q, &e);
    }
    DragFinish(d);
}

/* Laufende Komposition als TEXT_EDITING; leer = Komposition vorbei. */
static void ime_editing(w_window* w, HIMC imc) {
    wchar_t comp[256];
    LONG bytes = imc ? ImmGetCompositionStringW(imc, GCS_COMPSTR, comp, (DWORD)sizeof comp) : 0;
    if (bytes < 0) bytes = 0;
    const int n = (int)(bytes / (LONG)sizeof(wchar_t));
    LONG cur = imc ? ImmGetCompositionStringW(imc, GCS_CURSORPOS, NULL, 0) : 0;
    if (cur < 0 || cur > n) cur = n;
    char text[NHAL_EVQ_STR];
    utf8_of(comp, n, text, (int)sizeof text);
    char head[NHAL_EVQ_STR];
    const int cursor = utf8_of(comp, (int)cur, head, (int)sizeof head);
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_TEXT_EDITING;
    e.window = w->id;
    e.time = now_seconds();
    e.text.text = text;
    e.text.cursor = cursor;
    e.text.selection_length = 0;
    nhal_evq_push(&X.q, &e);
}

/* WM_POINTER*: true = als Touch oder Stift gemeldet. */
static bool on_pointer(w_window* w, UINT msg, WPARAM wp) {
    if (!X.pointer_type) return false;
    const UINT32 id = GET_POINTERID_WPARAM(wp);
    POINTER_INPUT_TYPE type = PT_POINTER;
    if (!X.pointer_type(id, &type)) return false;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.window = w->id;
    e.time = now_seconds();
    const POINTER_INFO* info = NULL;
    POINTER_TOUCH_INFO touch;
    POINTER_PEN_INFO pen;
    if (type == PT_TOUCH && X.pointer_touch && X.pointer_touch(id, &touch)) {
        info = &touch.pointerInfo;
        e.type = NHAL_EVENT_TOUCH;
        e.touch.id = id;
        e.touch.pressure = (touch.touchMask & TOUCH_MASK_PRESSURE) ? (float)touch.pressure / 1024.0f : 1.0f;
    } else if (type == PT_PEN && X.pointer_pen && X.pointer_pen(id, &pen)) {
        info = &pen.pointerInfo;
        e.type = NHAL_EVENT_PEN;
        e.pen.id = id;
        e.pen.pressure = (pen.penMask & PEN_MASK_PRESSURE) ? (float)pen.pressure / 1024.0f : 0.0f;
        e.pen.tilt_x = (pen.penMask & PEN_MASK_TILT_X) ? (float)pen.tiltX / 90.0f : 0.0f;
        e.pen.tilt_y = (pen.penMask & PEN_MASK_TILT_Y) ? (float)pen.tiltY / 90.0f : 0.0f;
        e.pen.eraser = (pen.penFlags & (PEN_FLAG_ERASER | PEN_FLAG_INVERTED)) != 0;
        e.pen.contact = (info->pointerFlags & POINTER_FLAG_INCONTACT) != 0;
        e.pen.buttons = (pen.penFlags & PEN_FLAG_BARREL) ? 1u : 0u;
    } else {
        return false; /* Maus oder Touchpad: weiter über die Mausnachrichten */
    }
    POINT p = info->ptPixelLocation;
    ScreenToClient(w->hwnd, &p);
    const float x = (float)p.x / w->scale, y = (float)p.y / w->scale;
    nhal_pointer_phase phase = NHAL_POINTER_MOVE;
    if (info->pointerFlags & POINTER_FLAG_CANCELED) phase = NHAL_POINTER_CANCEL;
    else if (msg == WM_POINTERDOWN) phase = NHAL_POINTER_DOWN;
    else if (msg == WM_POINTERUP) phase = NHAL_POINTER_UP;
    if (e.type == NHAL_EVENT_TOUCH) {
        e.touch.phase = phase;
        e.touch.x = x;
        e.touch.y = y;
    } else {
        e.pen.phase = phase;
        e.pen.x = x;
        e.pen.y = y;
    }
    nhal_evq_push(&X.q, &e);
    return true;
}

static unsigned scan_of(LPARAM lp) { return (unsigned)((lp >> 16) & 0xFF) | ((lp & (1 << 24)) ? 0x100u : 0u); }

/* Kandidaten- und Kompositionsfenster der Eingabemethode an den Textcursor (Pixel im Fenster). */
static void apply_text_rect(w_window* w) {
    if (!w || !w->has_text_rect) return;
    const HIMC imc = ImmGetContext(w->hwnd);
    if (!imc) return;
    const LONG x = (LONG)((float)w->text_x * w->scale + 0.5f), y = (LONG)((float)w->text_y * w->scale + 0.5f);
    const LONG r = x + (LONG)((float)w->text_w * w->scale + 0.5f), b = y + (LONG)((float)w->text_h * w->scale + 0.5f);
    COMPOSITIONFORM cf;
    memset(&cf, 0, sizeof cf);
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = x;
    cf.ptCurrentPos.y = y;
    ImmSetCompositionWindow(imc, &cf);
    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof cand);
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE; /* Kandidaten neben, nicht über dem Rechteck */
    cand.ptCurrentPos.x = x;
    cand.ptCurrentPos.y = b;
    cand.rcArea.left = x;
    cand.rcArea.top = y;
    cand.rcArea.right = r;
    cand.rcArea.bottom = b;
    ImmSetCandidateWindow(imc, &cand);
    ImmReleaseContext(w->hwnd, imc);
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    w_window* w = find_hwnd(h);
    if (!w) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        unsigned scan = scan_of(lp);
        if (wp == VK_PAUSE) scan = 0x45; /* kommt als 0x1D mit NumLock-Sonderfall */
        if (wp == VK_NUMLOCK) scan = 0x145;
        if (wp == VK_SNAPSHOT) scan = 0x137;
        if (!scan) scan = MapVirtualKeyW((UINT)wp, MAPVK_VK_TO_VSC);
        if (wp == VK_SHIFT && !scan_of(lp)) break;
        uint32_t before = mods_now();
        before = mods_with(before, key_from_scan(scan), !down); /* Zustand vor diesem Ereignis */
        key_event(w, scan, down, before);
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break; /* Alt+F4 → WM_CLOSE über DefWindowProc */
        if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) return 0; /* kein Systemmenü über Alt */
        return 0;
    }
    case WM_CHAR: {
        if (!w->text_input) return 0;
        const wchar_t c = (wchar_t)wp;
        if (c >= 0xD800 && c <= 0xDBFF) {
            w->high_surrogate = c;
            return 0;
        }
        if (c >= 0xDC00 && c <= 0xDFFF) {
            if (!w->high_surrogate) return 0;
            const wchar_t pair[2] = { w->high_surrogate, c };
            w->high_surrogate = 0;
            push_text_utf16(w, pair, 2);
            return 0;
        }
        if (GetKeyState(VK_CONTROL) & 0x8000 && !(GetKeyState(VK_MENU) & 0x8000)) return 0; /* Strg+Taste, nicht AltGr */
        push_text_utf16(w, &c, 1);
        return 0;
    }
    case WM_INPUT:
        if (w->locked) on_raw_input(w, (HRAWINPUT)lp);
        break; /* DefWindowProc räumt auf */
    case WM_MOUSEMOVE:
        if (w->locked) return 0; /* Bewegung kommt über WM_INPUT */
        if (!w->tracking) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            TrackMouseEvent(&t);
            w->tracking = true;
            on_mouse(w, NHAL_EVENT_MOUSE_ENTER, lp, -1);
        }
        on_mouse(w, NHAL_EVENT_MOUSE_MOVE, lp, -1);
        return 0;
    case WM_MOUSELEAVE: {
        w->tracking = false;
        const LPARAM at = MAKELPARAM((WORD)(short)(w->mx * w->scale), (WORD)(short)(w->my * w->scale));
        on_mouse(w, NHAL_EVENT_MOUSE_LEAVE, at, -1);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: on_mouse(w, NHAL_EVENT_MOUSE_DOWN, lp, NHAL_MOUSE_LEFT); return 0;
    case WM_LBUTTONUP: on_mouse(w, NHAL_EVENT_MOUSE_UP, lp, NHAL_MOUSE_LEFT); return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: on_mouse(w, NHAL_EVENT_MOUSE_DOWN, lp, NHAL_MOUSE_RIGHT); return 0;
    case WM_RBUTTONUP: on_mouse(w, NHAL_EVENT_MOUSE_UP, lp, NHAL_MOUSE_RIGHT); return 0;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: on_mouse(w, NHAL_EVENT_MOUSE_DOWN, lp, NHAL_MOUSE_MIDDLE); return 0;
    case WM_MBUTTONUP: on_mouse(w, NHAL_EVENT_MOUSE_UP, lp, NHAL_MOUSE_MIDDLE); return 0;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
        on_mouse(w, NHAL_EVENT_MOUSE_DOWN, lp, HIWORD(wp) == XBUTTON1 ? NHAL_MOUSE_X1 : NHAL_MOUSE_X2);
        return TRUE;
    case WM_XBUTTONUP:
        on_mouse(w, NHAL_EVENT_MOUSE_UP, lp, HIWORD(wp) == XBUTTON1 ? NHAL_MOUSE_X1 : NHAL_MOUSE_X2);
        return TRUE;
    case WM_MOUSEWHEEL: wheel_event(w, wp, lp, false); return 0;
    case WM_MOUSEHWHEEL: wheel_event(w, wp, lp, true); return 0;
    case WM_SETFOCUS:
        if (!w->focused) {
            w->focused = true;
            if (w->relative) lock_pointer(w, true);
            push_simple(w, NHAL_EVENT_WINDOW_FOCUS);
        }
        return 0;
    case WM_KILLFOCUS:
        if (w->focused) {
            w->focused = false;
            lock_pointer(w, false);
            push_simple(w, NHAL_EVENT_WINDOW_BLUR);
            memset(X.down, 0, sizeof X.down);
        }
        return 0;
    case WM_SIZE:
        update_size(w, true);
        if (w->locked) { /* Mitte neu klemmen */
            lock_pointer(w, false);
            lock_pointer(w, true);
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT* r = (const RECT*)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        update_size(w, true);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {   /* im Inhalt: versteckt/gefangen oder die gesetzte Form */
            SetCursor(w->cursor_hidden || w->locked ? NULL : form_cursor(w->cursor));
            return TRUE;
        }
        break;
    case WM_CLOSE: push_simple(w, NHAL_EVENT_WINDOW_CLOSE); return 0; /* die App entscheidet */
    case WM_DROPFILES: on_drop(w, (HDROP)wp); return 0;
    case WM_IME_SETCONTEXT:
        lp &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW; /* die App zeichnet die Vorschau */
        break;
    case WM_IME_STARTCOMPOSITION:
        apply_text_rect(w); /* manche Eingabemethoden setzen die Lage beim Start zurück */
        return 0;
    case WM_IME_COMPOSITION:
        if (w->text_input && (lp & GCS_COMPSTR)) {
            const HIMC imc = ImmGetContext(h);
            ime_editing(w, imc);
            if (imc) ImmReleaseContext(h, imc);
        }
        break; /* GCS_RESULTSTR kommt über DefWindowProc als WM_CHAR */
    case WM_IME_ENDCOMPOSITION:
        if (w->text_input) ime_editing(w, NULL);
        return 0;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP: {
        POINTER_INPUT_TYPE type = PT_POINTER;
        const bool handled = on_pointer(w, msg, wp);
        if (handled && X.pointer_type && X.pointer_type(GET_POINTERID_WPARAM(wp), &type) && type == PT_TOUCH) return 0;
        break; /* Stift: DefWindowProc erzeugt dazu Mausnachrichten */
    }
    case WM_ERASEBKGND: return 1;
    default: break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static nhal_status ensure_class(void) {
    if (X.registered) return nhal_status_ok();
    X.inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = X.inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = CLASS_NAME;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "RegisterClassExW fehlgeschlagen");
    X.registered = true;
    return nhal_status_ok();
}

static bool to_wide(const char* s, wchar_t* out, int cap) {
    if (!s) s = "";
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) > 0;
}

static nhal_status win_create(const nhal_window_desc* d, uint32_t* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_id ist NULL");
    *out = 0;
    nhal_status s = ensure_class();
    if (s.code) return s;
    w_window* w = NULL;
    for (uint32_t i = 0; i < MAX_WINDOWS && !w; ++i) {
        if (!X.win[i].id) w = &X.win[i];
    }
    if (!w) return nhal_status_error(NHAL_ERR_BUSY, "Zu viele Fenster (höchstens 16)");
    memset(w, 0, sizeof *w);
    const uint32_t flags = d ? d->flags : 0;
    const uint32_t width = d && d->width ? d->width : 1280u, height = d && d->height ? d->height : 720u;
    w->resizable = (flags & NHAL_WINDOW_RESIZABLE) != 0;
    wchar_t title[512];
    if (!to_wide(d ? d->title : NULL, title, 512)) title[0] = 0;
    const DWORD style = style_for(w->resizable, (flags & NHAL_WINDOW_BORDERLESS) != 0);
    w->hwnd = CreateWindowExW(0, CLASS_NAME, title, style, CW_USEDEFAULT, CW_USEDEFAULT, (int)width, (int)height,
                              NULL, NULL, X.inst, NULL);
    if (!w->hwnd) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreateWindowExW fehlgeschlagen");
    uint32_t id = ++X.next_id;
    if (!id) id = X.next_id = 1;
    w->id = id;
    w->text_input = true;
    DragAcceptFiles(w->hwnd, TRUE);
    w->scale = dpi_scale(w->hwnd);
    int ow, oh;
    outer_size(w->hwnd, (uint32_t)((float)width * w->scale + 0.5f), (uint32_t)((float)height * w->scale + 0.5f), &ow, &oh);
    SetWindowPos(w->hwnd, NULL, 0, 0, ow, oh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    w->pwidth = w->pheight = 0;
    update_size(w, false);
    w->no_activate = (flags & NHAL_WINDOW_NO_ACTIVATE) != 0;
    if (!(flags & NHAL_WINDOW_HIDDEN)) {
        ShowWindow(w->hwnd, w->no_activate ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (!w->no_activate) SetForegroundWindow(w->hwnd);
    }
    *out = id;
    return nhal_status_ok();
}

static void win_destroy(uint32_t id) {
    w_window* w = find(id);
    if (!w) return;
    const HWND h = w->hwnd;
    lock_pointer(w, false);
    memset(w, 0, sizeof *w); /* zuerst austragen: wnd_proc sieht keine Ereignisse mehr */
    DestroyWindow(h);
}

static void apply_state(w_window* w, nhal_window_state s);

static nhal_status win_show(uint32_t id, bool visible) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (visible && w->has_pending) {
        w->has_pending = false;
        apply_state(w, w->pending); /* zeigt das Fenster gleich im gewünschten Zustand */
        return nhal_status_ok();
    }
    ShowWindow(w->hwnd, !visible ? SW_HIDE : w->no_activate ? SW_SHOWNOACTIVATE : SW_SHOW);
    return nhal_status_ok();
}

static nhal_status win_set_title(uint32_t id, const char* title) {
    w_window* w = find(id);
    if (!w) return no_window();
    wchar_t t[512];
    if (!to_wide(title, t, 512)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Titel ist kein gültiges UTF-8 oder zu lang");
    SetWindowTextW(w->hwnd, t);
    return nhal_status_ok();
}

static nhal_status win_set_size(uint32_t id, uint32_t width, uint32_t height) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (!width || !height) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Größe 0");
    int ow, oh;
    outer_size(w->hwnd, (uint32_t)((float)width * w->scale + 0.5f), (uint32_t)((float)height * w->scale + 0.5f), &ow, &oh);
    SetWindowPos(w->hwnd, NULL, 0, 0, ow, oh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return nhal_status_ok(); /* die neue Größe meldet RESIZE */
}

static nhal_status win_size(uint32_t id, nhal_window_size* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    w_window* w = find(id);
    if (!w) return no_window();
    *out = (nhal_window_size){ w->width, w->height, w->pwidth, w->pheight, w->scale };
    return nhal_status_ok();
}

static nhal_status win_native(uint32_t id, nhal_window_native* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    w_window* w = find(id);
    if (!w) return no_window();
    out->kind = NHAL_WINDOW_NATIVE_HWND;
    out->handle = (void*)w->hwnd;
    return nhal_status_ok();
}

static bool win_focused(uint32_t id) {
    const w_window* w = find(id);
    return w && w->focused;
}

static void win_poll(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static bool win_wait(uint32_t timeout_ms) {
    const uint32_t before = X.q.count;
    win_poll();
    if (X.q.count > before) return true;
    if (MsgWaitForMultipleObjectsEx(0, NULL, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0) win_poll();
    return X.q.count > before;
}

static bool win_next(nhal_input_event* out) { return nhal_evq_pop(&X.q, out); }
static uint64_t win_dropped(void) { return X.q.dropped; }

static nhal_status win_text_input(uint32_t id, bool enabled) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->text_input = enabled;
    /* Ohne Texteingabe auch keine Eingabemethode (sonst fängt sie Tasten ab). */
    ImmAssociateContextEx(w->hwnd, NULL, enabled ? IACE_DEFAULT : 0);
    return nhal_status_ok();
}

static nhal_status win_cursor(uint32_t id, bool visible) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->cursor_hidden = !visible;
    POINT p;
    if (GetCursorPos(&p) && WindowFromPoint(p) == w->hwnd) SetCursor(visible ? form_cursor(w->cursor) : NULL);
    return nhal_status_ok();
}

static nhal_status win_set_cursor(uint32_t id, nhal_window_cursor cursor) {
    if ((unsigned)cursor >= NHAL_CURSOR_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannte Zeigerform");
    w_window* w = find(id);
    if (!w) return no_window();
    w->cursor = cursor;
    POINT p;
    if (!w->cursor_hidden && !w->locked && GetCursorPos(&p) && WindowFromPoint(p) == w->hwnd) SetCursor(form_cursor(cursor));
    return nhal_status_ok();
}

/* Zwischenablage: OpenClipboard braucht ein eigenes Fenster als Besitzer (mit NULL
 * schlägt SetClipboardData fehl). Hält eine andere App sie gerade offen, kurz warten. */
static HWND clipboard_owner(void) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (X.win[i].id && X.win[i].hwnd) return X.win[i].hwnd;
    }
    return NULL;
}

static bool open_clipboard(HWND owner) {
    for (int k = 0; k < 10; ++k) {
        if (OpenClipboard(owner)) return true;
        Sleep(2);
    }
    return false;
}

static nhal_status win_set_clipboard(const char* utf8) {
    const HWND owner = clipboard_owner();
    if (!owner) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zwischenablage braucht unter Windows ein offenes Fenster");
    if (!open_clipboard(owner)) return nhal_status_error(NHAL_ERR_BUSY, "Zwischenablage ist von einer anderen App belegt");
    EmptyClipboard();
    nhal_status st = nhal_status_ok();
    if (utf8 && *utf8) {
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
        HGLOBAL mem = n > 0 ? GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)n * sizeof(wchar_t)) : NULL;
        wchar_t* dst = mem ? (wchar_t*)GlobalLock(mem) : NULL;
        if (n <= 0) {
            st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Text ist kein gültiges UTF-8");
        } else if (!dst) {
            if (mem) GlobalFree(mem);
            st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Zwischenablage");
        } else {
            MultiByteToWideChar(CP_UTF8, 0, utf8, -1, dst, n);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) {   /* bei Erfolg gehört mem dem System */
                GlobalFree(mem);
                st = nhal_status_error(NHAL_ERR_IO, "Zwischenablage nimmt den Text nicht an");
            }
        }
    }
    CloseClipboard();
    return st;
}

static nhal_status win_clipboard(char* out, size_t capacity, size_t* out_len) {
    if (!out_len) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_len ist NULL");
    *out_len = 0;
    if (out && capacity) out[0] = '\0';
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return nhal_status_ok();
    if (!open_clipboard(clipboard_owner())) return nhal_status_error(NHAL_ERR_BUSY, "Zwischenablage ist von einer anderen App belegt");
    nhal_status st = nhal_status_ok();
    const HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t* src = h ? (const wchar_t*)GlobalLock(h) : NULL;
    if (src) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);   /* mit Null */
        if (n > 1) {
            *out_len = (size_t)(n - 1);
            if (out && capacity) {
                char* tmp = (char*)malloc((size_t)n);
                if (!tmp) {
                    st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Zwischenablage");
                } else {
                    WideCharToMultiByte(CP_UTF8, 0, src, -1, tmp, n, NULL, NULL);
                    const size_t k = *out_len < capacity - 1 ? *out_len : capacity - 1;
                    memcpy(out, tmp, k);
                    out[k] = '\0';
                    free(tmp);
                }
            }
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
    return st;
}

static nhal_status win_relative_mouse(uint32_t id, bool enabled) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->relative = enabled;
    if (!enabled || GetForegroundWindow() == w->hwnd) lock_pointer(w, enabled);
    return nhal_status_ok();
}

static bool win_is_fullscreen(uint32_t id) {
    const w_window* w = find(id);
    return w && w->fullscreen;
}

/* Randlos über den ganzen Bildschirm des Fensters; vorher Lage und Stil merken. */
static nhal_status win_fullscreen(uint32_t id, bool enabled) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (enabled == w->fullscreen) return nhal_status_ok();
    if (enabled) {
        MONITORINFO mi = { sizeof mi };
        w->before_fs.length = sizeof w->before_fs;
        if (!GetWindowPlacement(w->hwnd, &w->before_fs) ||
            !GetMonitorInfoW(MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTOPRIMARY), &mi))
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Bildschirm des Fensters unbekannt");
        w->style_before_fs = GetWindowLongPtrW(w->hwnd, GWL_STYLE);
        w->fullscreen = true;
        SetWindowLongPtrW(w->hwnd, GWL_STYLE, (w->style_before_fs & ~(LONG_PTR)WS_OVERLAPPEDWINDOW) | WS_POPUP);
        const RECT r = mi.rcMonitor;
        SetWindowPos(w->hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED | (w->no_activate ? SWP_NOACTIVATE : 0u));
    } else {
        w->fullscreen = false;
        SetWindowLongPtrW(w->hwnd, GWL_STYLE, w->style_before_fs);
        SetWindowPlacement(w->hwnd, &w->before_fs);
        SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    return nhal_status_ok();
}

/* ── Fensterzustand ─────────────────────────────────────────────────────── */

static void apply_state(w_window* w, nhal_window_state s) {
    if (s == NHAL_WINDOW_STATE_MAXIMIZED) {
        ShowWindow(w->hwnd, SW_MAXIMIZE);
    } else if (s == NHAL_WINDOW_STATE_MINIMIZED) {
        ShowWindow(w->hwnd, w->no_activate ? SW_SHOWMINNOACTIVE : SW_MINIMIZE);
    } else {
        /* Normal heißt normal: auch ein aus dem maximierten Zustand minimiertes
         * Fenster kommt in seiner normalen Größe zurück (SW_RESTORE täte das nicht). */
        WINDOWPLACEMENT wp = { sizeof wp };
        if (GetWindowPlacement(w->hwnd, &wp)) {
            wp.flags &= ~(UINT)WPF_RESTORETOMAXIMIZED;
            wp.showCmd = w->no_activate ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL;
            SetWindowPlacement(w->hwnd, &wp);
        } else {
            ShowWindow(w->hwnd, SW_SHOWNORMAL);
        }
    }
}

static nhal_status win_set_state(uint32_t id, nhal_window_state s) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (s != NHAL_WINDOW_STATE_NORMAL && s != NHAL_WINDOW_STATE_MAXIMIZED && s != NHAL_WINDOW_STATE_MINIMIZED)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Zustand");
    if (s == NHAL_WINDOW_STATE_MAXIMIZED && !w->resizable)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Maximieren braucht NHAL_WINDOW_RESIZABLE");
    if (w->fullscreen) win_fullscreen(id, false);
    if (!IsWindowVisible(w->hwnd)) { /* versteckt: mit show(true) */
        w->has_pending = true;
        w->pending = s;
        return nhal_status_ok();
    }
    w->has_pending = false;
    apply_state(w, s);
    return nhal_status_ok();
}

static nhal_window_state win_state(uint32_t id) {
    const w_window* w = find(id);
    if (!w) return NHAL_WINDOW_STATE_NORMAL;
    if (w->has_pending) return w->pending;
    if (IsIconic(w->hwnd)) return NHAL_WINDOW_STATE_MINIMIZED;
    if (IsZoomed(w->hwnd) && !w->fullscreen) return NHAL_WINDOW_STATE_MAXIMIZED;
    return NHAL_WINDOW_STATE_NORMAL;
}

/* raise() für NHAL_WINDOW_NO_ACTIVATE: nach vorn, ohne Fokus. */
static nhal_status raise_quiet(w_window* w) {
    if (IsIconic(w->hwnd) || !IsWindowVisible(w->hwnd)) ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(w->hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return nhal_status_ok();
}

static nhal_status win_raise(uint32_t id) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (w->no_activate) return raise_quiet(w);
    if (IsIconic(w->hwnd)) ShowWindow(w->hwnd, SW_RESTORE);
    else if (!IsWindowVisible(w->hwnd)) ShowWindow(w->hwnd, SW_SHOW);
    BringWindowToTop(w->hwnd);
    SetForegroundWindow(w->hwnd); /* Windows darf das verweigern; dann blinkt die Taskleiste */
    return nhal_status_ok();
}

static nhal_status win_text_rect(uint32_t id, int32_t x, int32_t y, uint32_t cw, uint32_t ch) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->has_text_rect = true;
    w->text_x = x;
    w->text_y = y;
    w->text_w = cw;
    w->text_h = ch;
    apply_text_rect(w);
    return nhal_status_ok();
}

static nhal_status win_set_position(uint32_t id, int32_t x, int32_t y) {
    w_window* w = find(id);
    if (!w) return no_window();
    if ((x == NHAL_WINDOW_CENTERED) != (y == NHAL_WINDOW_CENTERED))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "NHAL_WINDOW_CENTERED nur für beide Werte");
    RECT r;
    GetWindowRect(w->hwnd, &r);
    int px, py;
    if (x == NHAL_WINDOW_CENTERED) {
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        const RECT a = mi.rcWork;
        px = a.left + ((a.right - a.left) - (r.right - r.left)) / 2;
        py = a.top + ((a.bottom - a.top) - (r.bottom - r.top)) / 2;
    } else { /* Punkte → Pixel mit der Skalierung des Fensters */
        px = (int)((float)x * w->scale);
        py = (int)((float)y * w->scale);
    }
    SetWindowPos(w->hwnd, NULL, px, py, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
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
    w_window* w = find(id);
    if (!w) return no_window();
    if (key <= NHAL_KEY_UNKNOWN || key >= NHAL_KEY_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Taste");
    const unsigned scan = scan_from_key(key);
    if (!scan) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Taste hat unter Windows keinen Scancode");
    win_poll(); /* ältere Ereignisse zuerst */
    key_event(w, scan, down, mods_with(mods, key, !down));
    if (!down || !w->text_input || (mods & (NHAL_MOD_CTRL | NHAL_MOD_SUPER))) return nhal_status_ok();
    const HKL layout = GetKeyboardLayout(0);
    const UINT vk = MapVirtualKeyExW(scan | ((scan & 0x100u) ? 0xE000u : 0u), MAPVK_VSC_TO_VK_EX, layout);
    if (!vk) return nhal_status_ok();
    BYTE state[256];
    memset(state, 0, sizeof state);
    if (mods & NHAL_MOD_SHIFT) state[VK_SHIFT] = state[VK_LSHIFT] = 0x80;
    if (mods & NHAL_MOD_ALT) state[VK_MENU] = state[VK_LMENU] = 0x80;
    if (mods & NHAL_MOD_CAPS_LOCK) state[VK_CAPITAL] = 0x01;
    wchar_t buf[8];
    const int n = ToUnicodeEx(vk, scan & 0xFFu, state, buf, 8, 0x4 /* Zustand nicht ändern */, layout);
    if (n > 0) push_text_utf16(w, buf, n);
    return nhal_status_ok();
}

/* ── Tastennamen ────────────────────────────────────────────────────────── */

/* Zeichen der Taste im aktuellen Layout ohne Modifikatoren (Tottasten: ihr Zeichen). */
static uint32_t w_layout_char(nhal_key key) {
    const unsigned scan = scan_from_key(key);
    if (!scan) return 0;
    const HKL layout = GetKeyboardLayout(0);
    const UINT vk = MapVirtualKeyExW(scan | ((scan & 0x100u) ? 0xE000u : 0u), MAPVK_VSC_TO_VK_EX, layout);
    if (!vk) return 0;
    BYTE state[256];
    memset(state, 0, sizeof state);
    wchar_t buf[8];
    int n = ToUnicodeEx(vk, scan & 0xFFu, state, buf, 8, 0x4 /* Zustand nicht ändern */, layout);
    if (n == 0) return 0;
    if (n < 0) n = 1; /* Tottaste: buf[0] ist ihr Zeichen */
    uint32_t c = buf[0];
    if (c >= 0xD800u && c <= 0xDBFFu && n >= 2) c = 0x10000u + ((c - 0xD800u) << 10) + ((uint32_t)buf[1] - 0xDC00u);
    return c;
}

static nhal_status win_key_name(nhal_key key, char* out, size_t capacity, size_t* out_len) {
    return nhal_key_name_common(key, w_layout_char, out, capacity, out_len);
}

typedef BOOL(WINAPI* set_dpi_ctx_fn)(HANDLE);

static nhal_status feature_init(const nhal_allocator* allocator) {
    memset(&X, 0, sizeof X);
    QueryPerformanceFrequency(&X.freq);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        const set_dpi_ctx_fn set_ctx = (set_dpi_ctx_fn)(void*)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (set_ctx) set_ctx((HANDLE)(intptr_t)-4); /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2; schon gesetzt ist auch gut */
        X.dpi_for_window = (UINT(WINAPI*)(HWND))(void*)GetProcAddress(user32, "GetDpiForWindow");
        X.adjust_for_dpi = (BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT))(void*)GetProcAddress(user32, "AdjustWindowRectExForDpi");
        X.pointer_type = (BOOL(WINAPI*)(UINT32, POINTER_INPUT_TYPE*))(void*)GetProcAddress(user32, "GetPointerType");
        X.pointer_touch = (BOOL(WINAPI*)(UINT32, POINTER_TOUCH_INFO*))(void*)GetProcAddress(user32, "GetPointerTouchInfo");
        X.pointer_pen = (BOOL(WINAPI*)(UINT32, POINTER_PEN_INFO*))(void*)GetProcAddress(user32, "GetPointerPenInfo");
    }
    return nhal_evq_init(&X.q, allocator);
}

static void feature_shutdown(void) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (X.win[i].id) win_destroy(X.win[i].id);
    }
    if (X.registered) UnregisterClassW(CLASS_NAME, X.inst);
    nhal_evq_free(&X.q);
    memset(&X, 0, sizeof X);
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
