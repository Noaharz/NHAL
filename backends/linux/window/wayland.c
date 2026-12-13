/*
 * window.basic – Linux unter Wayland (xdg-shell, xkbcommon, wayland-cursor).
 *
 * Wird gewählt, wenn WAYLAND_DISPLAY gesetzt ist (oder NHAL_WINDOW_BACKEND=
 * wayland); sonst gilt das X11-Backend. Siehe backends/linux/window/basic.c.
 *
 * Die Protokolle xdg-shell, xdg-decoration, text-input-v3 und tablet-v2
 * (nur die genutzten Teile, jeweils Version 1) stehen unten als Tabellen im Code; der Build braucht
 * dafür weder wayland-scanner noch Protokolldateien.
 *
 * Unterschiede, die NHAL beschreibt statt versteckt:
 *   - HIDDEN bzw. show(false): Das Fenster verliert seine Rolle und ist damit
 *     nicht sichtbar. Rendern mit vsync in ein unsichtbares Fenster kann je
 *     nach Treiber warten, bis es wieder sichtbar ist.
 *   - Fensterrahmen: zeichnet der Compositor sie (xdg-decoration, z. B. KDE,
 *     Sway, weston), gilt das; sonst (GNOME) lädt NHAL zur Laufzeit libdecor
 *     (libdecor-0.so.0), falls installiert, und lässt sie dort zeichnen.
 *     Ohne libdecor bleibt das Fenster auf GNOME ohne Rahmen.
 *     NHAL_WAYLAND_LIBDECOR=1 erzwingt libdecor, =0 schaltet es ab.
 *   - set_size: Die Größe legt unter Wayland der Client fest; NHAL meldet sie
 *     sofort als RESIZE. Der Compositor kann sie später überschreiben.
 *   - inject_key: Ein Client kann sich unter Wayland keine Eingaben schicken.
 *     NHAL schickt die Taste durch dieselbe Übersetzung (xkbcommon) wie echte
 *     Tasten; ohne Tastatur des Compositors mit der Standardbelegung aus der
 *     Umgebung (XKB_DEFAULT_LAYOUT usw.).
 *   - Tastenwiederholung macht der Client selbst (Rate und Verzögerung vom
 *     Compositor); sie kommt aus poll_events/wait_events.
 *   - HiDPI: Mit HIGH_DPI gilt der größte Skalierungsfaktor der Ausgaben, auf
 *     denen das Fenster liegt (ganzzahlig); Pixel = Punkte × scale.
 *   - Datei-Drops über wl_data_device (text/uri-list, nur lokale Dateien);
 *     NHAL liest die Liste beim Ablegen und wartet dafür höchstens eine
 *     Sekunde auf das Quellprogramm.
 *   - Touch über wl_touch: id ist die Finger-Nummer des Compositors,
 *     pressure immer 1.
 *   - Eingabemethoden über text-input-v3, wenn der Compositor es anbietet:
 *     fertiger Text als TEXT_INPUT, Komposition als TEXT_EDITING (Cursor
 *     und Markierung in Bytes); text_input(false) schaltet die Methode ab.
 *     Tasten, die die Methode nicht nimmt, kommen wie gewohnt mit Text aus
 *     xkbcommon.
 *   - Stifte über tablet-v2: PEN mit Druck, Neigung, Radierer und Tasten;
 *     wie auf dem Mac kommen dazu Mausereignisse (Spitze = linke Taste),
 *     weil Wayland Stifte nicht zusätzlich als Zeiger meldet.
 * Threads: alle Aufrufe aus einem Thread.
 */
#define _GNU_SOURCE

#include "linux/window/backends.h"
#include "common/window/key_name.h"
#include "common/window/queue.h"
#include "common/window/run.h"
#include "common/window/uri_list.h"

#include <linux/input-event-codes.h>
#include <poll.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_WINDOWS 16u
#define MAX_OUTPUTS 8u
#define MAX_TOUCHES 16u
#define MAX_TOOLS 8u
#define MAX_DROP_BYTES (1u << 20)

/* ── xdg-shell / xdg-decoration (Version 1) ───────────────────────────── */

struct xdg_wm_base;
struct xdg_surface;
struct xdg_toplevel;
struct zxdg_decoration_manager_v1;
struct zxdg_toplevel_decoration_v1;

static const struct wl_interface xdg_wm_base_interface;
static const struct wl_interface xdg_positioner_interface;
static const struct wl_interface xdg_surface_interface;
static const struct wl_interface xdg_toplevel_interface;
static const struct wl_interface xdg_popup_interface;
static const struct wl_interface zxdg_decoration_manager_v1_interface;
static const struct wl_interface zxdg_toplevel_decoration_v1_interface;
static const struct wl_interface zwp_text_input_manager_v3_interface;
static const struct wl_interface zwp_text_input_v3_interface;

static const struct wl_interface* xdg_types[] = {
    NULL, NULL, NULL, NULL,
    &xdg_positioner_interface,                                           /* 4: create_positioner */
    &xdg_surface_interface, &wl_surface_interface,                       /* 5: get_xdg_surface */
    &xdg_toplevel_interface,                                             /* 7: get_toplevel */
    &xdg_popup_interface, &xdg_surface_interface, &xdg_positioner_interface, /* 8: get_popup */
    &xdg_toplevel_interface,                                             /* 11: set_parent */
    &wl_seat_interface, NULL, NULL, NULL,                                /* 12: show_window_menu */
    &wl_seat_interface, NULL,                                            /* 16: move */
    &wl_seat_interface, NULL, NULL,                                      /* 18: resize */
    &wl_output_interface,                                                /* 21: set_fullscreen */
    &zxdg_toplevel_decoration_v1_interface, &xdg_toplevel_interface,     /* 22: get_toplevel_decoration */
    &zwp_text_input_v3_interface, &wl_seat_interface,                    /* 24: get_text_input */
    &wl_surface_interface,                                               /* 26: enter, leave */
};

static const struct wl_message xdg_wm_base_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "create_positioner", "n", xdg_types + 4 },
    { "get_xdg_surface", "no", xdg_types + 5 },
    { "pong", "u", xdg_types + 0 },
};
static const struct wl_message xdg_wm_base_events[] = { { "ping", "u", xdg_types + 0 } };
static const struct wl_interface xdg_wm_base_interface = { "xdg_wm_base", 1, 4, xdg_wm_base_requests, 1, xdg_wm_base_events };

static const struct wl_message xdg_destroy_only[] = { { "destroy", "", xdg_types + 0 } };
static const struct wl_interface xdg_positioner_interface = { "xdg_positioner", 1, 1, xdg_destroy_only, 0, NULL };
static const struct wl_interface xdg_popup_interface = { "xdg_popup", 1, 1, xdg_destroy_only, 0, NULL };

static const struct wl_message xdg_surface_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "get_toplevel", "n", xdg_types + 7 },
    { "get_popup", "n?oo", xdg_types + 8 },
    { "set_window_geometry", "iiii", xdg_types + 0 },
    { "ack_configure", "u", xdg_types + 0 },
};
static const struct wl_message xdg_surface_events[] = { { "configure", "u", xdg_types + 0 } };
static const struct wl_interface xdg_surface_interface = { "xdg_surface", 1, 5, xdg_surface_requests, 1, xdg_surface_events };

static const struct wl_message xdg_toplevel_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "set_parent", "?o", xdg_types + 11 },
    { "set_title", "s", xdg_types + 0 },
    { "set_app_id", "s", xdg_types + 0 },
    { "show_window_menu", "ouii", xdg_types + 12 },
    { "move", "ou", xdg_types + 16 },
    { "resize", "ouu", xdg_types + 18 },
    { "set_max_size", "ii", xdg_types + 0 },
    { "set_min_size", "ii", xdg_types + 0 },
    { "set_maximized", "", xdg_types + 0 },
    { "unset_maximized", "", xdg_types + 0 },
    { "set_fullscreen", "?o", xdg_types + 21 },
    { "unset_fullscreen", "", xdg_types + 0 },
    { "set_minimized", "", xdg_types + 0 },
};
static const struct wl_message xdg_toplevel_events[] = {
    { "configure", "iia", xdg_types + 0 },
    { "close", "", xdg_types + 0 },
};
static const struct wl_interface xdg_toplevel_interface = { "xdg_toplevel", 1, 14, xdg_toplevel_requests, 2, xdg_toplevel_events };

static const struct wl_message deco_manager_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "get_toplevel_decoration", "no", xdg_types + 22 },
};
static const struct wl_interface zxdg_decoration_manager_v1_interface = {
    "zxdg_decoration_manager_v1", 1, 2, deco_manager_requests, 0, NULL
};
static const struct wl_message deco_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "set_mode", "u", xdg_types + 0 },
    { "unset_mode", "", xdg_types + 0 },
};
static const struct wl_message deco_events[] = { { "configure", "u", xdg_types + 0 } };
static const struct wl_interface zxdg_toplevel_decoration_v1_interface = {
    "zxdg_toplevel_decoration_v1", 1, 3, deco_requests, 1, deco_events
};

static const struct wl_message ti_manager_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "get_text_input", "no", xdg_types + 24 },
};
static const struct wl_interface zwp_text_input_manager_v3_interface = {
    "zwp_text_input_manager_v3", 1, 2, ti_manager_requests, 0, NULL
};
static const struct wl_message ti_requests[] = {
    { "destroy", "", xdg_types + 0 },
    { "enable", "", xdg_types + 0 },
    { "disable", "", xdg_types + 0 },
    { "set_surrounding_text", "sii", xdg_types + 0 },
    { "set_text_change_cause", "u", xdg_types + 0 },
    { "set_content_type", "uu", xdg_types + 0 },
    { "set_cursor_rectangle", "iiii", xdg_types + 0 },
    { "commit", "", xdg_types + 0 },
};
static const struct wl_message ti_events[] = {
    { "enter", "o", xdg_types + 26 },
    { "leave", "o", xdg_types + 26 },
    { "preedit_string", "?sii", xdg_types + 0 },
    { "commit_string", "?s", xdg_types + 0 },
    { "delete_surrounding_text", "uu", xdg_types + 0 },
    { "done", "u", xdg_types + 0 },
};
static const struct wl_interface zwp_text_input_v3_interface = {
    "zwp_text_input_v3", 1, 8, ti_requests, 6, ti_events
};

/* tablet-v2: alle Ereignisse müssen beschrieben sein, auch von Objekten, die
 * NHAL nicht auswertet (Tabletts, Pads), weil der Compositor sie anlegt. */
static const struct wl_interface zwp_tablet_manager_v2_interface;
static const struct wl_interface zwp_tablet_seat_v2_interface;
static const struct wl_interface zwp_tablet_v2_interface;
static const struct wl_interface zwp_tablet_tool_v2_interface;
static const struct wl_interface zwp_tablet_pad_v2_interface;
static const struct wl_interface zwp_tablet_pad_group_v2_interface;
static const struct wl_interface zwp_tablet_pad_ring_v2_interface;
static const struct wl_interface zwp_tablet_pad_strip_v2_interface;

static const struct wl_interface* tablet_types[] = {
    NULL, NULL, NULL, NULL,
    &zwp_tablet_seat_v2_interface, &wl_seat_interface,          /* 4: get_tablet_seat */
    &zwp_tablet_v2_interface,                                   /* 6: tablet_added */
    &zwp_tablet_tool_v2_interface,                              /* 7: tool_added */
    &zwp_tablet_pad_v2_interface,                               /* 8: pad_added */
    NULL, &wl_surface_interface, NULL, NULL,                    /* 9: set_cursor */
    NULL, &zwp_tablet_v2_interface, &wl_surface_interface,      /* 13: proximity_in, pad enter */
    &zwp_tablet_pad_group_v2_interface,                         /* 16: group */
    NULL, &wl_surface_interface,                                /* 17: pad leave */
    &zwp_tablet_pad_ring_v2_interface,                          /* 19: ring */
    &zwp_tablet_pad_strip_v2_interface,                         /* 20: strip */
};
static const struct wl_message tablet_destroy_first[] = { { "destroy", "", tablet_types + 0 } };

static const struct wl_message tablet_manager_requests[] = {
    { "get_tablet_seat", "no", tablet_types + 4 },
    { "destroy", "", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_manager_v2_interface = {
    "zwp_tablet_manager_v2", 1, 2, tablet_manager_requests, 0, NULL
};
static const struct wl_message tablet_seat_events[] = {
    { "tablet_added", "n", tablet_types + 6 },
    { "tool_added", "n", tablet_types + 7 },
    { "pad_added", "n", tablet_types + 8 },
};
static const struct wl_interface zwp_tablet_seat_v2_interface = {
    "zwp_tablet_seat_v2", 1, 1, tablet_destroy_first, 3, tablet_seat_events
};
static const struct wl_message tablet_events[] = {
    { "name", "s", tablet_types + 0 }, { "id", "uu", tablet_types + 0 }, { "path", "s", tablet_types + 0 },
    { "done", "", tablet_types + 0 },  { "removed", "", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_v2_interface = { "zwp_tablet_v2", 1, 1, tablet_destroy_first, 5, tablet_events };
static const struct wl_message tool_requests[] = {
    { "set_cursor", "u?oii", tablet_types + 9 },
    { "destroy", "", tablet_types + 0 },
};
static const struct wl_message tool_events[] = {
    { "type", "u", tablet_types + 0 },
    { "hardware_serial", "uu", tablet_types + 0 },
    { "hardware_id_wacom", "uu", tablet_types + 0 },
    { "capability", "u", tablet_types + 0 },
    { "done", "", tablet_types + 0 },
    { "removed", "", tablet_types + 0 },
    { "proximity_in", "uoo", tablet_types + 13 },
    { "proximity_out", "", tablet_types + 0 },
    { "down", "u", tablet_types + 0 },
    { "up", "", tablet_types + 0 },
    { "motion", "ff", tablet_types + 0 },
    { "pressure", "u", tablet_types + 0 },
    { "distance", "u", tablet_types + 0 },
    { "tilt", "ff", tablet_types + 0 },
    { "rotation", "f", tablet_types + 0 },
    { "slider", "i", tablet_types + 0 },
    { "wheel", "fi", tablet_types + 0 },
    { "button", "uuu", tablet_types + 0 },
    { "frame", "u", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_tool_v2_interface = {
    "zwp_tablet_tool_v2", 1, 2, tool_requests, 19, tool_events
};
static const struct wl_message pad_requests[] = {
    { "set_feedback", "usu", tablet_types + 0 },
    { "destroy", "", tablet_types + 0 },
};
static const struct wl_message pad_events[] = {
    { "group", "n", tablet_types + 16 },   { "path", "s", tablet_types + 0 },
    { "buttons", "u", tablet_types + 0 },  { "done", "", tablet_types + 0 },
    { "button", "uuu", tablet_types + 0 }, { "enter", "uoo", tablet_types + 13 },
    { "leave", "uo", tablet_types + 17 },  { "removed", "", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_pad_v2_interface = { "zwp_tablet_pad_v2", 1, 2, pad_requests, 8, pad_events };
static const struct wl_message group_events[] = {
    { "buttons", "a", tablet_types + 0 }, { "ring", "n", tablet_types + 19 }, { "strip", "n", tablet_types + 20 },
    { "modes", "u", tablet_types + 0 },   { "done", "", tablet_types + 0 },   { "mode_switch", "uuu", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_pad_group_v2_interface = {
    "zwp_tablet_pad_group_v2", 1, 1, tablet_destroy_first, 6, group_events
};
static const struct wl_message ring_strip_requests[] = {
    { "set_feedback", "su", tablet_types + 0 },
    { "destroy", "", tablet_types + 0 },
};
static const struct wl_message ring_events[] = {
    { "source", "u", tablet_types + 0 }, { "angle", "f", tablet_types + 0 },
    { "stop", "", tablet_types + 0 },    { "frame", "u", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_pad_ring_v2_interface = {
    "zwp_tablet_pad_ring_v2", 1, 2, ring_strip_requests, 4, ring_events
};
static const struct wl_message strip_events[] = {
    { "source", "u", tablet_types + 0 }, { "position", "u", tablet_types + 0 },
    { "stop", "", tablet_types + 0 },    { "frame", "u", tablet_types + 0 },
};
static const struct wl_interface zwp_tablet_pad_strip_v2_interface = {
    "zwp_tablet_pad_strip_v2", 1, 2, ring_strip_requests, 4, strip_events
};

/* ── relative-pointer-v1 und pointer-constraints-v1 (Zeiger fangen) ──── */

struct zwp_relative_pointer_manager_v1;
struct zwp_relative_pointer_v1;
struct zwp_pointer_constraints_v1;
struct zwp_locked_pointer_v1;

static const struct wl_interface zwp_relative_pointer_v1_interface;
static const struct wl_interface zwp_locked_pointer_v1_interface;
static const struct wl_interface zwp_confined_pointer_v1_interface;

static const struct wl_interface* ptr_types[] = {
    NULL, NULL, NULL, NULL, NULL, NULL,                                    /* 0: einfache Argumente */
    &zwp_relative_pointer_v1_interface, &wl_pointer_interface,             /* 6: get_relative_pointer */
    &zwp_locked_pointer_v1_interface, &wl_surface_interface, &wl_pointer_interface, &wl_region_interface, NULL,
    /* 8: lock_pointer */
    &zwp_confined_pointer_v1_interface, &wl_surface_interface, &wl_pointer_interface, &wl_region_interface, NULL,
    /* 13: confine_pointer */
    &wl_region_interface, /* 18: set_region */
};
static const struct wl_message rel_mgr_requests[] = {
    { "destroy", "", ptr_types + 0 },
    { "get_relative_pointer", "no", ptr_types + 6 },
};
static const struct wl_interface zwp_relative_pointer_manager_v1_interface = {
    "zwp_relative_pointer_manager_v1", 1, 2, rel_mgr_requests, 0, NULL
};
static const struct wl_message rel_requests[] = { { "destroy", "", ptr_types + 0 } };
static const struct wl_message rel_events[] = { { "relative_motion", "uuffff", ptr_types + 0 } };
static const struct wl_interface zwp_relative_pointer_v1_interface = {
    "zwp_relative_pointer_v1", 1, 1, rel_requests, 1, rel_events
};
static const struct wl_message constraints_requests[] = {
    { "destroy", "", ptr_types + 0 },
    { "lock_pointer", "noo?ou", ptr_types + 8 },
    { "confine_pointer", "noo?ou", ptr_types + 13 },
};
static const struct wl_interface zwp_pointer_constraints_v1_interface = {
    "zwp_pointer_constraints_v1", 1, 3, constraints_requests, 0, NULL
};
static const struct wl_message locked_requests[] = {
    { "destroy", "", ptr_types + 0 },
    { "set_cursor_position_hint", "ff", ptr_types + 0 },
    { "set_region", "?o", ptr_types + 18 },
};
static const struct wl_message locked_events[] = { { "locked", "", ptr_types + 0 }, { "unlocked", "", ptr_types + 0 } };
static const struct wl_interface zwp_locked_pointer_v1_interface = {
    "zwp_locked_pointer_v1", 1, 3, locked_requests, 2, locked_events
};
static const struct wl_message confined_requests[] = { { "destroy", "", ptr_types + 0 }, { "set_region", "?o", ptr_types + 18 } };
static const struct wl_message confined_events[] = { { "confined", "", ptr_types + 0 }, { "unconfined", "", ptr_types + 0 } };
static const struct wl_interface zwp_confined_pointer_v1_interface = {
    "zwp_confined_pointer_v1", 1, 2, confined_requests, 2, confined_events
};
struct rel_listener {
    void (*motion)(void*, struct zwp_relative_pointer_v1*, uint32_t, uint32_t, wl_fixed_t, wl_fixed_t, wl_fixed_t, wl_fixed_t);
};
struct locked_listener {
    void (*locked)(void*, struct zwp_locked_pointer_v1*);
    void (*unlocked)(void*, struct zwp_locked_pointer_v1*);
};

/* Aufrufe wie aus wayland-scanner. */
static void req_destroy(void* proxy) {
    wl_proxy_marshal_flags((struct wl_proxy*)proxy, 0, NULL, wl_proxy_get_version((struct wl_proxy*)proxy),
                           WL_MARSHAL_FLAG_DESTROY);
}
static void* req_new(void* proxy, uint32_t opcode, const struct wl_interface* iface, void* arg) {
    return wl_proxy_marshal_flags((struct wl_proxy*)proxy, opcode, iface, wl_proxy_get_version((struct wl_proxy*)proxy),
                                  0, NULL, arg);
}

struct xdg_wm_base_listener { void (*ping)(void*, struct xdg_wm_base*, uint32_t); };
struct xdg_surface_listener { void (*configure)(void*, struct xdg_surface*, uint32_t); };
struct xdg_toplevel_listener {
    void (*configure)(void*, struct xdg_toplevel*, int32_t, int32_t, struct wl_array*);
    void (*close)(void*, struct xdg_toplevel*);
};
struct deco_listener { void (*configure)(void*, struct zxdg_toplevel_decoration_v1*, uint32_t); };
struct zwp_tablet_manager_v2;
struct zwp_tablet_seat_v2;
struct zwp_tablet_v2;
struct zwp_tablet_tool_v2;
struct tablet_seat_listener {
    void (*tablet_added)(void*, struct zwp_tablet_seat_v2*, struct zwp_tablet_v2*);
    void (*tool_added)(void*, struct zwp_tablet_seat_v2*, struct zwp_tablet_tool_v2*);
    void (*pad_added)(void*, struct zwp_tablet_seat_v2*, struct wl_proxy*);
};
struct tool_listener {
    void (*type)(void*, struct zwp_tablet_tool_v2*, uint32_t);
    void (*hardware_serial)(void*, struct zwp_tablet_tool_v2*, uint32_t, uint32_t);
    void (*hardware_id_wacom)(void*, struct zwp_tablet_tool_v2*, uint32_t, uint32_t);
    void (*capability)(void*, struct zwp_tablet_tool_v2*, uint32_t);
    void (*done)(void*, struct zwp_tablet_tool_v2*);
    void (*removed)(void*, struct zwp_tablet_tool_v2*);
    void (*proximity_in)(void*, struct zwp_tablet_tool_v2*, uint32_t, struct zwp_tablet_v2*, struct wl_surface*);
    void (*proximity_out)(void*, struct zwp_tablet_tool_v2*);
    void (*down)(void*, struct zwp_tablet_tool_v2*, uint32_t);
    void (*up)(void*, struct zwp_tablet_tool_v2*);
    void (*motion)(void*, struct zwp_tablet_tool_v2*, wl_fixed_t, wl_fixed_t);
    void (*pressure)(void*, struct zwp_tablet_tool_v2*, uint32_t);
    void (*distance)(void*, struct zwp_tablet_tool_v2*, uint32_t);
    void (*tilt)(void*, struct zwp_tablet_tool_v2*, wl_fixed_t, wl_fixed_t);
    void (*rotation)(void*, struct zwp_tablet_tool_v2*, wl_fixed_t);
    void (*slider)(void*, struct zwp_tablet_tool_v2*, int32_t);
    void (*wheel)(void*, struct zwp_tablet_tool_v2*, wl_fixed_t, int32_t);
    void (*button)(void*, struct zwp_tablet_tool_v2*, uint32_t, uint32_t, uint32_t);
    void (*frame)(void*, struct zwp_tablet_tool_v2*, uint32_t);
};
struct zwp_text_input_manager_v3;
struct zwp_text_input_v3;
struct ti_listener {
    void (*enter)(void*, struct zwp_text_input_v3*, struct wl_surface*);
    void (*leave)(void*, struct zwp_text_input_v3*, struct wl_surface*);
    void (*preedit_string)(void*, struct zwp_text_input_v3*, const char*, int32_t, int32_t);
    void (*commit_string)(void*, struct zwp_text_input_v3*, const char*);
    void (*delete_surrounding_text)(void*, struct zwp_text_input_v3*, uint32_t, uint32_t);
    void (*done)(void*, struct zwp_text_input_v3*, uint32_t);
};

/* ── Zustand ───────────────────────────────────────────────────────────── */

typedef struct w_window {
    uint32_t id;
    struct wl_surface* surface;
    struct xdg_surface* xs;
    struct xdg_toplevel* top;
    struct zxdg_toplevel_decoration_v1* deco;
    struct libdecor_frame* frame; /* statt xs/top, wenn libdecor den Rahmen zeichnet */
    uint32_t width, height; /* Punkte */
    int32_t scale;
    uint32_t outputs; /* Bit i: liegt auf L.out[i] */
    bool high_dpi, resizable, borderless, configured, visible;
    bool focused, text_input, cursor_hidden;
    nhal_window_cursor cursor; /* set_cursor: Name im Zeiger-Thema */
    bool relative, locked, fullscreen; /* Zeiger fangen gewünscht / gerade gefangen; Vollbild gewünscht */
    bool has_text_rect;                /* set_text_input_rect gerufen */
    bool maximized;                    /* laut Compositor (configure) */
    uint32_t normal_w, normal_h;       /* Größe vor dem Maximieren (für configure mit 0×0) */
    bool minimized;                    /* angefordert; xdg-shell meldet es nicht zurück */
    bool has_pending;                  /* set_state bei verstecktem Fenster: gilt mit show(true) */
    nhal_window_state pending;
    int32_t text_rect[4];              /* x, y, w, h in Punkten (Oberflächen-Koordinaten) */
    char title[256];
    float mx, my;
    uint32_t buttons, last_button, clicks;
    double last_click;
    float last_cx, last_cy;
    nhal_window_wayland native;
} w_window;

static struct {
    struct wl_display* dpy;
    struct wl_registry* reg;
    struct wl_compositor* comp;
    struct xdg_wm_base* wm;
    struct zxdg_decoration_manager_v1* deco_mgr;
    struct wl_seat* seat;
    struct wl_shm* shm;
    struct wl_pointer* pointer;
    struct wl_keyboard* kbd;
    struct wl_touch* touch;
    struct {
        int32_t id;
        uint32_t window; /* 0 = frei */
        float x, y;
    } fingers[MAX_TOUCHES];
    struct wl_data_device_manager* ddm;
    struct wl_data_device* ddev;
    struct wl_data_offer* new_offer; /* zuletzt angekündigt, mit new_uris */
    bool new_uris;
    struct wl_data_offer* dnd_offer;
    bool dnd_uris;
    uint32_t dnd_window;
    float dnd_x, dnd_y;
    struct wl_data_offer* sel_offer;
    struct zwp_tablet_manager_v2* tab_mgr;
    struct zwp_tablet_seat_v2* tab_seat;
    struct {
        struct zwp_tablet_tool_v2* proxy; /* NULL = frei */
        uint64_t id;
        bool eraser, contact, in;
        bool down, up, moved;            /* seit dem letzten frame */
        uint32_t window, buttons, serial;
        float x, y, pressure, tilt_x, tilt_y;
    } tools[MAX_TOOLS];
    uint64_t next_tool_id;
    struct zwp_relative_pointer_manager_v1* rel_mgr;
    struct zwp_relative_pointer_v1* rel;
    struct zwp_pointer_constraints_v1* constraints;
    struct zwp_locked_pointer_v1* lock; /* höchstens ein Fenster fängt den Zeiger */
    uint32_t lock_window;
    struct zwp_text_input_manager_v3* ti_mgr;
    struct zwp_text_input_v3* ti;
    uint32_t ti_window;   /* Fenster mit dem Fokus der Eingabemethode */
    bool ti_enabled;
    char ti_preedit[NHAL_EVQ_STR];
    int32_t ti_cursor_begin, ti_cursor_end;
    bool ti_has_preedit, ti_shown; /* ti_shown: zuletzt gemeldete Komposition war nicht leer */
    char* ti_commit;
    struct {
        struct wl_output* o;
        uint32_t name;
        int32_t scale;
    } out[MAX_OUTPUTS];
    struct wl_cursor_theme* theme;
    struct wl_surface* cursor_surface;
    uint32_t pointer_serial;
    w_window* pointer_win;
    w_window* kbd_win;
    struct xkb_context* xkb;
    struct xkb_keymap* keymap;
    struct xkb_state* state;
    int32_t rate, delay; /* Wiederholung: Zeichen/s, ms */
    uint32_t repeat_key; /* evdev-Code, 0 = keine */
    double repeat_next;
    w_window win[MAX_WINDOWS];
    uint32_t next_id;
    nhal_evq q;
} L;

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static w_window* find(uint32_t id) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (id && L.win[i].id == id) return &L.win[i];
    }
    return NULL;
}

static w_window* find_surface(struct wl_surface* s) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (L.win[i].id && L.win[i].surface == s) return &L.win[i];
    }
    return NULL;
}

static nhal_status no_window(void) { return nhal_status_error(NHAL_ERR_NOT_FOUND, "Unbekanntes Fenster"); }

static void push_simple(w_window* w, nhal_event_type t) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = t;
    e.window = w ? w->id : 0;
    e.time = now_seconds();
    nhal_evq_push(&L.q, &e);
}

static void push_resize(w_window* w) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_WINDOW_RESIZE;
    e.window = w->id;
    e.time = now_seconds();
    const uint32_t s = (uint32_t)w->scale;
    e.resize = (nhal_resize_event){ w->width, w->height, w->width * s, w->height * s, (float)w->scale };
    nhal_evq_push(&L.q, &e);
}

/* ── Ausgaben und Skalierung ───────────────────────────────────────────── */

static void update_scale(w_window* w) {
    int32_t s = 1;
    if (w->high_dpi) {
        for (uint32_t i = 0; i < MAX_OUTPUTS; ++i) {
            if ((w->outputs & (1u << i)) && L.out[i].o && L.out[i].scale > s) s = L.out[i].scale;
        }
    }
    if (s == w->scale) return;
    w->scale = s;
    wl_surface_set_buffer_scale(w->surface, s);
    push_resize(w);
}

static void out_geometry(void* d, struct wl_output* o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub,
                         const char* make, const char* model, int32_t tr) {
    (void)d, (void)o, (void)x, (void)y, (void)pw, (void)ph, (void)sub, (void)make, (void)model, (void)tr;
}
static void out_mode(void* d, struct wl_output* o, uint32_t f, int32_t w, int32_t h, int32_t r) {
    (void)d, (void)o, (void)f, (void)w, (void)h, (void)r;
}
static void out_done(void* d, struct wl_output* o) {
    (void)d, (void)o;
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (L.win[i].id) update_scale(&L.win[i]);
    }
}
static void out_scale(void* d, struct wl_output* o, int32_t factor) {
    (void)o;
    L.out[(uintptr_t)d].scale = factor > 0 ? factor : 1;
}
static const struct wl_output_listener output_listener = { .geometry = out_geometry, .mode = out_mode, .done = out_done, .scale = out_scale };

static int output_index(struct wl_output* o) {
    for (uint32_t i = 0; i < MAX_OUTPUTS; ++i) {
        if (L.out[i].o == o) return (int)i;
    }
    return -1;
}

static void surf_enter(void* d, struct wl_surface* s, struct wl_output* o) {
    (void)s;
    w_window* w = find((uint32_t)(uintptr_t)d);
    const int i = output_index(o);
    if (!w || i < 0) return;
    w->outputs |= 1u << i;
    update_scale(w);
}
static void surf_leave(void* d, struct wl_surface* s, struct wl_output* o) {
    (void)s;
    w_window* w = find((uint32_t)(uintptr_t)d);
    const int i = output_index(o);
    if (!w || i < 0) return;
    w->outputs &= ~(1u << i);
    update_scale(w);
}
static const struct wl_surface_listener surface_listener = { .enter = surf_enter, .leave = surf_leave };

/* ── xdg-Rolle ─────────────────────────────────────────────────────────── */

static void wm_ping(void* d, struct xdg_wm_base* wm, uint32_t serial) {
    (void)d;
    wl_proxy_marshal_flags((struct wl_proxy*)wm, 3, NULL, wl_proxy_get_version((struct wl_proxy*)wm), 0, serial);
}
static const struct xdg_wm_base_listener wm_listener = { wm_ping };

static void xs_configure(void* d, struct xdg_surface* xs, uint32_t serial) {
    w_window* w = find((uint32_t)(uintptr_t)d);
    wl_proxy_marshal_flags((struct wl_proxy*)xs, 4, NULL, wl_proxy_get_version((struct wl_proxy*)xs), 0, serial);
    if (!w) return;
    /* Nach jedem ack ein commit: erst dann gilt der neue Zustand (z. B. maximiert) beim Compositor. */
    wl_surface_commit(w->surface);
    w->configured = true;
}
static const struct xdg_surface_listener xs_listener = { xs_configure };

static void top_configure(void* d, struct xdg_toplevel* t, int32_t width, int32_t height, struct wl_array* states) {
    (void)t;
    w_window* w = find((uint32_t)(uintptr_t)d);
    if (!w) return;
    bool max = false;
    const uint32_t* st = (const uint32_t*)states->data;
    for (size_t i = 0; st && i < states->size / sizeof *st; ++i) max = max || st[i] == 1u; /* XDG_TOPLEVEL_STATE_MAXIMIZED */
    if (max && !w->maximized) {
        w->normal_w = w->width;
        w->normal_h = w->height;
    }
    const bool restored = !max && w->maximized;
    w->maximized = max;
    if ((width <= 0 || height <= 0) && restored && w->resizable && w->normal_w && w->normal_h &&
        (w->normal_w != w->width || w->normal_h != w->height)) {
        w->width = w->normal_w; /* 0 = Größe wählt der Client: die von vor dem Maximieren */
        w->height = w->normal_h;
        push_resize(w);
        return;
    }
    if (width <= 0 || height <= 0) return; /* 0 = Größe wählt der Client */
    if ((uint32_t)width == w->width && (uint32_t)height == w->height) return;
    if (!w->resizable) return;
    w->width = (uint32_t)width;
    w->height = (uint32_t)height;
    push_resize(w);
}
static void top_close(void* d, struct xdg_toplevel* t) {
    (void)t;
    w_window* w = find((uint32_t)(uintptr_t)d);
    if (w) push_simple(w, NHAL_EVENT_WINDOW_CLOSE);
}
static const struct xdg_toplevel_listener top_listener = { top_configure, top_close };

static void deco_configure(void* d, struct zxdg_toplevel_decoration_v1* x, uint32_t mode) { (void)d, (void)x, (void)mode; }
static const struct deco_listener deco_listener_ = { deco_configure };

/* ── libdecor (zur Laufzeit geladen) ───────────────────────────────────── */

struct libdecor;
struct libdecor_frame;
struct libdecor_configuration;
struct libdecor_state;
struct libdecor_interface {
    void (*error)(struct libdecor*, int, const char*);
    void (*reserved[10])(void);
};
struct libdecor_frame_interface {
    void (*configure)(struct libdecor_frame*, struct libdecor_configuration*, void*);
    void (*close)(struct libdecor_frame*, void*);
    void (*commit)(struct libdecor_frame*, void*);
    void (*dismiss_popup)(struct libdecor_frame*, const char*, void*);
    void (*reserved[10])(void);
};
#define LIBDECOR_ACTION_RESIZE (1 << 1)

static struct {
    void* lib;
    struct libdecor* ctx;
    struct libdecor* (*new_)(struct wl_display*, struct libdecor_interface*);
    void (*unref)(struct libdecor*);
    int (*dispatch)(struct libdecor*, int);
    struct libdecor_frame* (*decorate)(struct libdecor*, struct wl_surface*, struct libdecor_frame_interface*, void*);
    void (*frame_unref)(struct libdecor_frame*);
    void (*set_title)(struct libdecor_frame*, const char*);
    void (*set_app_id)(struct libdecor_frame*, const char*);
    void (*map)(struct libdecor_frame*);
    void (*set_min)(struct libdecor_frame*, int, int);
    void (*set_max)(struct libdecor_frame*, int, int);
    void (*unset_caps)(struct libdecor_frame*, int);
    void (*set_caps)(struct libdecor_frame*, int);
    bool (*content_size)(struct libdecor_configuration*, struct libdecor_frame*, int*, int*);
    struct libdecor_state* (*state_new)(int, int);
    void (*state_free)(struct libdecor_state*);
    void (*commit)(struct libdecor_frame*, struct libdecor_state*, struct libdecor_configuration*);
    void (*set_fullscreen)(struct libdecor_frame*, struct wl_output*); /* optional */
    void (*unset_fullscreen)(struct libdecor_frame*);
    void (*set_maximized)(struct libdecor_frame*); /* optional */
    void (*unset_maximized)(struct libdecor_frame*);
    void (*set_minimized)(struct libdecor_frame*);
    bool (*window_state)(struct libdecor_configuration*, int*); /* enum libdecor_window_state */
} D;

static void decor_error(struct libdecor* c, int code, const char* msg) {
    (void)c, (void)code;
    fprintf(stderr, "NHAL: libdecor – %s\n", msg ? msg : "");
}
static struct libdecor_interface decor_iface = { decor_error, { NULL } };

/* libdecor laden, wenn der Compositor keine Rahmen zeichnet (oder erzwungen). */
static void load_libdecor(void) {
    const char* env = getenv("NHAL_WAYLAND_LIBDECOR");
    if (env && env[0] == '0') return;
    if (L.deco_mgr && !(env && env[0] == '1')) return;
    D.lib = dlopen("libdecor-0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!D.lib) return;
    bool ok = true;
#define DECOR_SYM(field, name)                                         \
    do {                                                               \
        *(void**)(&D.field) = dlsym(D.lib, name);                      \
        ok = ok && D.field != NULL;                                    \
    } while (0)
    DECOR_SYM(new_, "libdecor_new");
    DECOR_SYM(unref, "libdecor_unref");
    DECOR_SYM(dispatch, "libdecor_dispatch");
    DECOR_SYM(decorate, "libdecor_decorate");
    DECOR_SYM(frame_unref, "libdecor_frame_unref");
    DECOR_SYM(set_title, "libdecor_frame_set_title");
    DECOR_SYM(set_app_id, "libdecor_frame_set_app_id");
    DECOR_SYM(map, "libdecor_frame_map");
    DECOR_SYM(set_min, "libdecor_frame_set_min_content_size");
    DECOR_SYM(set_max, "libdecor_frame_set_max_content_size");
    DECOR_SYM(unset_caps, "libdecor_frame_unset_capabilities");
    DECOR_SYM(set_caps, "libdecor_frame_set_capabilities");
    DECOR_SYM(content_size, "libdecor_configuration_get_content_size");
    DECOR_SYM(state_new, "libdecor_state_new");
    DECOR_SYM(state_free, "libdecor_state_free");
    DECOR_SYM(commit, "libdecor_frame_commit");
#undef DECOR_SYM
    *(void**)(&D.set_fullscreen) = dlsym(D.lib, "libdecor_frame_set_fullscreen");
    *(void**)(&D.unset_fullscreen) = dlsym(D.lib, "libdecor_frame_unset_fullscreen");
    *(void**)(&D.set_maximized) = dlsym(D.lib, "libdecor_frame_set_maximized");
    *(void**)(&D.unset_maximized) = dlsym(D.lib, "libdecor_frame_unset_maximized");
    *(void**)(&D.set_minimized) = dlsym(D.lib, "libdecor_frame_set_minimized");
    *(void**)(&D.window_state) = dlsym(D.lib, "libdecor_configuration_get_window_state");
    if (ok) D.ctx = D.new_(L.dpy, &decor_iface);
    if (!D.ctx) {
        dlclose(D.lib);
        memset(&D, 0, sizeof D);
    }
}

static void decor_commit_size(w_window* w, struct libdecor_configuration* c) {
    struct libdecor_state* st = D.state_new((int)w->width, (int)w->height);
    if (!st) return;
    D.commit(w->frame, st, c);
    D.state_free(st);
}
static void decor_configure(struct libdecor_frame* f, struct libdecor_configuration* c, void* d) {
    (void)f;
    w_window* w = find((uint32_t)(uintptr_t)d);
    if (!w) return;
    int ws = 0;
    bool restored = false;
    if (D.window_state && D.window_state(c, &ws)) {
        const bool max = (ws & (1 << 1)) != 0; /* LIBDECOR_WINDOW_STATE_MAXIMIZED */
        if (max && !w->maximized) {
            w->normal_w = w->width;
            w->normal_h = w->height;
        }
        restored = !max && w->maximized;
        w->maximized = max;
    }
    int cw = 0, ch = 0;
    if (restored && w->resizable && w->normal_w && w->normal_h && !D.content_size(c, w->frame, &cw, &ch) &&
        (w->normal_w != w->width || w->normal_h != w->height)) {
        w->width = w->normal_w; /* keine Größe vorgegeben: die von vor dem Maximieren */
        w->height = w->normal_h;
        push_resize(w);
    } else if (w->resizable && D.content_size(c, w->frame, &cw, &ch) && cw > 0 && ch > 0 &&
        ((uint32_t)cw != w->width || (uint32_t)ch != w->height)) {
        w->width = (uint32_t)cw;
        w->height = (uint32_t)ch;
        push_resize(w);
    }
    decor_commit_size(w, c);
    wl_surface_commit(w->surface);
    w->configured = true;
}
static void decor_close(struct libdecor_frame* f, void* d) {
    (void)f;
    w_window* w = find((uint32_t)(uintptr_t)d);
    if (w) push_simple(w, NHAL_EVENT_WINDOW_CLOSE);
}
static void decor_commit(struct libdecor_frame* f, void* d) {
    (void)f;
    w_window* w = find((uint32_t)(uintptr_t)d);
    if (w) wl_surface_commit(w->surface);
}
static void decor_dismiss(struct libdecor_frame* f, const char* seat, void* d) { (void)f, (void)seat, (void)d; }
static struct libdecor_frame_interface decor_frame_iface = { decor_configure, decor_close, decor_commit, decor_dismiss,
                                                             { NULL } };

static void set_limits(w_window* w) {
    const int32_t mw = w->resizable ? 0 : (int32_t)w->width, mh = w->resizable ? 0 : (int32_t)w->height;
    if (w->frame) {
        D.set_min(w->frame, mw, mh);
        D.set_max(w->frame, mw, mh);
        if (w->resizable) D.set_caps(w->frame, LIBDECOR_ACTION_RESIZE);
        else D.unset_caps(w->frame, LIBDECOR_ACTION_RESIZE);
        return;
    }
    wl_proxy_marshal_flags((struct wl_proxy*)w->top, 7, NULL, 1, 0, mw, mh); /* set_max_size */
    wl_proxy_marshal_flags((struct wl_proxy*)w->top, 8, NULL, 1, 0, mw, mh); /* set_min_size */
}

static void give_role(w_window* w) {
    if (w->top || w->frame || !L.wm) return;
    void* data = (void*)(uintptr_t)w->id;
    if (D.ctx && !w->borderless) {
        w->frame = D.decorate(D.ctx, w->surface, &decor_frame_iface, data);
        if (w->frame) {
            D.set_title(w->frame, w->title);
            D.set_app_id(w->frame, "nhal");
            set_limits(w);
            w->configured = false;
            D.map(w->frame);
            for (int i = 0; i < 100 && !w->configured; ++i) {
                if (wl_display_roundtrip(L.dpy) < 0) break;
                D.dispatch(D.ctx, 0);
            }
            w->visible = true;
            return;
        }
    }
    w->xs = (struct xdg_surface*)wl_proxy_marshal_flags((struct wl_proxy*)L.wm, 2, &xdg_surface_interface,
                                                        wl_proxy_get_version((struct wl_proxy*)L.wm), 0, NULL, w->surface);
    wl_proxy_add_listener((struct wl_proxy*)w->xs, (void (**)(void))&xs_listener, data);
    w->top = (struct xdg_toplevel*)req_new(w->xs, 1, &xdg_toplevel_interface, NULL);
    wl_proxy_add_listener((struct wl_proxy*)w->top, (void (**)(void))&top_listener, data);
    wl_proxy_marshal_flags((struct wl_proxy*)w->top, 2, NULL, 1, 0, w->title); /* set_title */
    wl_proxy_marshal_flags((struct wl_proxy*)w->top, 3, NULL, 1, 0, "nhal"); /* set_app_id */
    set_limits(w);
    if (L.deco_mgr) {
        w->deco = (struct zxdg_toplevel_decoration_v1*)wl_proxy_marshal_flags(
            (struct wl_proxy*)L.deco_mgr, 1, &zxdg_toplevel_decoration_v1_interface, 1, 0, NULL, w->top);
        wl_proxy_add_listener((struct wl_proxy*)w->deco, (void (**)(void))&deco_listener_, data);
        /* 1 = vom Client (randlos), 2 = vom Compositor */
        wl_proxy_marshal_flags((struct wl_proxy*)w->deco, 1, NULL, 1, 0, w->borderless ? 1u : 2u);
    }
    w->configured = false;
    wl_surface_commit(w->surface);
    for (int i = 0; i < 100 && !w->configured; ++i) {
        if (wl_display_roundtrip(L.dpy) < 0) break;
    }
    w->visible = true;
}

static void drop_role(w_window* w) {
    if (w->frame) D.frame_unref(w->frame);
    w->frame = NULL;
    if (w->deco) req_destroy(w->deco);
    if (w->top) req_destroy(w->top);
    if (w->xs) req_destroy(w->xs);
    w->deco = NULL;
    w->top = NULL;
    w->xs = NULL;
    wl_surface_attach(w->surface, NULL, 0, 0);
    wl_surface_commit(w->surface);
    w->visible = w->configured = false;
}

/* ── Zeiger ────────────────────────────────────────────────────────────── */

/* set_cursor: Namen nach der CSS-/freedesktop-Konvention (neuere Themen), dahinter die alten X-Namen;
 * fehlt beides im Thema, der normale Pfeil. */
static struct wl_cursor* theme_cursor(nhal_window_cursor c) {
    static const char* const names[NHAL_CURSOR_COUNT][2] = {
        { "default", "left_ptr" },        { "text", "xterm" },
        { "pointer", "hand2" },           { "ew-resize", "sb_h_double_arrow" },
        { "ns-resize", "sb_v_double_arrow" }, { "nesw-resize", "top_right_corner" },
        { "nwse-resize", "top_left_corner" }, { "move", "fleur" },
        { "not-allowed", "crossed_circle" },
    };
    if (!L.theme) return NULL;
    if ((unsigned)c >= NHAL_CURSOR_COUNT) c = NHAL_CURSOR_ARROW;
    for (int k = 0; k < 2; ++k) {
        struct wl_cursor* r = wl_cursor_theme_get_cursor(L.theme, names[c][k]);
        if (r) return r;
    }
    struct wl_cursor* r = wl_cursor_theme_get_cursor(L.theme, "left_ptr");
    return r ? r : wl_cursor_theme_get_cursor(L.theme, "default");
}

static void apply_cursor(void) {
    if (!L.pointer || !L.pointer_win) return;
    if (L.pointer_win->cursor_hidden || L.pointer_win->locked || !L.theme || !L.cursor_surface) {
        wl_pointer_set_cursor(L.pointer, L.pointer_serial, NULL, 0, 0);
        return;
    }
    struct wl_cursor* c = theme_cursor(L.pointer_win->cursor);
    if (!c || !c->image_count) return;
    struct wl_cursor_image* img = c->images[0];
    struct wl_buffer* buf = wl_cursor_image_get_buffer(img);
    if (!buf) return;
    wl_pointer_set_cursor(L.pointer, L.pointer_serial, L.cursor_surface, (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl_surface_attach(L.cursor_surface, buf, 0, 0);
    wl_surface_damage(L.cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(L.cursor_surface);
}

static uint32_t current_mods(void) {
    uint32_t m = 0;
    if (!L.state) return 0;
    if (xkb_state_mod_name_is_active(L.state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= NHAL_MOD_SHIFT;
    if (xkb_state_mod_name_is_active(L.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) m |= NHAL_MOD_CTRL;
    if (xkb_state_mod_name_is_active(L.state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= NHAL_MOD_ALT;
    if (xkb_state_mod_name_is_active(L.state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) m |= NHAL_MOD_SUPER;
    if (xkb_state_mod_name_is_active(L.state, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0) m |= NHAL_MOD_CAPS_LOCK;
    return m;
}

static void mouse_event(w_window* w, nhal_event_type type, float x, float y, int button) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    e.window = w->id;
    e.time = now_seconds();
    e.mouse.x = x;
    e.mouse.y = y;
    e.mouse.dx = x - w->mx;
    e.mouse.dy = y - w->my;
    e.mouse.mods = current_mods();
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
    nhal_evq_push(&L.q, &e);
}

static void ptr_enter(void* d, struct wl_pointer* p, uint32_t serial, struct wl_surface* s, wl_fixed_t x, wl_fixed_t y) {
    (void)d, (void)p;
    L.pointer_serial = serial;
    L.pointer_win = find_surface(s);
    if (!L.pointer_win) return;
    apply_cursor();
    mouse_event(L.pointer_win, NHAL_EVENT_MOUSE_ENTER, (float)wl_fixed_to_double(x), (float)wl_fixed_to_double(y), -1);
}
static void ptr_leave(void* d, struct wl_pointer* p, uint32_t serial, struct wl_surface* s) {
    (void)d, (void)p, (void)serial, (void)s;
    if (L.pointer_win) mouse_event(L.pointer_win, NHAL_EVENT_MOUSE_LEAVE, L.pointer_win->mx, L.pointer_win->my, -1);
    L.pointer_win = NULL;
}
static void ptr_motion(void* d, struct wl_pointer* p, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)d, (void)p, (void)time;
    if (L.pointer_win)
        mouse_event(L.pointer_win, NHAL_EVENT_MOUSE_MOVE, (float)wl_fixed_to_double(x), (float)wl_fixed_to_double(y), -1);
}
static void ptr_button(void* d, struct wl_pointer* p, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)d, (void)p, (void)serial, (void)time;
    if (!L.pointer_win) return;
    const int b = button == BTN_LEFT ? NHAL_MOUSE_LEFT : button == BTN_MIDDLE ? NHAL_MOUSE_MIDDLE
                : button == BTN_RIGHT ? NHAL_MOUSE_RIGHT : button == BTN_SIDE ? NHAL_MOUSE_X1
                : button == BTN_EXTRA ? NHAL_MOUSE_X2 : -1;
    if (b < 0) return;
    mouse_event(L.pointer_win, state == WL_POINTER_BUTTON_STATE_PRESSED ? NHAL_EVENT_MOUSE_DOWN : NHAL_EVENT_MOUSE_UP,
                L.pointer_win->mx, L.pointer_win->my, b);
}
static void ptr_axis(void* d, struct wl_pointer* p, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)d, (void)p, (void)time;
    if (!L.pointer_win) return;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_MOUSE_WHEEL;
    e.window = L.pointer_win->id;
    e.time = now_seconds();
    const float v = (float)wl_fixed_to_double(value) / 10.0f; /* etwa 10 Einheiten je Raste */
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) e.wheel.dy = -v;
    else e.wheel.dx = v;
    e.wheel.x = L.pointer_win->mx;
    e.wheel.y = L.pointer_win->my;
    e.wheel.mods = current_mods();
    nhal_evq_push(&L.q, &e);
}
static const struct wl_pointer_listener pointer_listener = { .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion,
                                                             .button = ptr_button, .axis = ptr_axis };

/* Gefangener Zeiger: nur Bewegung, Position bleibt stehen. */
static void rel_motion(void* d, struct zwp_relative_pointer_v1* r, uint32_t hi, uint32_t lo, wl_fixed_t dx, wl_fixed_t dy,
                       wl_fixed_t udx, wl_fixed_t udy) {
    (void)d, (void)r, (void)hi, (void)lo, (void)udx, (void)udy;
    w_window* w = L.lock_window ? find(L.lock_window) : NULL;
    if (!w || !w->locked) return;
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_MOUSE_MOVE;
    e.window = w->id;
    e.time = now_seconds();
    e.mouse.x = w->mx;
    e.mouse.y = w->my;
    e.mouse.dx = (float)wl_fixed_to_double(dx);
    e.mouse.dy = (float)wl_fixed_to_double(dy);
    e.mouse.buttons = w->buttons;
    e.mouse.mods = current_mods();
    nhal_evq_push(&L.q, &e);
}
static const struct rel_listener relative_listener = { rel_motion };

static void lock_on(void* d, struct zwp_locked_pointer_v1* l) {
    (void)d, (void)l;
    w_window* w = L.lock_window ? find(L.lock_window) : NULL;
    if (w) w->locked = true;
    apply_cursor();
}
static void lock_off(void* d, struct zwp_locked_pointer_v1* l) {
    (void)d, (void)l;
    w_window* w = L.lock_window ? find(L.lock_window) : NULL;
    if (w) w->locked = false;
    apply_cursor();
}
static const struct locked_listener lock_listener = { lock_on, lock_off };

/* Sperre lösen (Zeiger wieder frei). */
static void unlock_pointer(void) {
    w_window* w = L.lock_window ? find(L.lock_window) : NULL;
    if (L.lock) req_destroy(L.lock);
    L.lock = NULL;
    L.lock_window = 0;
    if (w) w->locked = false;
    apply_cursor();
}

/* ── Tastatur ──────────────────────────────────────────────────────────── */

static uint32_t mods_of_state(struct xkb_state* st) {
    struct xkb_state* keep = L.state;
    L.state = st;
    const uint32_t m = current_mods();
    L.state = keep;
    return m;
}

/* Taste durch xkb: KEY_DOWN/UP und – wenn gewünscht – Text. st: Zustand für den Text. */
static void key_event(w_window* w, uint32_t code, bool down, bool repeat, struct xkb_state* st) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = down ? NHAL_EVENT_KEY_DOWN : NHAL_EVENT_KEY_UP;
    e.window = w->id;
    e.time = now_seconds();
    e.key.key = nhal_linux_key_from_evdev(code);
    e.key.mods = mods_of_state(st);
    e.key.native = code;
    e.key.repeat = repeat;
    nhal_evq_push(&L.q, &e);
    if (!down || !w->text_input || !st || (e.key.mods & (NHAL_MOD_CTRL | NHAL_MOD_SUPER))) return;
    char utf8[64];
    const int n = xkb_state_key_get_utf8(st, code + 8u, utf8, sizeof utf8);
    if (n <= 0 || (unsigned char)utf8[0] < 0x20 || utf8[0] == 0x7F) return;
    nhal_input_event t;
    memset(&t, 0, sizeof t);
    t.type = NHAL_EVENT_TEXT_INPUT;
    t.window = w->id;
    t.time = e.time;
    t.text.cursor = -1;
    nhal_evq_push_text(&L.q, t, utf8);
}

static void set_keymap(struct xkb_keymap* km) {
    if (!km) return;
    if (L.state) xkb_state_unref(L.state);
    if (L.keymap) xkb_keymap_unref(L.keymap);
    L.keymap = km;
    L.state = xkb_state_new(km);
}

static void kbd_keymap(void* d, struct wl_keyboard* k, uint32_t format, int32_t fd, uint32_t size) {
    (void)d, (void)k;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !L.xkb) {
        close(fd);
        return;
    }
    char* map = (char*)mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map != MAP_FAILED) {
        set_keymap(xkb_keymap_new_from_string(L.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS));
        munmap(map, size);
    }
    close(fd);
}
static void kbd_enter(void* d, struct wl_keyboard* k, uint32_t serial, struct wl_surface* s, struct wl_array* keys) {
    (void)d, (void)k, (void)serial, (void)keys;
    w_window* w = find_surface(s);
    L.kbd_win = w;
    if (w) w->minimized = false; /* wer den Fokus hat, ist nicht (mehr) minimiert */
    if (!w || w->focused) return;
    w->focused = true;
    push_simple(w, NHAL_EVENT_WINDOW_FOCUS);
}
static void kbd_leave(void* d, struct wl_keyboard* k, uint32_t serial, struct wl_surface* s) {
    (void)d, (void)k, (void)serial;
    w_window* w = find_surface(s);
    L.repeat_key = 0;
    if (L.kbd_win == w) L.kbd_win = NULL;
    if (!w || !w->focused) return;
    w->focused = false;
    push_simple(w, NHAL_EVENT_WINDOW_BLUR);
}
static void kbd_key(void* d, struct wl_keyboard* k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    (void)d, (void)k, (void)serial, (void)time;
    if (!L.kbd_win) return;
    const bool down = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    key_event(L.kbd_win, key, down, false, L.state);
    if (down && L.rate > 0 && L.keymap && xkb_keymap_key_repeats(L.keymap, key + 8u)) {
        L.repeat_key = key;
        L.repeat_next = now_seconds() + (double)L.delay / 1000.0;
    } else if (!down && L.repeat_key == key) {
        L.repeat_key = 0;
    }
}
static void kbd_modifiers(void* d, struct wl_keyboard* k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock,
                          uint32_t group) {
    (void)d, (void)k, (void)serial;
    if (L.state) xkb_state_update_mask(L.state, dep, lat, lock, 0, 0, group);
}
static void kbd_repeat(void* d, struct wl_keyboard* k, int32_t rate, int32_t delay) {
    (void)d, (void)k;
    L.rate = rate;
    L.delay = delay;
}
static const struct wl_keyboard_listener keyboard_listener = { .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
                                                               .key = kbd_key, .modifiers = kbd_modifiers,
                                                               .repeat_info = kbd_repeat };

/* ── Touch ─────────────────────────────────────────────────────────────── */

static void touch_event(uint32_t window, int32_t id, nhal_pointer_phase phase, float x, float y) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_TOUCH;
    e.window = window;
    e.time = now_seconds();
    e.touch = (nhal_touch_event){ (uint64_t)(uint32_t)id, phase, x, y, 1.0f };
    nhal_evq_push(&L.q, &e);
}
static int finger(int32_t id) {
    for (uint32_t i = 0; i < MAX_TOUCHES; ++i) {
        if (L.fingers[i].window && L.fingers[i].id == id) return (int)i;
    }
    return -1;
}
static void touch_down(void* d, struct wl_touch* t, uint32_t serial, uint32_t time, struct wl_surface* s, int32_t id,
                       wl_fixed_t x, wl_fixed_t y) {
    (void)d, (void)t, (void)serial, (void)time;
    const w_window* w = find_surface(s);
    if (!w || finger(id) >= 0) return;
    for (uint32_t i = 0; i < MAX_TOUCHES; ++i) {
        if (L.fingers[i].window) continue;
        L.fingers[i].id = id;
        L.fingers[i].window = w->id;
        L.fingers[i].x = (float)wl_fixed_to_double(x);
        L.fingers[i].y = (float)wl_fixed_to_double(y);
        touch_event(w->id, id, NHAL_POINTER_DOWN, L.fingers[i].x, L.fingers[i].y);
        return;
    }
}
static void touch_up(void* d, struct wl_touch* t, uint32_t serial, uint32_t time, int32_t id) {
    (void)d, (void)t, (void)serial, (void)time;
    const int i = finger(id);
    if (i < 0) return;
    touch_event(L.fingers[i].window, id, NHAL_POINTER_UP, L.fingers[i].x, L.fingers[i].y);
    L.fingers[i].window = 0;
}
static void touch_motion(void* d, struct wl_touch* t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)d, (void)t, (void)time;
    const int i = finger(id);
    if (i < 0) return;
    L.fingers[i].x = (float)wl_fixed_to_double(x);
    L.fingers[i].y = (float)wl_fixed_to_double(y);
    touch_event(L.fingers[i].window, id, NHAL_POINTER_MOVE, L.fingers[i].x, L.fingers[i].y);
}
static void touch_frame(void* d, struct wl_touch* t) { (void)d, (void)t; }
static void touch_cancel(void* d, struct wl_touch* t) {
    (void)d, (void)t;
    for (uint32_t i = 0; i < MAX_TOUCHES; ++i) {
        if (!L.fingers[i].window) continue;
        touch_event(L.fingers[i].window, L.fingers[i].id, NHAL_POINTER_CANCEL, L.fingers[i].x, L.fingers[i].y);
        L.fingers[i].window = 0;
    }
}
static const struct wl_touch_listener touch_listener = { .down = touch_down, .up = touch_up, .motion = touch_motion,
                                                         .frame = touch_frame, .cancel = touch_cancel };

/* ── Datei-Drops ───────────────────────────────────────────────────────── */

static void offer_mime(void* d, struct wl_data_offer* o, const char* mime) {
    (void)d;
    if (o == L.new_offer && !strcmp(mime, "text/uri-list")) L.new_uris = true;
}
static void offer_source_actions(void* d, struct wl_data_offer* o, uint32_t a) { (void)d, (void)o, (void)a; }
static void offer_action(void* d, struct wl_data_offer* o, uint32_t a) { (void)d, (void)o, (void)a; }
static const struct wl_data_offer_listener offer_listener = { .offer = offer_mime, .source_actions = offer_source_actions,
                                                              .action = offer_action };

static void dnd_reset(void) {
    if (L.dnd_offer) wl_data_offer_destroy(L.dnd_offer);
    L.dnd_offer = NULL;
    L.dnd_uris = false;
    L.dnd_window = 0;
}
static void dd_data_offer(void* d, struct wl_data_device* dd, struct wl_data_offer* o) {
    (void)d, (void)dd;
    L.new_offer = o;
    L.new_uris = false;
    wl_data_offer_add_listener(o, &offer_listener, NULL);
}
static void dd_enter(void* d, struct wl_data_device* dd, uint32_t serial, struct wl_surface* s, wl_fixed_t x, wl_fixed_t y,
                     struct wl_data_offer* o) {
    (void)d, (void)dd;
    dnd_reset();
    const w_window* w = find_surface(s);
    L.dnd_offer = o;
    L.dnd_uris = o && o == L.new_offer && L.new_uris && w;
    L.dnd_window = w ? w->id : 0;
    L.dnd_x = (float)wl_fixed_to_double(x);
    L.dnd_y = (float)wl_fixed_to_double(y);
    if (!o) return;
    wl_data_offer_accept(o, serial, L.dnd_uris ? "text/uri-list" : NULL);
    if (wl_data_offer_get_version(o) >= 3u) {
        const uint32_t copy = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
        wl_data_offer_set_actions(o, L.dnd_uris ? copy : 0u, L.dnd_uris ? copy : 0u);
    }
}
static void dd_leave(void* d, struct wl_data_device* dd) {
    (void)d, (void)dd;
    dnd_reset();
}
static void dd_motion(void* d, struct wl_data_device* dd, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)d, (void)dd, (void)time;
    L.dnd_x = (float)wl_fixed_to_double(x);
    L.dnd_y = (float)wl_fixed_to_double(y);
}

/* Liest die URI-Liste aus der Pipe; höchstens eine Sekunde ohne neue Daten. */
static char* read_offer(struct wl_data_offer* o, size_t* len) {
    int fds[2];
    if (pipe(fds) != 0) return NULL;
    wl_data_offer_receive(o, "text/uri-list", fds[1]);
    close(fds[1]);
    wl_display_flush(L.dpy);
    char* buf = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        struct pollfd p = { fds[0], POLLIN, 0 };
        if (poll(&p, 1, 1000) <= 0) break;
        if (n + 4096u > cap) {
            if (cap >= MAX_DROP_BYTES) break;
            char* nb = (char*)realloc(buf, cap ? cap * 2u : 4096u);
            if (!nb) break;
            buf = nb;
            cap = cap ? cap * 2u : 4096u;
        }
        const ssize_t r = read(fds[0], buf + n, cap - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fds[0]);
    *len = n;
    return buf;
}
static void dd_drop(void* d, struct wl_data_device* dd) {
    (void)d, (void)dd;
    if (L.dnd_offer && L.dnd_uris && find(L.dnd_window)) {
        size_t len = 0;
        char* list = read_offer(L.dnd_offer, &len);
        if (wl_data_offer_get_version(L.dnd_offer) >= 3u) wl_data_offer_finish(L.dnd_offer);
        if (list) {
            static char path[NHAL_EVQ_STR]; /* längere Pfade passen nicht in die Warteschlange */
            uint32_t count = 0, index = 0;
            const char* c = list;
            while (nhal_uri_list_next(&c, list + len, path, sizeof path)) ++count;
            c = list;
            while (nhal_uri_list_next(&c, list + len, path, sizeof path)) {
                nhal_input_event e;
                memset(&e, 0, sizeof e);
                e.type = NHAL_EVENT_FILE_DROP;
                e.window = L.dnd_window;
                e.time = now_seconds();
                e.drop.path = path;
                e.drop.x = L.dnd_x;
                e.drop.y = L.dnd_y;
                e.drop.index = index++;
                e.drop.count = count;
                nhal_evq_push(&L.q, &e); /* die Warteschlange kopiert den Pfad */
            }
            free(list);
        }
    }
    dnd_reset();
}
static void dd_selection(void* d, struct wl_data_device* dd, struct wl_data_offer* o) {
    (void)d, (void)dd;
    if (L.sel_offer && L.sel_offer != o) wl_data_offer_destroy(L.sel_offer);
    L.sel_offer = o; /* Zwischenablage: noch nicht genutzt */
}
static const struct wl_data_device_listener data_device_listener = { .data_offer = dd_data_offer, .enter = dd_enter,
                                                                     .leave = dd_leave, .motion = dd_motion,
                                                                     .drop = dd_drop, .selection = dd_selection };

/* ── Stift (tablet-v2) ─────────────────────────────────────────────────── */

#define TOOL_ERASER 0x141u /* zwp_tablet_tool_v2.type */

static int tool_index(struct zwp_tablet_tool_v2* t) {
    for (uint32_t i = 0; i < MAX_TOOLS; ++i) {
        if (L.tools[i].proxy == t) return (int)i;
    }
    return -1;
}
static void tool_type(void* d, struct zwp_tablet_tool_v2* t, uint32_t type) {
    (void)d;
    const int i = tool_index(t);
    if (i >= 0) L.tools[i].eraser = type == TOOL_ERASER;
}
static void tool_ignore_uu(void* d, struct zwp_tablet_tool_v2* t, uint32_t a, uint32_t b) { (void)d, (void)t, (void)a, (void)b; }
static void tool_ignore_u(void* d, struct zwp_tablet_tool_v2* t, uint32_t a) { (void)d, (void)t, (void)a; }
static void tool_ignore(void* d, struct zwp_tablet_tool_v2* t) { (void)d, (void)t; }
static void tool_removed(void* d, struct zwp_tablet_tool_v2* t) {
    (void)d;
    const int i = tool_index(t);
    if (i >= 0) memset(&L.tools[i], 0, sizeof L.tools[i]);
    wl_proxy_marshal_flags((struct wl_proxy*)t, 1, NULL, 1, WL_MARSHAL_FLAG_DESTROY); /* destroy */
}
static void tool_proximity_in(void* d, struct zwp_tablet_tool_v2* t, uint32_t serial, struct zwp_tablet_v2* tab,
                              struct wl_surface* s) {
    (void)d, (void)tab;
    const int i = tool_index(t);
    const w_window* w = find_surface(s);
    if (i < 0 || !w) return;
    L.tools[i].in = true;
    L.tools[i].window = w->id;
    L.tools[i].serial = serial;
    /* Zeiger wie bei der Maus (ohne set_cursor zeigt der Compositor keinen) */
    struct wl_cursor* c = theme_cursor(w->cursor);
    if (c && c->image_count && L.cursor_surface && !w->cursor_hidden) {
        struct wl_cursor_image* img = c->images[0];
        struct wl_buffer* buf = wl_cursor_image_get_buffer(img);
        if (buf) {
            wl_proxy_marshal_flags((struct wl_proxy*)t, 0, NULL, 1, 0, serial, L.cursor_surface, (int32_t)img->hotspot_x,
                                   (int32_t)img->hotspot_y);
            wl_surface_attach(L.cursor_surface, buf, 0, 0);
            wl_surface_damage(L.cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
            wl_surface_commit(L.cursor_surface);
        }
    } else {
        wl_proxy_marshal_flags((struct wl_proxy*)t, 0, NULL, 1, 0, serial, NULL, 0, 0);
    }
}
static void tool_proximity_out(void* d, struct zwp_tablet_tool_v2* t) {
    (void)d;
    const int i = tool_index(t);
    if (i < 0) return;
    if (L.tools[i].contact) L.tools[i].up = true;
    L.tools[i].in = false;
}
static void tool_down(void* d, struct zwp_tablet_tool_v2* t, uint32_t serial) {
    (void)d, (void)serial;
    const int i = tool_index(t);
    if (i >= 0) L.tools[i].down = true;
}
static void tool_up(void* d, struct zwp_tablet_tool_v2* t) {
    (void)d;
    const int i = tool_index(t);
    if (i >= 0) L.tools[i].up = true;
}
static void tool_motion(void* d, struct zwp_tablet_tool_v2* t, wl_fixed_t x, wl_fixed_t y) {
    (void)d;
    const int i = tool_index(t);
    if (i < 0) return;
    L.tools[i].x = (float)wl_fixed_to_double(x);
    L.tools[i].y = (float)wl_fixed_to_double(y);
    L.tools[i].moved = true;
}
static void tool_pressure(void* d, struct zwp_tablet_tool_v2* t, uint32_t p) {
    (void)d;
    const int i = tool_index(t);
    if (i < 0) return;
    L.tools[i].pressure = (float)p / 65535.0f;
    L.tools[i].moved = true;
}
static void tool_tilt(void* d, struct zwp_tablet_tool_v2* t, wl_fixed_t x, wl_fixed_t y) {
    (void)d;
    const int i = tool_index(t);
    if (i < 0) return;
    L.tools[i].tilt_x = (float)(wl_fixed_to_double(x) / 90.0); /* Grad → -1..1 */
    L.tools[i].tilt_y = (float)(wl_fixed_to_double(y) / 90.0);
    L.tools[i].moved = true;
}
static void tool_rotation(void* d, struct zwp_tablet_tool_v2* t, wl_fixed_t r) { (void)d, (void)t, (void)r; }
static void tool_slider(void* d, struct zwp_tablet_tool_v2* t, int32_t v) { (void)d, (void)t, (void)v; }
static void tool_wheel(void* d, struct zwp_tablet_tool_v2* t, wl_fixed_t deg, int32_t clicks) {
    (void)d, (void)t, (void)deg, (void)clicks;
}
static void tool_button(void* d, struct zwp_tablet_tool_v2* t, uint32_t serial, uint32_t button, uint32_t state) {
    (void)d, (void)serial;
    const int i = tool_index(t);
    if (i < 0) return;
    const uint32_t bit = button == BTN_STYLUS ? 1u : button == BTN_STYLUS2 ? 2u : button == BTN_STYLUS3 ? 4u : 0u;
    if (state) L.tools[i].buttons |= bit;
    else L.tools[i].buttons &= ~bit;
    L.tools[i].moved = true;
}
static void pen_event(uint32_t i, nhal_pointer_phase phase) {
    nhal_input_event e;
    memset(&e, 0, sizeof e);
    e.type = NHAL_EVENT_PEN;
    e.window = L.tools[i].window;
    e.time = now_seconds();
    e.pen.id = L.tools[i].id;
    e.pen.phase = phase;
    e.pen.x = L.tools[i].x;
    e.pen.y = L.tools[i].y;
    e.pen.pressure = L.tools[i].pressure;
    e.pen.tilt_x = L.tools[i].tilt_x;
    e.pen.tilt_y = L.tools[i].tilt_y;
    e.pen.eraser = L.tools[i].eraser;
    e.pen.contact = L.tools[i].contact;
    e.pen.buttons = L.tools[i].buttons;
    nhal_evq_push(&L.q, &e);
}
static void tool_frame(void* d, struct zwp_tablet_tool_v2* t, uint32_t time) {
    (void)d, (void)time;
    const int k = tool_index(t);
    if (k < 0) return;
    const uint32_t i = (uint32_t)k;
    w_window* w = find(L.tools[i].window);
    if (w) {
        const float x = L.tools[i].x, y = L.tools[i].y;
        if (L.tools[i].moved || L.tools[i].down) {
            if (L.tools[i].down) L.tools[i].contact = true;
            pen_event(i, L.tools[i].down ? NHAL_POINTER_DOWN : NHAL_POINTER_MOVE);
            mouse_event(w, NHAL_EVENT_MOUSE_MOVE, x, y, -1);
            if (L.tools[i].down) mouse_event(w, NHAL_EVENT_MOUSE_DOWN, x, y, NHAL_MOUSE_LEFT);
        }
        if (L.tools[i].up && L.tools[i].contact) {
            L.tools[i].contact = false;
            L.tools[i].pressure = 0.0f;
            pen_event(i, NHAL_POINTER_UP);
            mouse_event(w, NHAL_EVENT_MOUSE_UP, x, y, NHAL_MOUSE_LEFT);
        }
    }
    if (!L.tools[i].in) L.tools[i].window = 0;
    L.tools[i].down = L.tools[i].up = L.tools[i].moved = false;
}
static const struct tool_listener tool_listener_ = {
    tool_type,   tool_ignore_uu, tool_ignore_uu, tool_ignore_u, tool_ignore,   tool_removed,   tool_proximity_in,
    tool_proximity_out, tool_down, tool_up, tool_motion, tool_pressure, tool_ignore_u, tool_tilt,
    tool_rotation, tool_slider, tool_wheel, tool_button, tool_frame,
};
static void tseat_tablet(void* d, struct zwp_tablet_seat_v2* s, struct zwp_tablet_v2* t) {
    (void)d, (void)s, (void)t; /* Tablett selbst: nur Beschreibung, NHAL braucht sie nicht */
}
static void tseat_tool(void* d, struct zwp_tablet_seat_v2* s, struct zwp_tablet_tool_v2* t) {
    (void)d, (void)s;
    for (uint32_t i = 0; i < MAX_TOOLS; ++i) {
        if (L.tools[i].proxy) continue;
        memset(&L.tools[i], 0, sizeof L.tools[i]);
        L.tools[i].proxy = t;
        L.tools[i].id = ++L.next_tool_id;
        wl_proxy_add_listener((struct wl_proxy*)t, (void (**)(void))&tool_listener_, NULL);
        return;
    }
}
static void tseat_pad(void* d, struct zwp_tablet_seat_v2* s, struct wl_proxy* pad) { (void)d, (void)s, (void)pad; }
static const struct tablet_seat_listener tablet_seat_listener_ = { tseat_tablet, tseat_tool, tseat_pad };

/* ── Eingabemethode (text-input-v3) ────────────────────────────────────── */

static void ti_request(uint32_t opcode) {
    wl_proxy_marshal_flags((struct wl_proxy*)L.ti, opcode, NULL, 1, 0);
}
/* Methode für das Fenster mit Fokus an- oder abschalten (je nach text_input). */
static void ti_update(void) {
    if (!L.ti) return;
    const w_window* w = find(L.ti_window);
    const bool want = w && w->text_input;
    if (want == L.ti_enabled) return;
    L.ti_enabled = want;
    ti_request(want ? 1u : 2u); /* enable / disable */
    if (want) wl_proxy_marshal_flags((struct wl_proxy*)L.ti, 5, NULL, 1, 0, 0u, 0u); /* set_content_type: normal */
    if (want && w->has_text_rect) /* set_cursor_rectangle */
        wl_proxy_marshal_flags((struct wl_proxy*)L.ti, 6, NULL, 1, 0, w->text_rect[0], w->text_rect[1], w->text_rect[2],
                               w->text_rect[3]);
    ti_request(7u);                                                                  /* commit */
    wl_display_flush(L.dpy);
}
static void ti_enter(void* d, struct zwp_text_input_v3* t, struct wl_surface* s) {
    (void)d, (void)t;
    const w_window* w = find_surface(s);
    L.ti_window = w ? w->id : 0;
    L.ti_enabled = false;
    ti_update();
}
static void ti_leave(void* d, struct zwp_text_input_v3* t, struct wl_surface* s) {
    (void)d, (void)t, (void)s;
    if (L.ti_enabled) {
        ti_request(2u);
        ti_request(7u);
    }
    L.ti_enabled = false;
    L.ti_window = 0;
}
static void ti_preedit(void* d, struct zwp_text_input_v3* t, const char* text, int32_t begin, int32_t end) {
    (void)d, (void)t;
    snprintf(L.ti_preedit, sizeof L.ti_preedit, "%s", text ? text : "");
    L.ti_cursor_begin = begin;
    L.ti_cursor_end = end;
    L.ti_has_preedit = true;
}
static void ti_commit_string(void* d, struct zwp_text_input_v3* t, const char* text) {
    (void)d, (void)t;
    free(L.ti_commit);
    L.ti_commit = text && text[0] ? strdup(text) : NULL;
}
static void ti_delete(void* d, struct zwp_text_input_v3* t, uint32_t before, uint32_t after) {
    (void)d, (void)t, (void)before, (void)after; /* NHAL kennt den umgebenden Text nicht */
}
static void ti_done(void* d, struct zwp_text_input_v3* t, uint32_t serial) {
    (void)d, (void)t, (void)serial;
    const w_window* w = find(L.ti_window);
    const double now = now_seconds();
    if (w && L.ti_commit) {
        nhal_input_event e;
        memset(&e, 0, sizeof e);
        e.type = NHAL_EVENT_TEXT_INPUT;
        e.window = w->id;
        e.time = now;
        e.text.cursor = -1;
        nhal_evq_push_text(&L.q, e, L.ti_commit);
    }
    /* Komposition: jede neue melden, die leere nur einmal (beendet sie) */
    const bool shown = L.ti_has_preedit && L.ti_preedit[0];
    if (w && (shown || L.ti_shown)) {
        const int32_t len = (int32_t)strlen(L.ti_preedit);
        int32_t b = L.ti_cursor_begin, e_ = L.ti_cursor_end;
        if (b < 0 || b > len) b = len;
        if (e_ < b || e_ > len) e_ = b;
        nhal_input_event e;
        memset(&e, 0, sizeof e);
        e.type = NHAL_EVENT_TEXT_EDITING;
        e.window = w->id;
        e.time = now;
        e.text.text = shown ? L.ti_preedit : "";
        e.text.cursor = shown ? b : 0;
        e.text.selection_length = shown ? e_ - b : 0;
        nhal_evq_push(&L.q, &e);
    }
    L.ti_shown = shown;
    L.ti_has_preedit = false;
    L.ti_preedit[0] = '\0';
    free(L.ti_commit);
    L.ti_commit = NULL;
}
static const struct ti_listener text_input_listener = { ti_enter, ti_leave, ti_preedit, ti_commit_string, ti_delete, ti_done };

static void seat_caps(void* d, struct wl_seat* s, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !L.pointer) {
        L.pointer = wl_seat_get_pointer(s);
        wl_pointer_add_listener(L.pointer, &pointer_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !L.kbd) {
        L.kbd = wl_seat_get_keyboard(s);
        wl_keyboard_add_listener(L.kbd, &keyboard_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !L.touch) {
        L.touch = wl_seat_get_touch(s);
        wl_touch_add_listener(L.touch, &touch_listener, NULL);
    }
}
static void seat_name(void* d, struct wl_seat* s, const char* name) { (void)d, (void)s, (void)name; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ── Registry ──────────────────────────────────────────────────────────── */

static uint32_t min_u(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void reg_global(void* d, struct wl_registry* r, uint32_t name, const char* iface, uint32_t version) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name)) {
        L.comp = (struct wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, min_u(version, 4));
    } else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        L.wm = (struct xdg_wm_base*)wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
        wl_proxy_add_listener((struct wl_proxy*)L.wm, (void (**)(void))&wm_listener, NULL);
    } else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name)) {
        L.deco_mgr = (struct zxdg_decoration_manager_v1*)wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        L.shm = (struct wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name) && !L.seat) {
        L.seat = (struct wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, min_u(version, 4));
        wl_seat_add_listener(L.seat, &seat_listener, NULL);
    } else if (!strcmp(iface, zwp_tablet_manager_v2_interface.name) && !L.tab_mgr) {
        L.tab_mgr = (struct zwp_tablet_manager_v2*)wl_registry_bind(r, name, &zwp_tablet_manager_v2_interface, 1);
    } else if (!strcmp(iface, zwp_relative_pointer_manager_v1_interface.name) && !L.rel_mgr) {
        L.rel_mgr = (struct zwp_relative_pointer_manager_v1*)wl_registry_bind(r, name, &zwp_relative_pointer_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwp_pointer_constraints_v1_interface.name) && !L.constraints) {
        L.constraints = (struct zwp_pointer_constraints_v1*)wl_registry_bind(r, name, &zwp_pointer_constraints_v1_interface, 1);
    } else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name) && !L.ti_mgr) {
        L.ti_mgr = (struct zwp_text_input_manager_v3*)wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
    } else if (!strcmp(iface, wl_data_device_manager_interface.name) && !L.ddm) {
        L.ddm = (struct wl_data_device_manager*)wl_registry_bind(r, name, &wl_data_device_manager_interface,
                                                                 min_u(version, 3));
    } else if (!strcmp(iface, wl_output_interface.name)) {
        for (uint32_t i = 0; i < MAX_OUTPUTS; ++i) {
            if (L.out[i].o) continue;
            L.out[i].o = (struct wl_output*)wl_registry_bind(r, name, &wl_output_interface, min_u(version, 2));
            L.out[i].name = name;
            L.out[i].scale = 1;
            wl_output_add_listener(L.out[i].o, &output_listener, (void*)(uintptr_t)i);
            break;
        }
    }
}
static void reg_remove(void* d, struct wl_registry* r, uint32_t name) {
    (void)d, (void)r;
    for (uint32_t i = 0; i < MAX_OUTPUTS; ++i) {
        if (L.out[i].o && L.out[i].name == name) {
            wl_output_destroy(L.out[i].o);
            L.out[i].o = NULL;
            for (uint32_t k = 0; k < MAX_WINDOWS; ++k) {
                if (!L.win[k].id) continue;
                L.win[k].outputs &= ~(1u << i);
                update_scale(&L.win[k]);
            }
        }
    }
}
static const struct wl_registry_listener registry_listener = { .global = reg_global, .global_remove = reg_remove };

static nhal_status ensure_display(void) {
    if (L.dpy) return nhal_status_ok();
    L.dpy = wl_display_connect(NULL);
    if (!L.dpy) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Wayland-Compositor (WAYLAND_DISPLAY nicht erreichbar)");
    L.reg = wl_display_get_registry(L.dpy);
    wl_registry_add_listener(L.reg, &registry_listener, NULL);
    wl_display_roundtrip(L.dpy); /* Globals */
    if (L.ddm && L.seat) {
        L.ddev = wl_data_device_manager_get_data_device(L.ddm, L.seat);
        wl_data_device_add_listener(L.ddev, &data_device_listener, NULL);
    }
    if (L.tab_mgr && L.seat) {
        L.tab_seat = (struct zwp_tablet_seat_v2*)wl_proxy_marshal_flags((struct wl_proxy*)L.tab_mgr, 0,
                                                                        &zwp_tablet_seat_v2_interface, 1, 0, NULL, L.seat);
        wl_proxy_add_listener((struct wl_proxy*)L.tab_seat, (void (**)(void))&tablet_seat_listener_, NULL);
    }
    if (L.ti_mgr && L.seat) {
        L.ti = (struct zwp_text_input_v3*)wl_proxy_marshal_flags((struct wl_proxy*)L.ti_mgr, 1,
                                                                 &zwp_text_input_v3_interface, 1, 0, NULL, L.seat);
        wl_proxy_add_listener((struct wl_proxy*)L.ti, (void (**)(void))&text_input_listener, NULL);
    }
    wl_display_roundtrip(L.dpy); /* Fähigkeiten des Seats, Skalierung der Ausgaben, Tastaturbelegung */
    if (!L.comp || !L.wm) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Compositor ohne wl_compositor oder xdg_wm_base");
    load_libdecor();
    L.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (L.xkb && !L.keymap) set_keymap(xkb_keymap_new_from_names(L.xkb, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS));
    if (L.shm) {
        const char* size = getenv("XCURSOR_SIZE");
        L.theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), size && atoi(size) > 0 ? atoi(size) : 24, L.shm);
        L.cursor_surface = wl_compositor_create_surface(L.comp);
    }
    return nhal_status_ok();
}

/* ── Fenster ───────────────────────────────────────────────────────────── */

static nhal_status win_create(const nhal_window_desc* d, uint32_t* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_id ist NULL");
    *out = 0;
    nhal_status s = ensure_display();
    if (s.code) return s;
    w_window* w = NULL;
    for (uint32_t i = 0; i < MAX_WINDOWS && !w; ++i) {
        if (!L.win[i].id) w = &L.win[i];
    }
    if (!w) return nhal_status_error(NHAL_ERR_BUSY, "Zu viele Fenster (höchstens 16)");
    memset(w, 0, sizeof *w);
    uint32_t id = ++L.next_id;
    if (!id) id = L.next_id = 1;
    const uint32_t flags = d ? d->flags : 0;
    w->id = id;
    w->width = d && d->width ? d->width : 1280u;
    w->height = d && d->height ? d->height : 720u;
    w->scale = 1;
    w->high_dpi = (flags & NHAL_WINDOW_HIGH_DPI) != 0;
    w->resizable = (flags & NHAL_WINDOW_RESIZABLE) != 0;
    w->borderless = (flags & NHAL_WINDOW_BORDERLESS) != 0;
    w->text_input = true;
    snprintf(w->title, sizeof w->title, "%s", d && d->title ? d->title : "");
    w->surface = wl_compositor_create_surface(L.comp);
    if (!w->surface) {
        memset(w, 0, sizeof *w);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "wl_compositor_create_surface fehlgeschlagen");
    }
    wl_surface_add_listener(w->surface, &surface_listener, (void*)(uintptr_t)id);
    w->native = (nhal_window_wayland){ L.dpy, w->surface };
    if (!(flags & NHAL_WINDOW_HIDDEN)) give_role(w);
    wl_display_flush(L.dpy);
    *out = id;
    return nhal_status_ok();
}

static void win_destroy(uint32_t id) {
    w_window* w = find(id);
    if (!w) return;
    if (L.lock_window == w->id) unlock_pointer();
    if (L.pointer_win == w) L.pointer_win = NULL;
    if (L.kbd_win == w) L.kbd_win = NULL;
    if (L.dnd_window == w->id) L.dnd_window = 0;
    if (L.ti_window == w->id) L.ti_window = 0;
    for (uint32_t i = 0; i < MAX_TOOLS; ++i) {
        if (L.tools[i].window == w->id) L.tools[i].window = 0;
    }
    for (uint32_t i = 0; i < MAX_TOUCHES; ++i) {
        if (L.fingers[i].window == w->id) L.fingers[i].window = 0;
    }
    if (w->top || w->frame) drop_role(w);
    wl_surface_destroy(w->surface);
    wl_display_flush(L.dpy);
    memset(w, 0, sizeof *w);
}

static void apply_state(w_window* w, nhal_window_state s);

static nhal_status win_show(uint32_t id, bool visible) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (visible) {
        give_role(w);
        if (w->has_pending && (w->top || w->frame)) {
            w->has_pending = false;
            apply_state(w, w->pending);
        }
    } else if (w->top || w->frame) {
        drop_role(w);
    }
    wl_display_flush(L.dpy);
    return nhal_status_ok();
}

static nhal_status win_set_title(uint32_t id, const char* title) {
    w_window* w = find(id);
    if (!w) return no_window();
    snprintf(w->title, sizeof w->title, "%s", title ? title : "");
    if (w->top) wl_proxy_marshal_flags((struct wl_proxy*)w->top, 2, NULL, 1, 0, w->title);
    if (w->frame) D.set_title(w->frame, w->title);
    wl_display_flush(L.dpy);
    return nhal_status_ok();
}

static nhal_status win_set_size(uint32_t id, uint32_t width, uint32_t height) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (!width || !height) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Größe 0");
    w->width = width;
    w->height = height;
    if (w->top || w->frame) set_limits(w);
    if (w->frame) decor_commit_size(w, NULL);
    push_resize(w); /* unter Wayland bestimmt der Client die Größe */
    return nhal_status_ok();
}

static nhal_status win_size(uint32_t id, nhal_window_size* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    w_window* w = find(id);
    if (!w) return no_window();
    const uint32_t s = (uint32_t)w->scale;
    *out = (nhal_window_size){ w->width, w->height, w->width * s, w->height * s, (float)w->scale };
    return nhal_status_ok();
}

static nhal_status win_native(uint32_t id, nhal_window_native* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    w_window* w = find(id);
    if (!w) return no_window();
    out->kind = NHAL_WINDOW_NATIVE_WAYLAND;
    out->handle = &w->native;
    return nhal_status_ok();
}

static bool win_focused(uint32_t id) {
    const w_window* w = find(id);
    return w && w->focused;
}

/* Tastenwiederholung, solange eine Taste gehalten wird. */
static void do_repeat(void) {
    if (!L.repeat_key || !L.kbd_win || L.rate <= 0) return;
    const double now = now_seconds(), step = 1.0 / (double)L.rate;
    for (int n = 0; n < 8 && now >= L.repeat_next; ++n) {
        key_event(L.kbd_win, L.repeat_key, true, true, L.state);
        L.repeat_next += step;
    }
    if (now >= L.repeat_next) L.repeat_next = now + step;
}

/* Liest, was der Compositor geschickt hat; wartet höchstens timeout_ms. */
static void pump(int timeout_ms) {
    if (!L.dpy) return;
    while (wl_display_prepare_read(L.dpy) != 0) wl_display_dispatch_pending(L.dpy);
    wl_display_flush(L.dpy);
    struct pollfd p = { wl_display_get_fd(L.dpy), POLLIN, 0 };
    if (poll(&p, 1, timeout_ms) > 0) wl_display_read_events(L.dpy);
    else wl_display_cancel_read(L.dpy);
    wl_display_dispatch_pending(L.dpy);
    if (D.ctx) D.dispatch(D.ctx, 0);
    do_repeat();
}

static void win_poll(void) { pump(0); }

static bool win_wait(uint32_t timeout_ms) {
    const uint32_t before = L.q.count;
    pump(0);
    if (L.q.count > before || !L.dpy) return L.q.count > before;
    int t = timeout_ms > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)timeout_ms;
    if (L.repeat_key && L.rate > 0) {
        const double left = (L.repeat_next - now_seconds()) * 1000.0;
        if (left < (double)t) t = left > 0.0 ? (int)left + 1 : 0;
    }
    pump(t);
    return L.q.count > before;
}

static bool win_next(nhal_input_event* out) { return nhal_evq_pop(&L.q, out); }
static uint64_t win_dropped(void) { return L.q.dropped; }

static nhal_status win_text_input(uint32_t id, bool enabled) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->text_input = enabled;
    if (L.ti_window == id) ti_update();
    return nhal_status_ok();
}

static nhal_status win_cursor(uint32_t id, bool visible) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->cursor_hidden = !visible;
    if (L.pointer_win == w) apply_cursor();
    wl_display_flush(L.dpy);
    return nhal_status_ok();
}

static nhal_status win_set_cursor(uint32_t id, nhal_window_cursor cursor) {
    if ((unsigned)cursor >= NHAL_CURSOR_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannte Zeigerform");
    w_window* w = find(id);
    if (!w) return no_window();
    w->cursor = cursor;
    if (L.pointer_win == w) apply_cursor();
    wl_display_flush(L.dpy);
    return nhal_status_ok();
}

/* Zwischenablage unter Wayland läuft über wl_data_source (Senden an andere Clients) und das
 * Auswahl-Angebot (dd_selection, Lesen über eine Pipe). Das ist noch nicht gebaut — ehrlich gemeldet. */
static nhal_status win_set_clipboard(const char* utf8) {
    (void)utf8;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Zwischenablage unter Wayland noch nicht gebaut");
}

static nhal_status win_clipboard(char* out, size_t capacity, size_t* out_len) {
    if (!out_len) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out_len ist NULL");
    *out_len = 0;
    if (out && capacity) out[0] = '\0';
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Zwischenablage unter Wayland noch nicht gebaut");
}

/* Zeiger fangen über pointer-constraints (Sperre „persistent“: der Compositor
 * fängt neu, sobald das Fenster wieder den Zeiger hat) und relative-pointer. */
static nhal_status win_relative_mouse(uint32_t id, bool enabled) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (!enabled) {
        w->relative = false;
        if (L.lock_window == id) unlock_pointer();
        wl_display_flush(L.dpy);
        return nhal_status_ok();
    }
    if (!L.rel_mgr || !L.constraints || !L.pointer)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Compositor ohne relative-pointer-v1 bzw. pointer-constraints-v1");
    if (L.lock_window && L.lock_window != id) {
        w_window* old = find(L.lock_window);
        if (old) old->relative = false;
        unlock_pointer();
    }
    w->relative = true;
    if (!L.rel) {
        L.rel = (struct zwp_relative_pointer_v1*)req_new(L.rel_mgr, 1, &zwp_relative_pointer_v1_interface, L.pointer);
        if (L.rel) wl_proxy_add_listener((struct wl_proxy*)L.rel, (void (**)(void))&relative_listener, NULL);
    }
    if (!L.lock) {
        L.lock = (struct zwp_locked_pointer_v1*)wl_proxy_marshal_flags(
            (struct wl_proxy*)L.constraints, 1, &zwp_locked_pointer_v1_interface, 1, 0, NULL, w->surface, L.pointer, NULL,
            2u /* persistent */);
        if (L.lock) wl_proxy_add_listener((struct wl_proxy*)L.lock, (void (**)(void))&lock_listener, NULL);
        L.lock_window = id;
    }
    wl_display_flush(L.dpy);
    return nhal_status_ok();
}

static bool win_is_fullscreen(uint32_t id) {
    const w_window* w = find(id);
    return w && w->fullscreen;
}

static nhal_status win_fullscreen(uint32_t id, bool enabled) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->fullscreen = enabled;
    if (w->frame) {
        if (!D.set_fullscreen || !D.unset_fullscreen)
            return nhal_status_error(NHAL_ERR_UNSUPPORTED, "libdecor ohne Vollbild-Funktionen");
        if (enabled) D.set_fullscreen(w->frame, NULL);
        else D.unset_fullscreen(w->frame);
    } else if (w->top) {
        if (enabled) wl_proxy_marshal_flags((struct wl_proxy*)w->top, 11, NULL, 1, 0, NULL); /* set_fullscreen */
        else wl_proxy_marshal_flags((struct wl_proxy*)w->top, 12, NULL, 1, 0);           /* unset_fullscreen */
    }
    wl_display_flush(L.dpy);
    return nhal_status_ok(); /* die neue Größe meldet der Compositor über configure → RESIZE */
}

/* ── Fensterzustand ─────────────────────────────────────────────────────── */

static void apply_state(w_window* w, nhal_window_state s) {
    if (s == NHAL_WINDOW_STATE_MINIMIZED) {
        if (w->frame && D.set_minimized) D.set_minimized(w->frame);
        else if (w->top) wl_proxy_marshal_flags((struct wl_proxy*)w->top, 13, NULL, 1, 0); /* set_minimized */
        w->minimized = true;
    } else if (s == NHAL_WINDOW_STATE_MAXIMIZED) {
        if (w->frame && D.set_maximized) D.set_maximized(w->frame);
        else if (w->top) wl_proxy_marshal_flags((struct wl_proxy*)w->top, 9, NULL, 1, 0); /* set_maximized */
    } else {
        if (w->frame && D.unset_maximized) D.unset_maximized(w->frame);
        else if (w->top) wl_proxy_marshal_flags((struct wl_proxy*)w->top, 10, NULL, 1, 0); /* unset_maximized */
    }
    wl_display_flush(L.dpy);
}

static nhal_status win_set_state(uint32_t id, nhal_window_state s) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (s != NHAL_WINDOW_STATE_NORMAL && s != NHAL_WINDOW_STATE_MAXIMIZED && s != NHAL_WINDOW_STATE_MINIMIZED)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Zustand");
    if (s == NHAL_WINDOW_STATE_MAXIMIZED && !w->resizable)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Maximieren braucht NHAL_WINDOW_RESIZABLE");
    if (w->frame && ((s == NHAL_WINDOW_STATE_MINIMIZED && !D.set_minimized) ||
                     (s != NHAL_WINDOW_STATE_MINIMIZED && (!D.set_maximized || !D.unset_maximized))))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "libdecor ohne Funktionen für den Fensterzustand");
    if (w->fullscreen) win_fullscreen(id, false);
    if (!w->top && !w->frame) { /* versteckt: mit show(true) */
        w->has_pending = true;
        w->pending = s;
        return nhal_status_ok();
    }
    w->has_pending = false;
    if (w->minimized && s != NHAL_WINDOW_STATE_MINIMIZED)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Wayland: ein minimiertes Fenster holt nur der Nutzer zurück");
    apply_state(w, s);
    return nhal_status_ok(); /* die neue Größe meldet der Compositor über configure → RESIZE */
}

static nhal_window_state win_state(uint32_t id) {
    const w_window* w = find(id);
    if (!w) return NHAL_WINDOW_STATE_NORMAL;
    if (w->has_pending) return w->pending;
    if (w->minimized) return NHAL_WINDOW_STATE_MINIMIZED;
    if (w->maximized && !w->fullscreen) return NHAL_WINDOW_STATE_MAXIMIZED;
    return NHAL_WINDOW_STATE_NORMAL;
}

/* ── Tastennamen ────────────────────────────────────────────────────────── */

/* Zeichen der Taste in der aktiven Belegung ohne Modifikatoren. */
static uint32_t wl_layout_char(nhal_key key) {
    const unsigned code = nhal_linux_evdev_from_key(key);
    if (!code || !L.keymap) return 0;
    struct xkb_state* st = xkb_state_new(L.keymap);
    if (!st) return 0;
    const xkb_layout_index_t layout = L.state ? xkb_state_serialize_layout(L.state, XKB_STATE_LAYOUT_EFFECTIVE) : 0;
    xkb_state_update_mask(st, 0, 0, 0, 0, 0, layout);
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(st, code + 8u);
    xkb_state_unref(st);
    return sym == XKB_KEY_NoSymbol ? 0u : nhal_linux_keysym_char(sym);
}

static nhal_status win_key_name(nhal_key key, char* out, size_t capacity, size_t* out_len) {
    return nhal_key_name_common(key, wl_layout_char, out, capacity, out_len);
}

static nhal_status win_raise(uint32_t id) {
    if (!find(id)) return no_window();
    return nhal_status_ok(); /* unter Wayland entscheidet der Compositor über Lage und Fokus */
}

static nhal_status win_text_rect(uint32_t id, int32_t x, int32_t y, uint32_t cw, uint32_t ch) {
    w_window* w = find(id);
    if (!w) return no_window();
    w->has_text_rect = true;
    w->text_rect[0] = x;
    w->text_rect[1] = y;
    w->text_rect[2] = (int32_t)(cw > 0x7FFFFFFFu ? 0x7FFFFFFFu : cw);
    w->text_rect[3] = (int32_t)(ch > 0x7FFFFFFFu ? 0x7FFFFFFFu : ch);
    if (L.ti && L.ti_enabled && L.ti_window == id) {
        wl_proxy_marshal_flags((struct wl_proxy*)L.ti, 6, NULL, 1, 0, w->text_rect[0], w->text_rect[1], w->text_rect[2],
                               w->text_rect[3]);
        ti_request(7u); /* commit */
        wl_display_flush(L.dpy);
    }
    return nhal_status_ok();
}

static nhal_status win_set_position(uint32_t id, int32_t x, int32_t y) {
    (void)x, (void)y;
    if (!find(id)) return no_window();
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Unter Wayland legt der Compositor die Lage fest");
}

static nhal_status win_push(const nhal_input_event* ev) {
    nhal_status s = nhal_evq_check_synthetic(ev);
    if (s.code) return s;
    nhal_input_event e = *ev;
    e.synthetic = true;
    if (e.time == 0.0) e.time = now_seconds();
    if (!nhal_evq_push(&L.q, &e)) return nhal_status_error(NHAL_ERR_BUSY, "Warteschlange voll oder String zu lang");
    return nhal_status_ok();
}

/* Mit eigenem xkb-Zustand, in dem genau mods gedrückt sind. */
static nhal_status win_inject_key(uint32_t id, nhal_key key, bool down, uint32_t mods) {
    w_window* w = find(id);
    if (!w) return no_window();
    if (key <= NHAL_KEY_UNKNOWN || key >= NHAL_KEY_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Taste");
    const unsigned code = nhal_linux_evdev_from_key(key);
    if (!code) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Taste hat keinen evdev-Code");
    struct xkb_state* st = L.keymap ? xkb_state_new(L.keymap) : NULL;
    if (st) {
        xkb_mod_mask_t dep = 0, lock = 0;
        const struct { uint32_t bit; const char* name; } m[] = {
            { NHAL_MOD_SHIFT, XKB_MOD_NAME_SHIFT }, { NHAL_MOD_CTRL, XKB_MOD_NAME_CTRL },
            { NHAL_MOD_ALT, XKB_MOD_NAME_ALT },     { NHAL_MOD_SUPER, XKB_MOD_NAME_LOGO },
        };
        for (size_t i = 0; i < sizeof m / sizeof m[0]; ++i) {
            const xkb_mod_index_t idx = xkb_keymap_mod_get_index(L.keymap, m[i].name);
            if ((mods & m[i].bit) && idx != XKB_MOD_INVALID) dep |= 1u << idx;
        }
        const xkb_mod_index_t caps = xkb_keymap_mod_get_index(L.keymap, XKB_MOD_NAME_CAPS);
        if ((mods & NHAL_MOD_CAPS_LOCK) && caps != XKB_MOD_INVALID) lock |= 1u << caps;
        /* Modifikator-Tasten selbst: Zustand nach dem Ereignis wie bei echten Tasten */
        nhal_key mk = key;
        uint32_t bit = mk == NHAL_KEY_LEFT_SHIFT || mk == NHAL_KEY_RIGHT_SHIFT ? NHAL_MOD_SHIFT
                     : mk == NHAL_KEY_LEFT_CTRL || mk == NHAL_KEY_RIGHT_CTRL   ? NHAL_MOD_CTRL
                     : mk == NHAL_KEY_LEFT_ALT || mk == NHAL_KEY_RIGHT_ALT     ? NHAL_MOD_ALT
                                                                               : 0u;
        if (bit && down) {
            const char* name = bit == NHAL_MOD_SHIFT ? XKB_MOD_NAME_SHIFT : bit == NHAL_MOD_CTRL ? XKB_MOD_NAME_CTRL : XKB_MOD_NAME_ALT;
            const xkb_mod_index_t idx = xkb_keymap_mod_get_index(L.keymap, name);
            if (idx != XKB_MOD_INVALID) dep |= 1u << idx;
        }
        xkb_state_update_mask(st, dep, 0, lock, 0, 0, 0);
    }
    key_event(w, code, down, false, st);
    if (st) xkb_state_unref(st);
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    memset(&L, 0, sizeof L);
    return nhal_evq_init(&L.q, allocator); /* der Compositor wird erst beim ersten Fenster verbunden */
}

static void feature_shutdown(void) {
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
        if (L.win[i].id) win_destroy(L.win[i].id);
    }
    if (L.dpy) {
        if (L.cursor_surface) wl_surface_destroy(L.cursor_surface);
        if (L.theme) wl_cursor_theme_destroy(L.theme);
        if (L.rel) req_destroy(L.rel);
        if (L.rel_mgr) req_destroy(L.rel_mgr);
        if (L.constraints) req_destroy(L.constraints);
        if (L.pointer) wl_pointer_destroy(L.pointer);
        if (L.kbd) wl_keyboard_destroy(L.kbd);
        if (L.touch) wl_touch_destroy(L.touch);
        dnd_reset();
        if (L.sel_offer) wl_data_offer_destroy(L.sel_offer);
        if (L.ddev) wl_data_device_destroy(L.ddev);
        if (L.ddm) wl_data_device_manager_destroy(L.ddm);
        for (uint32_t i = 0; i < MAX_TOOLS; ++i) {
            if (L.tools[i].proxy) wl_proxy_marshal_flags((struct wl_proxy*)L.tools[i].proxy, 1, NULL, 1, WL_MARSHAL_FLAG_DESTROY);
        }
        if (L.tab_seat) req_destroy(L.tab_seat);
        if (L.tab_mgr) wl_proxy_marshal_flags((struct wl_proxy*)L.tab_mgr, 1, NULL, 1, WL_MARSHAL_FLAG_DESTROY);
        if (L.ti) req_destroy(L.ti);
        if (L.ti_mgr) req_destroy(L.ti_mgr);
        if (L.seat) wl_seat_destroy(L.seat);
        if (L.shm) wl_shm_destroy(L.shm);
        for (uint32_t i = 0; i < MAX_OUTPUTS; ++i) {
            if (L.out[i].o) wl_output_destroy(L.out[i].o);
        }
        if (D.ctx) D.unref(D.ctx);
        if (D.lib) dlclose(D.lib);
        memset(&D, 0, sizeof D);
        if (L.deco_mgr) req_destroy(L.deco_mgr);
        if (L.wm) req_destroy(L.wm);
        if (L.comp) wl_compositor_destroy(L.comp);
        if (L.reg) wl_registry_destroy(L.reg);
        wl_display_disconnect(L.dpy);
    }
    if (L.state) xkb_state_unref(L.state);
    if (L.keymap) xkb_keymap_unref(L.keymap);
    if (L.xkb) xkb_context_unref(L.xkb);
    free(L.ti_commit);
    nhal_evq_free(&L.q);
    memset(&L, 0, sizeof L);
}

/* Ist ein Compositor erreichbar? (für die Wahl des Backends) */
bool nhal_linux_wayland_available(void) {
    struct wl_display* d = wl_display_connect(NULL);
    if (!d) return false;
    wl_display_disconnect(d);
    return true;
}

const nhal_window_basic_v1 nhal_linux_wayland_window = {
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

nhal_status nhal_linux_wayland_init(const nhal_allocator* allocator) { return feature_init(allocator); }
void nhal_linux_wayland_shutdown(void) { feature_shutdown(); }
