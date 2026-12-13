/*
 * window.basic: Warteschlange (push_event, Strings, Überlauf), Fenster
 * (Größe, nativer Griff, Titel), Tasten über den Weg der Plattform
 * (inject_key mit Text), rohe Plattform-Ereignisse gegen die Tastentabelle,
 * RESIZE nach set_size, unter X11 ein Datei-Drop über XDND (der Test
 * spielt das Quellprogramm über eine zweite Verbindung) und unter Windows
 * ein Drop über WM_DROPFILES (der Test baut das HDROP wie der Explorer).
 *
 * Ohne Fensteroberfläche (node) laufen nur die Prüfungen der Warteschlange.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/window/basic.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#elif defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif
#ifdef _WIN32
#include <imm.h>
#include <shellapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "imm32.lib")
#endif
#endif
#if defined(__linux__)
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#endif

static nhal_context* g_ctx;
static const nhal_window_basic_v1* W;
static uint32_t g_win;
static int g_step, g_frames;
static bool g_finished;
static int g_rc;
static bool g_raw = true; /* rohe Plattform-Ereignisse möglich (unter Wayland nicht) */

/* Ereignisse sammeln, die ein Schritt prüft. */
enum { MAX_SEEN = 64 };
static nhal_input_event g_seen[MAX_SEEN];
static char g_seen_text[MAX_SEEN][64];
static int g_nseen;

static void collect(void) {
    W->poll_events();
    nhal_input_event e;
    while (W->next_event(&e)) {
        if (g_nseen >= MAX_SEEN) continue;
        g_seen[g_nseen] = e;
        g_seen_text[g_nseen][0] = '\0';
        if (e.type == NHAL_EVENT_TEXT_INPUT || e.type == NHAL_EVENT_TEXT_EDITING)
            strncpy(g_seen_text[g_nseen], e.text.text, sizeof g_seen_text[0] - 1);
        if (e.type == NHAL_EVENT_FILE_DROP) strncpy(g_seen_text[g_nseen], e.drop.path, sizeof g_seen_text[0] - 1);
        ++g_nseen;
    }
}

static int find_key(nhal_event_type t, nhal_key k, int from) {
    for (int i = from; i < g_nseen; ++i) {
        if (g_seen[i].type == t && g_seen[i].key.key == k) return i;
    }
    return -1;
}

static int find_text(const char* text) {
    for (int i = 0; i < g_nseen; ++i) {
        if (g_seen[i].type == NHAL_EVENT_TEXT_INPUT && strcmp(g_seen_text[i], text) == 0) return i;
    }
    return -1;
}

static void finish(void) {
    if (W && g_win) W->destroy(g_win);
    nhal_shutdown(g_ctx);
    g_rc = check_report("window_test");
    g_finished = true;
}

/* ── Warteschlange (überall) ───────────────────────────────────────────── */

static void test_queue(void) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    CHECK(W->push_event(NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    e.type = NHAL_EVENT_KEY_DOWN;
    e.key.key = NHAL_KEY_COUNT;
    CHECK(W->push_event(&e).code == NHAL_ERR_INVALID_ARGUMENT);
    memset(&e, 0, sizeof e); /* Union: key.key läge sonst auf drop.path */
    e.type = NHAL_EVENT_FILE_DROP;
    CHECK(W->push_event(&e).code == NHAL_ERR_INVALID_ARGUMENT); /* ohne Pfad */

    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_KEY_DOWN;
    e.key.key = NHAL_KEY_SPACE;
    e.key.mods = NHAL_MOD_SHIFT;
    CHECK_OK(W->push_event(&e));
    char text[16] = "grüß";
    nhal_input_event t;
    memset(&t, 0, sizeof t);
    t.type = NHAL_EVENT_TEXT_INPUT;
    t.text.text = text;
    CHECK_OK(W->push_event(&t));
    text[0] = 'X'; /* NHAL hat kopiert */

    nhal_input_event out;
    CHECK(W->next_event(&out));
    CHECK(out.type == NHAL_EVENT_KEY_DOWN && out.key.key == NHAL_KEY_SPACE && out.key.mods == NHAL_MOD_SHIFT);
    CHECK(out.synthetic && out.time > 0.0);
    CHECK(W->next_event(&out));
    CHECK(out.type == NHAL_EVENT_TEXT_INPUT && strcmp(out.text.text, "grüß") == 0);
    CHECK(!W->next_event(&out));

    /* Überlauf: neue gehen verloren und werden gezählt. */
    const uint64_t before = W->dropped_events();
    nhal_input_event m;
    memset(&m, 0, sizeof m);
    m.type = NHAL_EVENT_MOUSE_MOVE;
    int accepted = 0;
    for (unsigned i = 0; i < NHAL_WINDOW_QUEUE + 10u; ++i) accepted += W->push_event(&m).code == NHAL_OK;
    CHECK(accepted == (int)NHAL_WINDOW_QUEUE);
    CHECK(W->dropped_events() - before == 10u);
    int drained = 0;
    while (W->next_event(&out)) ++drained;
    CHECK(drained == (int)NHAL_WINDOW_QUEUE);
}

/* ── Rohe Plattform-Ereignisse gegen die Tastentabelle ─────────────────── */

static void raw_key(uint32_t native_or_index, const char* code) {
#ifdef __EMSCRIPTEN__
    (void)native_or_index;
    char js[256];
    snprintf(js, sizeof js,
             "(function(){var w=globalThis.nhalWin.wins[%u];var el=w.textInput?w.text:w.canvas;"
             "el.dispatchEvent(new KeyboardEvent('keydown',{code:'%s',key:'%s',bubbles:true}));})()",
             (unsigned)g_win, code, code);
    emscripten_run_script(js);
#elif defined(__APPLE__)
    (void)code;
    nhal_window_native n;
    if (W->native(g_win, &n).code != NHAL_OK) return;
    id view = (id)n.handle;
    id window = ((id(*)(id, SEL))objc_msgSend)(view, sel_registerName("window"));
    long number = ((long (*)(id, SEL))objc_msgSend)(window, sel_registerName("windowNumber"));
    id empty = ((id(*)(Class, SEL, const char*))objc_msgSend)(objc_getClass("NSString"),
                                                                sel_registerName("stringWithUTF8String:"), "");
    typedef struct { double x, y; } point;
    typedef id (*make_fn)(Class, SEL, unsigned long, point, unsigned long, double, long, id, id, id, signed char,
                          unsigned short);
    id ev = ((make_fn)objc_msgSend)(objc_getClass("NSEvent"),
                                    sel_registerName("keyEventWithType:location:modifierFlags:timestamp:windowNumber:"
                                                     "context:characters:charactersIgnoringModifiers:isARepeat:keyCode:"),
                                    10ul /* NSEventTypeKeyDown */, (point){ 0, 0 }, 0ul, 0.0, number, (id)0, empty,
                                    empty, (signed char)0, (unsigned short)native_or_index);
    ((void (*)(id, SEL, id))objc_msgSend)(window, sel_registerName("sendEvent:"), ev);
#elif defined(__linux__)
    (void)native_or_index;
    /* evdev-Codes (physische Position) wie im X-Server: Keycode = evdev + 8 */
    const unsigned evdev = !strcmp(code, "KeyW") ? 17u : !strcmp(code, "ArrowLeft") ? 105u : !strcmp(code, "Escape") ? 1u : 0u;
    nhal_window_native n;
    if (!evdev || W->native(g_win, &n).code != NHAL_OK || n.kind != NHAL_WINDOW_NATIVE_XLIB) return;
    const nhal_window_xlib* x = (const nhal_window_xlib*)n.handle;
    Display* dpy = (Display*)x->display;
    XKeyEvent k;
    memset(&k, 0, sizeof k);
    k.type = KeyPress;
    k.display = dpy;
    k.window = (Window)x->window;
    k.root = DefaultRootWindow(dpy);
    k.same_screen = True;
    k.keycode = evdev + 8u;
    XSendEvent(dpy, k.window, True, KeyPressMask, (XEvent*)&k);
    XFlush(dpy);
#elif defined(_WIN32)
    (void)native_or_index;
    /* Scancode (Set 1) im lParam wie von der Tastatur; 0x100 = erweitert */
    const unsigned scan = !strcmp(code, "KeyW") ? 0x11u : !strcmp(code, "ArrowLeft") ? 0x14Bu : !strcmp(code, "Escape") ? 0x01u : 0u;
    const WPARAM vk = !strcmp(code, "KeyW") ? 'W' : !strcmp(code, "ArrowLeft") ? VK_LEFT : VK_ESCAPE;
    nhal_window_native n;
    if (!scan || W->native(g_win, &n).code != NHAL_OK) return;
    PostMessageW((HWND)n.handle, WM_KEYDOWN, vk, (LPARAM)(1u | ((scan & 0xFFu) << 16) | ((scan & 0x100u) ? (1u << 24) : 0u)));
#else
    (void)native_or_index;
    (void)code;
#endif
}

/* ── Datei-Drop über WM_DROPFILES (Windows) ────────────────────────────── */

#ifdef _WIN32
/* Aufbau wie DROPFILES aus shlobj.h (ohne den COM-Unterbau einzubinden). */
typedef struct drop_files {
    DWORD pFiles;
    POINT pt;
    BOOL fNC;
    BOOL fWide;
} drop_files;

static bool windrop_start(void) {
    nhal_window_native n;
    if (W->native(g_win, &n).code != NHAL_OK) return false;
    static const wchar_t files[] = L"C:\\nhal test\\\u00e4.txt\0C:\\b\0"; /* doppelt beendet; ä als \u00e4 (MSVC ohne /utf-8) */
    HGLOBAL h = GlobalAlloc(GHND, sizeof(drop_files) + sizeof files);
    if (!h) return false;
    drop_files* d = (drop_files*)GlobalLock(h);
    d->pFiles = sizeof(drop_files);
    d->pt.x = 10;
    d->pt.y = 20;
    d->fWide = TRUE;
    memcpy((char*)d + sizeof(drop_files), files, sizeof files);
    GlobalUnlock(h);
    if (!PostMessageW((HWND)n.handle, WM_DROPFILES, (WPARAM)h, 0)) { /* DragFinish gibt h frei */
        GlobalFree(h);
        return false;
    }
    return true;
}

static void step_windrop(void) {
    collect();
    int got = 0;
    for (int i = 0; i < g_nseen; ++i) {
        const nhal_input_event* e = &g_seen[i];
        if (e->type != NHAL_EVENT_FILE_DROP) continue;
        CHECK(e->window == g_win && e->drop.count == 2 && e->drop.index == (uint32_t)got);
        CHECK(e->drop.x > 0.0f && e->drop.y > 0.0f);
        CHECK(strcmp(g_seen_text[i], got == 0 ? "C:/nhal test/ä.txt" : "C:/b") == 0);
        ++got;
    }
    if (got < 2 && ++g_frames < 200) return;
    CHECK(got == 2);
    printf("window_test: %d Dateien über WM_DROPFILES abgelegt\n", got);
    finish();
}
#endif

/* ── Datei-Drop über XDND (X11): der Test ist das Quellprogramm ─────────── */

#if defined(__linux__)
static Display* g_src;
static Window g_srcwin, g_target;
static int g_dnd_state; /* 0 = wartet auf Status, 1 = Drop geschickt, 2 = fertig */
static bool g_dnd_accepted, g_dnd_finished_ok;
static const char g_uris[] = "# Liste\r\nfile:///tmp/nhal%20a.txt\r\nfile://localhost/tmp/b\r\nhttps://example.org/x\r\n";

static Atom src_atom(const char* name) { return XInternAtom(g_src, name, False); }

static void xdnd_send(const char* type, long l1, long l2, long l3, long l4) {
    XClientMessageEvent m;
    memset(&m, 0, sizeof m);
    m.type = ClientMessage;
    m.display = g_src;
    m.window = g_target;
    m.message_type = src_atom(type);
    m.format = 32;
    m.data.l[0] = (long)g_srcwin;
    m.data.l[1] = l1;
    m.data.l[2] = l2;
    m.data.l[3] = l3;
    m.data.l[4] = l4;
    XSendEvent(g_src, g_target, False, NoEventMask, (XEvent*)&m);
    XFlush(g_src);
}

static bool xdnd_start(void) {
    nhal_window_native n;
    if (W->native(g_win, &n).code != NHAL_OK || n.kind != NHAL_WINDOW_NATIVE_XLIB) return false;
    g_target = (Window)((const nhal_window_xlib*)n.handle)->window;
    g_src = XOpenDisplay(NULL);
    if (!g_src) return false;
    const Window root = DefaultRootWindow(g_src);
    g_srcwin = XCreateSimpleWindow(g_src, root, 0, 0, 1, 1, 0, 0, 0);
    XSetSelectionOwner(g_src, src_atom("XdndSelection"), g_srcwin, CurrentTime);
    Atom type;
    int format;
    unsigned long count = 0, after = 0;
    unsigned char* data = NULL;
    const bool aware = XGetWindowProperty(g_src, g_target, src_atom("XdndAware"), 0, 1, False, XA_ATOM, &type, &format,
                                          &count, &after, &data) == Success &&
                       data && count == 1 && ((const long*)data)[0] >= 5;
    if (data) XFree(data);
    CHECK(aware);
    int rx = 0, ry = 0;
    Window child;
    XTranslateCoordinates(g_src, g_target, root, 10, 20, &rx, &ry, &child);
    xdnd_send("XdndEnter", 5L << 24, (long)src_atom("text/uri-list"), 0, 0);
    xdnd_send("XdndPosition", 0, ((long)rx << 16) | (long)ry, CurrentTime, (long)src_atom("XdndActionCopy"));
    return true;
}

static void xdnd_pump(void) {
    while (XPending(g_src)) {
        XEvent ev;
        XNextEvent(g_src, &ev);
        if (ev.type == ClientMessage && ev.xclient.message_type == src_atom("XdndStatus") && g_dnd_state == 0) {
            g_dnd_accepted = (ev.xclient.data.l[1] & 1) && (Atom)ev.xclient.data.l[4] == src_atom("XdndActionCopy");
            xdnd_send("XdndDrop", 0, CurrentTime, 0, 0);
            g_dnd_state = 1;
        } else if (ev.type == ClientMessage && ev.xclient.message_type == src_atom("XdndFinished")) {
            g_dnd_finished_ok = (ev.xclient.data.l[1] & 1) != 0;
            g_dnd_state = 2;
        } else if (ev.type == SelectionRequest) {
            const XSelectionRequestEvent* r = &ev.xselectionrequest;
            XSelectionEvent a;
            memset(&a, 0, sizeof a);
            a.type = SelectionNotify;
            a.display = g_src;
            a.requestor = r->requestor;
            a.selection = r->selection;
            a.target = r->target;
            a.time = r->time;
            a.property = None;
            if (r->target == src_atom("text/uri-list")) {
                XChangeProperty(g_src, r->requestor, r->property, r->target, 8, PropModeReplace,
                                (const unsigned char*)g_uris, (int)(sizeof g_uris - 1));
                a.property = r->property;
            }
            XSendEvent(g_src, r->requestor, False, NoEventMask, (XEvent*)&a);
            XFlush(g_src);
        }
    }
}

static void step_xdnd(void) {
    xdnd_pump();
    collect();
    int first = -1, second = -1;
    for (int i = 0; i < g_nseen; ++i) {
        if (g_seen[i].type != NHAL_EVENT_FILE_DROP) continue;
        if (first < 0) first = i;
        else if (second < 0) second = i;
    }
    if ((g_dnd_state < 2 || second < 0) && ++g_frames < 300) return;
    CHECK(g_dnd_accepted && g_dnd_finished_ok);
    CHECK(first >= 0 && second > first);
    if (first >= 0 && second > first) {
        const nhal_drop_event* a = &g_seen[first].drop;
        const nhal_drop_event* b = &g_seen[second].drop;
        CHECK(g_seen[first].window == g_win);
        CHECK(strcmp(g_seen_text[first], "/tmp/nhal a.txt") == 0 && strcmp(g_seen_text[second], "/tmp/b") == 0);
        CHECK(a->index == 0 && b->index == 1 && a->count == 2 && b->count == 2);
        CHECK(a->x == 10.0f && a->y == 20.0f);
    }
    printf("window_test: Datei-Drop über XDND (zwei Pfade, Kommentar und fremdes Schema übersprungen)\n");
    XDestroyWindow(g_src, g_srcwin);
    XCloseDisplay(g_src);
    g_src = NULL;
    finish();
}
#endif

/* ── Schritte ──────────────────────────────────────────────────────────── */

/* Zeiger fangen, Vollbild, Lage: ohne Fokus (verstecktes Fenster) fängt nichts wirklich. */
/* Kandidatenfenster der Eingabemethode: Lage setzen; auf macOS und Windows auch zurücklesen. */
#if defined(__APPLE__)
typedef struct { double x, y, w, h; } t_rect;
typedef struct { unsigned long location, length; } t_range;
static t_rect first_rect(void) {
    nhal_window_native n;
    W->native(g_win, &n);
    return ((t_rect(*)(id, SEL, t_range, void*))objc_msgSend)((id)n.handle, sel_registerName("firstRectForCharacterRange:actualRange:"),
                                                                (t_range){ 0, 0 }, NULL);
}
#endif

static void test_text_rect(void) {
    CHECK(nhal_window_has_text_rect(W));
    if (!nhal_window_has_text_rect(W)) return;
    CHECK(W->set_text_input_rect(9999, 0, 0, 1, 1).code == NHAL_ERR_NOT_FOUND);
    CHECK_OK(W->set_text_input_rect(g_win, 10, 20, 2, 16));
#if defined(__APPLE__)
    const t_rect a = first_rect();
    CHECK_OK(W->set_text_input_rect(g_win, 40, 70, 2, 16));
    const t_rect b = first_rect();
    /* Bildschirm: y wächst nach oben, also 50 Punkte tiefer = y kleiner. */
    CHECK(b.x - a.x == 30.0 && a.y - b.y == 50.0 && b.w == 2.0 && b.h == 16.0);
    printf("window_test: Kandidatenfenster folgt dem Textcursor (macOS, um 30/50 Punkte verschoben)\n");
#elif defined(_WIN32)
    CHECK_OK(W->set_text_input_rect(g_win, 40, 70, 2, 16));
    nhal_window_native n;
    W->native(g_win, &n);
    nhal_window_size sz;
    W->size(g_win, &sz);
    const HIMC imc = ImmGetContext((HWND)n.handle);
    if (imc) {
        CANDIDATEFORM c;
        memset(&c, 0, sizeof c);
        CHECK(ImmGetCandidateWindow(imc, 0, &c));
        const LONG x = (LONG)(40.0f * sz.scale + 0.5f), y = (LONG)(70.0f * sz.scale + 0.5f);
        CHECK(c.dwStyle == CFS_EXCLUDE && c.rcArea.left == x && c.rcArea.top == y);
        ImmReleaseContext((HWND)n.handle, imc);
        printf("window_test: Kandidatenfenster bei %ld/%ld Pixeln gesetzt (Windows)\n", (long)x, (long)y);
    } else {
        printf("window_test: keine Eingabemethode – Kandidatenfenster nur gesetzt\n");
    }
#else
    CHECK_OK(W->set_text_input_rect(g_win, 40, 70, 0, 0));
    printf("window_test: Kandidatenfenster gesetzt\n");
#endif
}

/* Zeigerformen und Zwischenablage. Der Text, der vorher in der Ablage stand, kommt danach zurück. */
static void test_clipboard_cursor(void) {
    CHECK(nhal_window_has_clipboard(W));
    if (!nhal_window_has_clipboard(W)) return;
    CHECK(W->set_cursor(9999, NHAL_CURSOR_HAND).code == NHAL_ERR_NOT_FOUND);
    CHECK(W->set_cursor(g_win, NHAL_CURSOR_COUNT).code == NHAL_ERR_INVALID_ARGUMENT);
    for (int c = 0; c < (int)NHAL_CURSOR_COUNT; ++c) CHECK_OK(W->set_cursor(g_win, (nhal_window_cursor)c));
    CHECK_OK(W->set_cursor(g_win, NHAL_CURSOR_ARROW));

    size_t n = 0;
    CHECK(W->clipboard_text(NULL, 0, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    char* old = NULL;
    size_t old_n = 0;
    if (W->clipboard_text(NULL, 0, &old_n).code == NHAL_OK && old_n) {
        old = (char*)malloc(old_n + 1);
        if (old) W->clipboard_text(old, old_n + 1, &old_n);
    }
    const char* t = "Zwischenablage: \xc3\xa4\xc3\xb6\xc3\xbc \xe2\x82\xac";   /* äöü € */
    const nhal_status st = W->set_clipboard_text(t);
    if (st.code == NHAL_ERR_UNSUPPORTED || st.code == NHAL_ERR_UNAVAILABLE) {
        printf("window_test: Zwischenablage hier nicht da (%s)\n", st.reason);
        free(old);
        return;
    }
    CHECK_OK(st);
    CHECK_OK(W->clipboard_text(NULL, 0, &n));
    CHECK(n == strlen(t));
    char buf[64];
    CHECK_OK(W->clipboard_text(buf, sizeof buf, &n));
    CHECK(strcmp(buf, t) == 0);
    char small[8];
    CHECK_OK(W->clipboard_text(small, sizeof small, &n));
    CHECK(n == strlen(t) && strlen(small) == 7 && memcmp(small, t, 7) == 0);
    CHECK_OK(W->set_clipboard_text(""));
    CHECK_OK(W->clipboard_text(buf, sizeof buf, &n));
    CHECK(n == 0 && buf[0] == '\0');
    W->set_clipboard_text(old);
    free(old);
    printf("window_test: Zwischenablage hin und zurück (UTF-8, gekürzt, leer), %d Zeigerformen\n", (int)NHAL_CURSOR_COUNT);
}

static void test_control(void) {
    CHECK(nhal_window_has_control(W));
    if (!nhal_window_has_control(W)) return;
    CHECK(W->set_relative_mouse(9999, true).code == NHAL_ERR_NOT_FOUND);
    CHECK(W->set_fullscreen(9999, true).code == NHAL_ERR_NOT_FOUND);
    CHECK(W->raise(9999).code == NHAL_ERR_NOT_FOUND);
    CHECK(W->set_position(9999, 0, 0).code == NHAL_ERR_NOT_FOUND);
    CHECK(!W->fullscreen(9999));
    CHECK(!W->fullscreen(g_win));
    const nhal_status on = W->set_relative_mouse(g_win, true);
    CHECK(on.code == NHAL_OK || on.code == NHAL_ERR_UNSUPPORTED);
    CHECK_OK(W->set_relative_mouse(g_win, false));
    const nhal_status pos = W->set_position(g_win, 40, 50);
    CHECK(pos.code == NHAL_OK || pos.code == NHAL_ERR_UNSUPPORTED);
    const nhal_status mid = W->set_position(g_win, NHAL_WINDOW_CENTERED, NHAL_WINDOW_CENTERED);
    CHECK(mid.code == NHAL_OK || mid.code == NHAL_ERR_UNSUPPORTED);
    if (mid.code == NHAL_OK) CHECK(W->set_position(g_win, NHAL_WINDOW_CENTERED, 7).code == NHAL_ERR_INVALID_ARGUMENT);
    printf("window_test: Zeiger fangen %s, Lage %s\n", on.code ? "nicht verfügbar" : "an und aus",
           pos.code ? "vom System bestimmt" : "gesetzt und zentriert");
#if defined(__APPLE__) || defined(_WIN32)
    /* Vollbild wirkt hier sofort (macOS ohne Spaces) und kehrt zum alten Rahmen zurück. */
    nhal_window_size fs;
    CHECK_OK(W->set_fullscreen(g_win, true));
    CHECK(W->fullscreen(g_win));
    CHECK_OK(W->size(g_win, &fs));
    CHECK(fs.width > 320 && fs.height > 200);
    const uint32_t fw = fs.width, fh = fs.height;
    CHECK_OK(W->set_fullscreen(g_win, true)); /* doppelt: nichts passiert */
    CHECK_OK(W->set_fullscreen(g_win, false));
    CHECK(!W->fullscreen(g_win));
    CHECK_OK(W->size(g_win, &fs));
    CHECK(fs.width == 320 && fs.height == 200);
    printf("window_test: Vollbild %u×%u und zurück auf %u×%u\n", fw, fh, fs.width, fs.height);
#endif
    /* Fenster, das keinen Fokus nimmt: anlegen, zeigen, nach vorn, weg. */
    uint32_t quiet = 0;
    const nhal_window_desc qd = { "NHAL-Hintergrund", 160, 100, NHAL_WINDOW_NO_ACTIVATE | NHAL_WINDOW_BORDERLESS, NULL };
    CHECK_OK(W->create(&qd, &quiet));
    if (quiet) {
        CHECK_OK(W->show(quiet, true));
        CHECK_OK(W->raise(quiet));
        W->destroy(quiet);
    }
}

/* Kurz warten und dabei Ereignisse holen, bis das Fenster den Zustand meldet (Animationen). */
static bool reach_state(uint32_t win, nhal_window_state want) {
    for (int i = 0; i < 500; ++i) {
        W->poll_events();
        if (W->state(win) == want) return true;
#if defined(_WIN32)
        Sleep(10);
#elif !defined(__EMSCRIPTEN__)
        usleep(10000);
#endif
    }
    return W->state(win) == want;
}

static const char* state_name(nhal_window_state s) {
    return s == NHAL_WINDOW_STATE_MAXIMIZED ? "maximiert" : s == NHAL_WINDOW_STATE_MINIMIZED ? "minimiert" : "normal";
}

static void test_state(void) {
    CHECK(nhal_window_has_state(W));
    if (!nhal_window_has_state(W)) return;
    CHECK(W->set_state(9999, NHAL_WINDOW_STATE_NORMAL).code == NHAL_ERR_NOT_FOUND);
    CHECK(W->set_state(g_win, (nhal_window_state)7).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(W->state(g_win) == NHAL_WINDOW_STATE_NORMAL);
#ifdef __EMSCRIPTEN__
    CHECK(W->set_state(g_win, NHAL_WINDOW_STATE_MAXIMIZED).code == NHAL_ERR_UNSUPPORTED);
    CHECK_OK(W->set_state(g_win, NHAL_WINDOW_STATE_NORMAL));
    printf("window_test: Fensterzustand im Browser nur normal\n");
#else
    /* Verstecktes Fenster: der Wunsch gilt bis show(true). */
    CHECK_OK(W->set_state(g_win, NHAL_WINDOW_STATE_MAXIMIZED));
    CHECK(W->state(g_win) == NHAL_WINDOW_STATE_MAXIMIZED);
    CHECK_OK(W->set_state(g_win, NHAL_WINDOW_STATE_NORMAL));
    CHECK(W->state(g_win) == NHAL_WINDOW_STATE_NORMAL);

    /* Ohne RESIZABLE kein Maximieren. */
    uint32_t fixed = 0;
    const nhal_window_desc fd = { "NHAL-fest", 160, 100, NHAL_WINDOW_HIDDEN, NULL };
    CHECK_OK(W->create(&fd, &fixed));
    if (fixed) {
        CHECK(W->set_state(fixed, NHAL_WINDOW_STATE_MAXIMIZED).code == NHAL_ERR_UNSUPPORTED);
        W->destroy(fixed);
    }

    /* Sichtbares Fenster ohne Fokus: maximieren, zurück, minimieren, zurück. */
    uint32_t sw = 0;
    const nhal_window_desc sd = { "NHAL-Zustand", 240, 160, NHAL_WINDOW_RESIZABLE | NHAL_WINDOW_NO_ACTIVATE, NULL };
    CHECK_OK(W->create(&sd, &sw));
    if (!sw) return;
    reach_state(sw, NHAL_WINDOW_STATE_NORMAL);
    nhal_window_size sz;
    CHECK_OK(W->set_state(sw, NHAL_WINDOW_STATE_MAXIMIZED));
    const bool got_max = reach_state(sw, NHAL_WINDOW_STATE_MAXIMIZED);
    W->size(sw, &sz);
    const uint32_t mw = sz.width, mh = sz.height;
    CHECK_OK(W->set_state(sw, NHAL_WINDOW_STATE_NORMAL));
    const bool got_normal = reach_state(sw, NHAL_WINDOW_STATE_NORMAL);
    W->size(sw, &sz);
    const uint32_t nw = sz.width, nh = sz.height;
    CHECK_OK(W->set_state(sw, NHAL_WINDOW_STATE_MINIMIZED));
    const bool got_min = reach_state(sw, NHAL_WINDOW_STATE_MINIMIZED);
    const nhal_status back = W->set_state(sw, NHAL_WINDOW_STATE_NORMAL);
    const bool got_back = back.code == NHAL_OK && reach_state(sw, NHAL_WINDOW_STATE_NORMAL);
#if defined(__APPLE__) || defined(_WIN32)
    CHECK(got_max && mw > 240 && mh > 160);
    CHECK(got_normal && nw == 240 && nh == 160);
    CHECK(got_min);
    CHECK_OK(back);
    CHECK(got_back);
    printf("window_test: maximiert %u×%u, wiederhergestellt %u×%u, minimiert und zurück\n", mw, mh, nw, nh);
#else
    /* X11 ohne Fenstermanager bzw. Wayland: das System entscheidet; gemeldet wird, was ankam. */
    CHECK(back.code == NHAL_OK || back.code == NHAL_ERR_UNSUPPORTED);
    printf("window_test: Zustand angefordert – maximiert %s (%u×%u), normal %s (%u×%u), minimiert %s, zurück %s\n",
           got_max ? "ja" : "nein", mw, mh, got_normal ? "ja" : "nein", nw, nh, got_min ? "ja" : "nein",
           got_back ? "ja" : back.code ? "nur durch den Nutzer" : "nein");
#endif
    (void)got_max, (void)got_normal, (void)got_min, (void)got_back, (void)mw, (void)mh, (void)nw, (void)nh;
    printf("window_test: Zustand am Ende %s\n", state_name(W->state(sw)));
    W->destroy(sw);
#endif
}

static void test_key_name(void) {
    CHECK(nhal_window_has_key_name(W));
    if (!nhal_window_has_key_name(W)) return;
    char buf[32];
    size_t n = 0;
    CHECK(W->key_name(NHAL_KEY_UNKNOWN, buf, sizeof buf, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(W->key_name(NHAL_KEY_COUNT, buf, sizeof buf, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(W->key_name(NHAL_KEY_A, buf, 0, &n).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(W->key_name(NHAL_KEY_F5, buf, sizeof buf, &n));
    CHECK(strcmp(buf, "F5") == 0 && n == 2);
    CHECK_OK(W->key_name(NHAL_KEY_KP_7, buf, sizeof buf, &n));
    CHECK(strcmp(buf, "Keypad 7") == 0);
    CHECK_OK(W->key_name(NHAL_KEY_ENTER, buf, sizeof buf, NULL));
    CHECK(strcmp(buf, "Enter") == 0);
    CHECK_OK(W->key_name(NHAL_KEY_F12, NULL, 0, &n));
    CHECK(n == 3);
    char small[5];
    CHECK_OK(W->key_name(NHAL_KEY_PAGE_DOWN, small, sizeof small, &n));
    CHECK(strcmp(small, "Page") == 0 && n == 9);
    /* Zeichentasten: ein Zeichen aus dem aktuellen Layout, nie leer. */
    for (int k = NHAL_KEY_A; k <= NHAL_KEY_9; ++k) {
        CHECK_OK(W->key_name((nhal_key)k, buf, sizeof buf, &n));
        CHECK(n >= 1 && n <= 4);
    }
    char y[8], z[8], semi[8], minus[8], grave[8];
    W->key_name(NHAL_KEY_Y, y, sizeof y, NULL);
    W->key_name(NHAL_KEY_Z, z, sizeof z, NULL);
    W->key_name(NHAL_KEY_SEMICOLON, semi, sizeof semi, NULL);
    W->key_name(NHAL_KEY_MINUS, minus, sizeof minus, NULL);
    W->key_name(NHAL_KEY_GRAVE, grave, sizeof grave, NULL);
    CHECK(y[0] && z[0] && semi[0] && minus[0] && grave[0]);
    printf("window_test: Tastennamen – feste Namen, Kürzung; Layout: Y=%s Z=%s ;=%s -=%s `=%s\n", y, z, semi, minus, grave);
}

static void step_setup(void) {
    const nhal_window_desc d = { "NHAL-Fenstertest", 320, 200, NHAL_WINDOW_RESIZABLE | NHAL_WINDOW_HIDDEN, NULL };
    const nhal_status s = W->create(&d, &g_win);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("window_test: keine Fensteroberfläche – %s\n", s.reason);
        finish();
        return;
    }
    CHECK_OK(s);
    if (!g_win) {
        finish();
        return;
    }
    nhal_window_size sz;
    CHECK_OK(W->size(g_win, &sz));
    CHECK(sz.width == 320 && sz.height == 200 && sz.scale >= 1.0f);
    nhal_window_native n;
    CHECK_OK(W->native(g_win, &n));
    CHECK(n.handle != NULL);
#ifdef __EMSCRIPTEN__
    CHECK(n.kind == NHAL_WINDOW_NATIVE_CANVAS);
#elif defined(__linux__)
    CHECK(n.kind == NHAL_WINDOW_NATIVE_XLIB || n.kind == NHAL_WINDOW_NATIVE_WAYLAND);
    g_raw = n.kind == NHAL_WINDOW_NATIVE_XLIB; /* ein Wayland-Client kann sich keine Eingaben schicken */
    printf("window_test: Linux über %s\n", g_raw ? "X11" : "Wayland");
#elif defined(_WIN32)
    CHECK(n.kind == NHAL_WINDOW_NATIVE_HWND);
#else
    CHECK(n.kind == NHAL_WINDOW_NATIVE_NSVIEW);
#endif
    CHECK_OK(W->set_title(g_win, "NHAL – Titel"));
    CHECK(W->size(9999, &sz).code == NHAL_ERR_NOT_FOUND);
    test_control();
    test_text_rect();
    test_clipboard_cursor();
    test_state();
    test_key_name();

    /* Tasten über den Weg der Plattform, mit Text. */
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_W, true, 0));
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_W, false, 0));
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_A, true, NHAL_MOD_SHIFT));
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_A, false, NHAL_MOD_SHIFT));
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_LEFT_SHIFT, true, 0));
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_LEFT_SHIFT, false, 0));
    CHECK_OK(W->text_input(g_win, false));
    CHECK_OK(W->inject_key(g_win, NHAL_KEY_Z, true, 0)); /* ohne Text */
    CHECK_OK(W->text_input(g_win, true));

    /* Rohe Ereignisse: macOS keyCode bzw. KeyboardEvent.code. */
    raw_key(0x0D, "KeyW");       /* → W */
    raw_key(0x7B, "ArrowLeft");  /* → LEFT */
    raw_key(0x35, "Escape");     /* → ESCAPE */
    g_step = 1;
}

static void step_check_keys(void) {
    collect();
    /* Rohe Ereignisse können über den Fenster-Server laufen (X11): kurz auf das letzte warten. */
    if (g_raw && find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_ESCAPE, 0) < 0 && ++g_frames < 100) return;
    const int wd = find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_W, 0);
    const int wu = find_key(NHAL_EVENT_KEY_UP, NHAL_KEY_W, 0);
    CHECK(wd >= 0 && wu > wd);
    if (wd >= 0) CHECK(g_seen[wd].window == g_win && !g_seen[wd].synthetic && g_seen[wd].key.mods == 0);
    CHECK(find_text("w") > wd);
    const int ad = find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_A, 0);
    CHECK(ad >= 0 && (g_seen[ad].key.mods & NHAL_MOD_SHIFT));
    CHECK(find_text("A") > ad);
    const int sd = find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_LEFT_SHIFT, 0);
    CHECK(sd >= 0 && find_key(NHAL_EVENT_KEY_UP, NHAL_KEY_LEFT_SHIFT, sd) > sd);
    CHECK(find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_Z, 0) >= 0);
    CHECK(find_text("z") < 0); /* text_input war aus */
    if (g_raw) {
        const int raw = find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_W, wu > 0 ? wu : 0);
        CHECK(raw > wu);
        CHECK(find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_LEFT, 0) >= 0);
        CHECK(find_key(NHAL_EVENT_KEY_DOWN, NHAL_KEY_ESCAPE, 0) >= 0);
    }
    printf("window_test: %d Ereignisse aus Tasten geprüft\n", g_nseen);

    g_nseen = 0;
    CHECK_OK(W->set_size(g_win, 400, 300));
    g_step = 2;
    g_frames = 0;
}

static void step_wait_resize(void) {
    collect();
    for (int i = 0; i < g_nseen; ++i) {
        const nhal_input_event* e = &g_seen[i];
        if (e->type == NHAL_EVENT_WINDOW_RESIZE && e->window == g_win && e->resize.width == 400 &&
            e->resize.height == 300) {
            CHECK(e->resize.pixel_width >= 400 && e->resize.scale >= 1.0f);
            nhal_window_size sz;
            CHECK_OK(W->size(g_win, &sz));
            CHECK(sz.width == 400 && sz.height == 300);
            printf("window_test: RESIZE auf 400×300 angekommen\n");
#ifdef _WIN32
            if (windrop_start()) {
                g_nseen = 0;
                g_frames = 0;
                g_step = 4;
                return;
            }
#endif
#if defined(__linux__)
            if (g_raw && xdnd_start()) {
                g_nseen = 0;
                g_frames = 0;
                g_step = 3;
                return;
            }
#endif
            finish();
            return;
        }
    }
    if (++g_frames > 300) {
        fprintf(stderr, "window_test: kein RESIZE nach set_size\n");
        ++g_failures;
        finish();
    }
}

static void frame(void) {
    if (g_finished) return;
    switch (g_step) {
    case 0: step_setup(); break;
    case 1: step_check_keys(); break;
#if defined(__linux__)
    case 3: step_xdnd(); break;
#endif
#ifdef _WIN32
    case 4: step_windrop(); break;
#endif
    default: step_wait_resize(); break;
    }
}

/* Schleife über window.basic run(): frame, dann kurz auf Ereignisse warten. */
static int g_done_calls;

static bool loop_frame(void* user) {
    CHECK(user == &g_done_calls);
    frame();
    if (!g_finished) W->wait_events(2);
    return !g_finished;
}

static void loop_done(void* user) {
    CHECK(user == &g_done_calls);
    ++g_done_calls;
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_WINDOW_BASIC, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &g_ctx));
    W = nhal_get_window_basic_v1(g_ctx);
    if (!W) return check_report("window_test");
    test_queue();
    CHECK(W->run(NULL, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(W->run(loop_frame, loop_done, &g_done_calls));
#ifndef __EMSCRIPTEN__
    /* Nativ kehrt run() erst nach dem letzten Bild und done zurück. */
    if (g_done_calls != 1) {
        fprintf(stderr, "window_test: done %d-mal statt einmal\n", g_done_calls);
        return 1;
    }
#endif
    return g_rc;
}
