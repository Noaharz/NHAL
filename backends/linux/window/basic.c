/*
 * window.basic – Linux: wählt beim Start zwischen Wayland und X11.
 *
 *   NHAL_WINDOW_BACKEND=wayland|x11  erzwingt eines;
 *   sonst Wayland, wenn WAYLAND_DISPLAY gesetzt und ein Compositor erreichbar
 *   ist, sonst X11.
 * Die Tabelle leitet jeden Aufruf an das gewählte Backend weiter.
 */
#include "linux/window/backends.h"
#include "common/window/run.h"

#include <stdlib.h>
#include <string.h>

static const nhal_window_basic_v1* B;

static nhal_status f_create(const nhal_window_desc* d, uint32_t* out) { return B->create(d, out); }
static void f_destroy(uint32_t w) { B->destroy(w); }
static nhal_status f_show(uint32_t w, bool v) { return B->show(w, v); }
static nhal_status f_set_title(uint32_t w, const char* t) { return B->set_title(w, t); }
static nhal_status f_set_size(uint32_t w, uint32_t x, uint32_t y) { return B->set_size(w, x, y); }
static nhal_status f_size(uint32_t w, nhal_window_size* o) { return B->size(w, o); }
static nhal_status f_native(uint32_t w, nhal_window_native* o) { return B->native(w, o); }
static bool f_focused(uint32_t w) { return B->focused(w); }
static void f_poll(void) { B->poll_events(); }
static bool f_wait(uint32_t ms) { return B->wait_events(ms); }
static bool f_next(nhal_input_event* o) { return B->next_event(o); }
static uint64_t f_dropped(void) { return B->dropped_events(); }
static nhal_status f_text(uint32_t w, bool e) { return B->text_input(w, e); }
static nhal_status f_cursor(uint32_t w, bool v) { return B->set_cursor_visible(w, v); }
static nhal_status f_push(const nhal_input_event* e) { return B->push_event(e); }
static nhal_status f_inject(uint32_t w, nhal_key k, bool d, uint32_t m) { return B->inject_key(w, k, d, m); }

static nhal_status f_relative(uint32_t w, bool e) { return B->set_relative_mouse(w, e); }
static nhal_status f_fullscreen(uint32_t w, bool e) { return B->set_fullscreen(w, e); }
static bool f_is_fullscreen(uint32_t w) { return B->fullscreen(w); }
static nhal_status f_raise(uint32_t w) { return B->raise(w); }
static nhal_status f_position(uint32_t w, int32_t x, int32_t y) { return B->set_position(w, x, y); }
static nhal_status f_text_rect(uint32_t w, int32_t x, int32_t y, uint32_t cw, uint32_t ch) {
    return B->set_text_input_rect(w, x, y, cw, ch);
}
static nhal_status f_set_cursor(uint32_t w, nhal_window_cursor c) { return B->set_cursor(w, c); }
static nhal_status f_set_clipboard(const char* t) { return B->set_clipboard_text(t); }
static nhal_status f_clipboard(char* o, size_t cap, size_t* n) { return B->clipboard_text(o, cap, n); }
static nhal_status f_set_state(uint32_t w, nhal_window_state s) { return B->set_state(w, s); }
static nhal_window_state f_state(uint32_t w) { return B->state(w); }
static nhal_status f_key_name(nhal_key k, char* o, size_t cap, size_t* n) { return B->key_name(k, o, cap, n); }

static bool want_wayland(void) {
    const char* force = getenv("NHAL_WINDOW_BACKEND");
    if (force && !strcmp(force, "x11")) return false;
    if (force && !strcmp(force, "wayland")) return true;
    const char* wd = getenv("WAYLAND_DISPLAY");
    return wd && wd[0] && nhal_linux_wayland_available();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    if (want_wayland()) {
        B = &nhal_linux_wayland_window;
        return nhal_linux_wayland_init(allocator);
    }
    B = &nhal_linux_x11_window;
    return nhal_linux_x11_init(allocator);
}

static void feature_shutdown(void) {
    if (B == &nhal_linux_wayland_window) nhal_linux_wayland_shutdown();
    else if (B) nhal_linux_x11_shutdown();
    B = NULL;
}

static const nhal_window_basic_v1 table = {
    sizeof(nhal_window_basic_v1),
    f_create, f_destroy, f_show, f_set_title, f_set_size, f_size, f_native, f_focused,
    f_poll, f_wait, f_next, f_dropped,
    f_text, f_cursor,
    f_push, f_inject,
    nhal_window_run_loop,
    f_relative, f_fullscreen, f_is_fullscreen, f_raise, f_position, f_text_rect,
    f_set_cursor, f_set_clipboard, f_clipboard,
    f_set_state, f_state,
    f_key_name,
};

const nhal_feature_impl nhal_impl_window_basic = { 1u, feature_init, feature_shutdown, &table };
