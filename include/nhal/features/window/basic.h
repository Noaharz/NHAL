/*
 * window.basic, Version 1: Fenster und Ereignisse (Tastatur, Maus, Text,
 * Datei-Drops, Touch, Stift, Fokus, Größe, Beenden).
 *
 * Ablauf pro Frame:
 *     W->poll_events();                       // Ereignisse vom System holen
 *     nhal_input_event e;
 *     while (W->next_event(&e)) { ... }       // abarbeiten
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Fenster haben IDs ab 1. Ereignisse ohne Fenster (QUIT) tragen 0.
 *   - Größen in Punkten; die Pixelgröße für gfx steht in size()/RESIZE.
 *   - WINDOW_CLOSE und QUIT sind Bitten: Nichts schließt von selbst.
 *   - Strings in Ereignissen gelten bis zum nächsten next_event/poll_events.
 *   - Die Warteschlange fasst NHAL_WINDOW_QUEUE Ereignisse. Läuft sie über,
 *     gehen neue verloren und dropped_events() zählt mit.
 *   - Text kommt nur, solange text_input(window, true) gilt (Standard: an).
 *
 * Zeiger fangen, Vollbild, Fensterlage (neu, hinten angehängt; siehe
 * nhal_window_has_control):
 *   set_relative_mouse  an: Zeiger unsichtbar und im Fenster festgehalten,
 *                       MOUSE_MOVE liefert nur noch Bewegung (dx, dy; x, y
 *                       bleiben stehen) – für Kameras. Aus: Zeiger wieder
 *                       frei und sichtbar, an derselben Stelle. Verliert das
 *                       Fenster den Fokus, lässt NHAL den Zeiger los und
 *                       fängt ihn bei Rückkehr wieder.
 *   set_fullscreen      randloses Vollbild auf dem Bildschirm des Fensters
 *                       (Desktop-Auflösung, kein Moduswechsel, macOS ohne
 *                       eigenen Space); RESIZE folgt. Aus: alter Rahmen.
 *   fullscreen          aktueller Zustand.
 *   raise               nach vorn holen, aus dem Dock bzw. der Taskleiste
 *                       wiederherstellen und Fokus anfordern (das System darf
 *                       den Fokus verweigern). Mit NHAL_WINDOW_NO_ACTIVATE
 *                       nur nach vorn, ohne Fokus.
 *
 * NHAL_WINDOW_NO_ACTIVATE (beim Anlegen): Anlegen, show und raise nehmen
 * der aktiven App den Fokus nicht – für Testläufe und Werkzeuge im
 * Hintergrund. Ein Klick ins Fenster gibt ihm wie üblich den Fokus. macOS:
 * Solange nur solche Fenster existieren, hat die App kein Dock-Symbol und
 * keine Menüleiste; das erste normale Fenster ändert das. X11: über
 * _NET_WM_USER_TIME = 0. Wayland und Web: Fenster nehmen ohnehin keinen
 * Fokus; das Flag ändert nichts.
 *   set_position        linke obere Ecke in Punkten, Ursprung oben links auf
 *                       dem Hauptbildschirm; NHAL_WINDOW_CENTERED für beide
 *                       Werte zentriert auf dem Bildschirm des Fensters.
 *
 * Kandidatenfenster der Eingabemethode (neu, hinten angehängt; siehe
 * nhal_window_has_text_rect):
 *   set_text_input_rect  Lage des Textcursors bzw. des Eingabefelds in
 *                        Punkten, relativ zur linken oberen Ecke des
 *                        Fensterinhalts. Dorthin (meist darunter) legt das
 *                        System das Kandidatenfenster für Japanisch,
 *                        Chinesisch, Koreanisch. Bei jeder Bewegung des
 *                        Cursors aufrufen; das ist billig. Ohne Aufruf:
 *                        linke obere Ecke des Fensters. w, h dürfen 0 sein.
 *
 * Mauszeiger und Zwischenablage (neu, hinten angehängt; siehe
 * nhal_window_has_clipboard):
 *   set_cursor          Form des Zeigers über dem Fenster (nhal_window_cursor).
 *                       Ein versteckter Zeiger (set_cursor_visible) bleibt
 *                       versteckt; die Form gilt wieder, sobald er sichtbar ist.
 *   set_clipboard_text  Text in die Zwischenablage des Systems (UTF-8).
 *   clipboard_text      Text aus der Zwischenablage, siehe unten bei der Tabelle.
 *
 * Fensterzustand (neu, hinten angehängt; siehe nhal_window_has_state):
 *   set_state           NHAL_WINDOW_STATE_NORMAL stellt ein maximiertes oder
 *                       minimiertes Fenster wieder her, MAXIMIZED füllt den
 *                       Arbeitsbereich des Bildschirms (ohne Dock bzw.
 *                       Taskleiste, mit Rahmen), MINIMIZED legt es ins Dock
 *                       bzw. die Taskleiste. RESIZE folgt, wenn sich die
 *                       Größe ändert. Aus dem Vollbild heraus beendet
 *                       set_state zuerst das Vollbild. Bei einem versteckten
 *                       Fenster merkt NHAL sich den Zustand und setzt ihn mit
 *                       show(true) – so startet ein Fenster ohne Flackern
 *                       maximiert. MAXIMIZED braucht NHAL_WINDOW_RESIZABLE
 *                       (sonst NHAL_ERR_UNSUPPORTED). Die Systeme setzen den
 *                       Zustand teils mit Animation; state() kann dann kurz
 *                       noch den alten melden.
 *   state               aktueller Zustand (Vollbild zählt nicht dazu, siehe
 *                       fullscreen). Der Nutzer kann ihn jederzeit ändern.
 *
 * Tastennamen (neu, hinten angehängt; siehe nhal_window_has_key_name):
 *   key_name            Beschriftung einer Taste für Menüs zum Belegen von
 *                       Tasten. Zeichentasten (A–Z, 0–9, Satzzeichen,
 *                       NHAL_KEY_INTL_BACKSLASH) liefern das Zeichen, das die
 *                       Taste im aktuellen Tastaturlayout ohne Umschalt
 *                       tippt, als Großbuchstabe – NHAL_KEY_Y heißt auf
 *                       einer deutschen Tastatur "Z", NHAL_KEY_SEMICOLON
 *                       "Ö". Tottasten liefern ihr Zeichen ("^", "´").
 *                       Alle anderen Tasten haben feste englische Namen
 *                       ("Enter", "Left Shift", "F5", "Keypad 7"), die die
 *                       App übersetzen kann. Ausgabe wie bei
 *                       clipboard_text: höchstens capacity-1 Bytes plus
 *                       Null, *out_len = volle Länge ohne Null.
 *
 * Zum Testen und für Replays:
 *   push_event   reiht ein fertiges Ereignis ein (synthetic = true), am
 *                System vorbei.
 *   inject_key   schickt einen Tastendruck durch den Weg der Plattform
 *                (macOS: NSEvent an das Fenster, Web: KeyboardEvent an die
 *                Canvas). Geprüft wird so auch die Übersetzung.
 *
 * Plattformabhängig:
 *   - macOS: alle Funktionen nur im Hauptthread (sonst NHAL_ERR_INVALID_ARGUMENT
 *     bzw. kein Fenster). NHAL richtet NSApplication ein, falls die App das
 *     nicht selbst tut (Menü mit "Beenden", Dock-Symbol). Touch gibt es auf
 *     dem Mac nicht (das Trackpad liefert Maus und Rad), Stifte über
 *     Grafiktabletts schon.
 *   - Linux: Wayland (xdg-shell), wenn WAYLAND_DISPLAY gesetzt ist, sonst X11;
 *     NHAL_WINDOW_BACKEND=wayland|x11 erzwingt eines. native() meldet
 *     WAYLAND bzw. XLIB. Datei-Drops (nur lokale Dateien aus text/uri-list)
 *     unter Wayland und X11 (XDND); Touch, Stift (tablet-v2, dazu wie auf
 *     dem Mac Mausereignisse) und Eingabemethoden (text-input-v3) unter
 *     Wayland.
 *     Wiederholte Tasten kommen als KEY_DOWN mit repeat. X11: scale immer 1,
 *     inject_key über XSendEvent. Wayland: HiDPI über die Ausgaben,
 *     inject_key durch dieselbe xkb-Übersetzung (ein Client kann sich unter
 *     Wayland keine Eingaben schicken), HIDDEN nimmt dem Fenster die Rolle.
 *   - Windows: Win32 mit Per-Monitor-DPI. Datei-Drops (WM_DROPFILES, Pfade
 *     mit '/'), Eingabemethoden (TEXT_EDITING aus WM_IME_COMPOSITION, das
 *     Kompositionsfenster des Systems ist aus), Touch und Stift über
 *     WM_POINTER (ab Windows 8; der Stift zusätzlich als Maus).
 *   - Web: ein Fenster ist eine Canvas (vorhandene per CSS-Selektor oder neu
 *     angelegte). Titel setzt document.title. wait_events kann nicht
 *     blockieren. QUIT gibt es nicht. Abgelegte Dateien schreibt NHAL ins
 *     virtuelle FS unter /drop/ und meldet dann den Pfad.
 *     set_relative_mouse und set_fullscreen fordern Pointer Lock bzw.
 *     Fullscreen an; der Browser erlaubt beides nur nach einer Nutzeraktion
 *     (Klick, Taste) und kann ablehnen – NHAL holt es beim nächsten Klick
 *     nach. raise tut nichts, set_position liefert NHAL_ERR_UNSUPPORTED.
 *   - Wayland: set_position liefert NHAL_ERR_UNSUPPORTED und raise tut
 *     nichts (Lage und Fokus bestimmt der Compositor). Relative Maus über
 *     relative-pointer-v1 und pointer-constraints-v1; fehlen sie,
 *     NHAL_ERR_UNSUPPORTED. Vollbild über xdg_toplevel bzw. libdecor.
 *   - X11: Vollbild und raise über EWMH; ohne Fenstermanager ohne Wirkung.
 *     set_text_input_rect über XNSpotLocation; ob die Eingabemethode es
 *     beachtet, entscheidet sie (XIM mit PreeditNothing).
 *   - Web: set_text_input_rect schiebt das unsichtbare Textfeld, das die
 *     Eingabemethode des Browsers bedient, an die Stelle über der Canvas.
 *   - Zeigerformen: macOS NSCursor (schräge Pfeile öffentlich erst ab macOS
 *     15, davor die Fensterecken-Zeiger des Systems, notfalls das
 *     Fadenkreuz; RESIZE_ALL ist die offene Hand), Windows IDC_*, X11 der
 *     Cursor-Font (schräg: die Eckpfeile), Wayland das Zeiger-Thema
 *     (CSS-Namen, dann die alten X-Namen, sonst der Pfeil), Web CSS cursor.
 *   - Zwischenablage: macOS NSPasteboard, Windows CF_UNICODETEXT (braucht
 *     ein offenes NHAL-Fenster, sonst NHAL_ERR_UNAVAILABLE; hält eine andere
 *     App sie offen, NHAL_ERR_BUSY). Web: Lesen geht im Browser nur
 *     asynchron, clipboard_text liefert daher den zuletzt kopierten oder in
 *     Canvas bzw. Textfeld eingefügten Text; Kopieren schreibt zusätzlich in
 *     die Ablage des Systems, wenn der Browser es erlaubt. X11: Selection
 *     CLIPBOARD über ein unsichtbares Hilfsfenster (UTF8_STRING, STRING);
 *     Lesen wartet höchstens 1 s auf den Besitzer (sonst NHAL_ERR_BUSY), sehr
 *     große Texte (INCR) liefern NHAL_ERR_UNSUPPORTED. Wayland: noch nicht
 *     gebaut, beide Funktionen liefern NHAL_ERR_UNSUPPORTED.
 *   - Fensterzustand: macOS zoom/miniaturize, Windows ShowWindow, X11 über
 *     EWMH (_NET_WM_STATE_MAXIMIZED_*, XIconifyWindow; ohne Fenstermanager
 *     ohne Wirkung), Wayland über xdg_toplevel bzw. libdecor – xdg-shell
 *     meldet Minimieren nicht zurück, state() sagt MINIMIZED, bis das Fenster
 *     wieder den Fokus hat. Web: set_state liefert NHAL_ERR_UNSUPPORTED,
 *     state() immer NORMAL.
 *   - Tastennamen: macOS UCKeyTranslate (nur im Hauptthread), Windows
 *     ToUnicodeEx, X11 und Wayland über xkbcommon mit der aktiven Belegung,
 *     Web über navigator.keyboard.getLayoutMap (nur Chromium; sonst und bis
 *     der Browser geantwortet hat die US-Beschriftung).
 */
#ifndef NHAL_FEATURES_WINDOW_BASIC_H
#define NHAL_FEATURES_WINDOW_BASIC_H

#include "nhal/features/input/events.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NHAL_WINDOW_QUEUE 256u
#define NHAL_WINDOW_CENTERED ((int32_t)0x7FFFFFFF) /* set_position: zentrieren */

enum {
    NHAL_WINDOW_RESIZABLE = 1u << 0,
    NHAL_WINDOW_HIDDEN = 1u << 1,     /* erst mit show() sichtbar */
    NHAL_WINDOW_BORDERLESS = 1u << 2,
    NHAL_WINDOW_HIGH_DPI = 1u << 3,   /* volle Pixeldichte (sonst scale 1) */
    NHAL_WINDOW_NO_ACTIVATE = 1u << 4 /* nimmt beim Zeigen keinen Fokus (siehe oben) */
};

typedef struct nhal_window_desc {
    const char* title;
    uint32_t width, height; /* Punkte; 0 = 1280×720 */
    uint32_t flags;         /* NHAL_WINDOW_* */
    const char* canvas;     /* nur Web: CSS-Selektor einer vorhandenen Canvas; NULL = neu anlegen */
} nhal_window_desc;

/* Werte gleich wie nhal_gfx_surface_kind, damit native() direkt in gfx passt. */
typedef enum nhal_window_native_kind {
    NHAL_WINDOW_NATIVE_NSVIEW = 2, /* handle: NSView* */
    NHAL_WINDOW_NATIVE_CANVAS = 3, /* handle: const char* CSS-Selektor */
    NHAL_WINDOW_NATIVE_XLIB = 4,   /* handle: const nhal_window_xlib* */
    NHAL_WINDOW_NATIVE_HWND = 5,   /* handle: HWND */
    NHAL_WINDOW_NATIVE_WAYLAND = 6 /* handle: const nhal_window_wayland* */
} nhal_window_native_kind;

/* Wayland: wl_display* und wl_surface*; gleiches Layout wie nhal_gfx_wayland. */
typedef struct nhal_window_wayland {
    void* display;
    void* surface;
} nhal_window_wayland;

/* X11 (Xlib): Display* und Window; gleiches Layout wie nhal_gfx_xlib. */
typedef struct nhal_window_xlib {
    void* display;
    unsigned long window;
} nhal_window_xlib;

typedef struct nhal_window_native {
    nhal_window_native_kind kind;
    void* handle;
} nhal_window_native;

typedef struct nhal_window_size {
    uint32_t width, height;             /* Punkte */
    uint32_t pixel_width, pixel_height;
    float scale;
} nhal_window_size;

/* Form des Mauszeigers über dem Fenster (set_cursor). Gilt für das Fenster,
 * bis die nächste Form gesetzt wird; über anderen Fenstern bleibt der Zeiger
 * des Systems. Gibt es eine Form auf einer Plattform nicht, nimmt NHAL die
 * nächstliegende (siehe Plattformen oben) statt eines Fehlers. */
typedef enum nhal_window_cursor {
    NHAL_CURSOR_ARROW = 0,
    NHAL_CURSOR_TEXT,        /* Textcursor (I-Balken) */
    NHAL_CURSOR_HAND,        /* Verweis / anklickbar */
    NHAL_CURSOR_RESIZE_EW,   /* waagerecht ziehen */
    NHAL_CURSOR_RESIZE_NS,   /* senkrecht ziehen */
    NHAL_CURSOR_RESIZE_NESW, /* schräg, rechts oben ↔ links unten */
    NHAL_CURSOR_RESIZE_NWSE, /* schräg, links oben ↔ rechts unten */
    NHAL_CURSOR_RESIZE_ALL,  /* verschieben in alle Richtungen */
    NHAL_CURSOR_NOT_ALLOWED,
    NHAL_CURSOR_COUNT
} nhal_window_cursor;

typedef enum nhal_window_state {
    NHAL_WINDOW_STATE_NORMAL = 0,
    NHAL_WINDOW_STATE_MAXIMIZED = 1,
    NHAL_WINDOW_STATE_MINIMIZED = 2
} nhal_window_state;

typedef struct nhal_window_basic_v1 {
    uint32_t struct_size;

    nhal_status (*create)(const nhal_window_desc* desc, uint32_t* out_id);
    void (*destroy)(uint32_t window);
    nhal_status (*show)(uint32_t window, bool visible);
    nhal_status (*set_title)(uint32_t window, const char* title);
    nhal_status (*set_size)(uint32_t window, uint32_t width, uint32_t height);
    nhal_status (*size)(uint32_t window, nhal_window_size* out);
    /* Natives Objekt hinter dem Fenster. Für Programme gibt es
     * nhal_gfx_window_surface() (nhal/features/gfx/window_surface.h); native()
     * ist für Backends und Tests da, die mit dem System selbst reden müssen. */
    nhal_status (*native)(uint32_t window, nhal_window_native* out);
    bool (*focused)(uint32_t window);

    /* Ereignisse vom System holen (nicht blockierend). */
    void (*poll_events)(void);
    /* Wie poll_events, wartet aber bis zu timeout_ms auf ein Ereignis. true = es kam eins. */
    bool (*wait_events)(uint32_t timeout_ms);
    bool (*next_event)(nhal_input_event* out);
    uint64_t (*dropped_events)(void);

    nhal_status (*text_input)(uint32_t window, bool enabled);
    nhal_status (*set_cursor_visible)(uint32_t window, bool visible);

    nhal_status (*push_event)(const nhal_input_event* event);
    nhal_status (*inject_key)(uint32_t window, nhal_key key, bool down, uint32_t mods);

    /* Hauptschleife, gleich auf allen Plattformen: ruft frame(user) im Takt
     * der Plattform auf, bis es false liefert, danach einmal done(user)
     * (darf NULL sein) zum Aufräumen. Auf nativen Plattformen kehrt run()
     * danach zurück; im Web kehrt es sofort zurück und der Browser ruft frame
     * pro Bild auf. Nach run() also nur noch aus main() zurückkehren und das
     * Aufräumen in done erledigen. frame sollte nicht blockieren; zum Warten
     * ohne Bild wait_events() nehmen. */
    nhal_status (*run)(bool (*frame)(void* user), void (*done)(void* user), void* user);

    /* ── neu, hinten angehängt (nhal_window_has_control) ── */
    nhal_status (*set_relative_mouse)(uint32_t window, bool enabled);
    nhal_status (*set_fullscreen)(uint32_t window, bool enabled);
    bool (*fullscreen)(uint32_t window);
    nhal_status (*raise)(uint32_t window);
    nhal_status (*set_position)(uint32_t window, int32_t x, int32_t y);
    /* ── neu, hinten angehängt (nhal_window_has_text_rect) ── */
    nhal_status (*set_text_input_rect)(uint32_t window, int32_t x, int32_t y, uint32_t w, uint32_t h);
    /* ── neu, hinten angehängt (nhal_window_has_clipboard) ── */
    nhal_status (*set_cursor)(uint32_t window, nhal_window_cursor cursor);
    /* Zwischenablage des Systems als UTF-8-Text (nur im Hauptthread).
     * set_clipboard_text(NULL oder "") leert sie. clipboard_text schreibt
     * höchstens capacity-1 Bytes plus Null nach out und meldet in *out_len
     * die volle Länge ohne Null — mit out = NULL nur die Länge, für den
     * passenden Puffer. Kein Text in der Ablage: *out_len = 0, NHAL_OK. */
    nhal_status (*set_clipboard_text)(const char* utf8);
    nhal_status (*clipboard_text)(char* out, size_t capacity, size_t* out_len);
    /* ── neu, hinten angehängt (nhal_window_has_state) ── */
    nhal_status (*set_state)(uint32_t window, nhal_window_state state);
    nhal_window_state (*state)(uint32_t window);
    /* ── neu, hinten angehängt (nhal_window_has_key_name) ── */
    nhal_status (*key_name)(nhal_key key, char* out, size_t capacity, size_t* out_len);
} nhal_window_basic_v1;

static inline bool nhal_window_has_control(const nhal_window_basic_v1* w) {
    return w && w->struct_size >= offsetof(nhal_window_basic_v1, set_position) + sizeof w->set_position && w->set_position;
}

static inline bool nhal_window_has_text_rect(const nhal_window_basic_v1* w) {
    return w && w->struct_size >= offsetof(nhal_window_basic_v1, set_text_input_rect) + sizeof w->set_text_input_rect &&
           w->set_text_input_rect;
}

static inline bool nhal_window_has_clipboard(const nhal_window_basic_v1* w) {
    return w && w->struct_size >= offsetof(nhal_window_basic_v1, clipboard_text) + sizeof w->clipboard_text &&
           w->clipboard_text;
}

static inline bool nhal_window_has_state(const nhal_window_basic_v1* w) {
    return w && w->struct_size >= offsetof(nhal_window_basic_v1, state) + sizeof w->state && w->state;
}

static inline bool nhal_window_has_key_name(const nhal_window_basic_v1* w) {
    return w && w->struct_size >= offsetof(nhal_window_basic_v1, key_name) + sizeof w->key_name && w->key_name;
}

static inline const nhal_window_basic_v1* nhal_get_window_basic_v1(const nhal_context* ctx) {
    return (const nhal_window_basic_v1*)nhal_get(ctx, NHAL_FEATURE_WINDOW_BASIC, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_WINDOW_BASIC_H */
