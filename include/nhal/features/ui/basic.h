/*
 * ui.basic, Version 1: kleines Immediate-Mode-Toolkit auf gfx2d.batch –
 * Fenster, Text, Buttons, Checkboxen, Radio-Buttons, Slider, Textfelder,
 * Fortschrittsbalken.
 *
 * Plattformunabhängig: zeichnet nur über gfx2d.batch (eingebaute Schrift)
 * und bekommt die Eingaben pro Frame von der App (nhal_ui_input). Woher die
 * kommen (window.basic, input.state, eigene Quelle), ist der UI egal.
 *
 * Ablauf pro Frame:
 *   gfx2d->begin(batch, w, h)
 *   ui->begin_frame(ui, &input)
 *   ui->window_begin(ui, "Titel", &rect, 0);
 *     if (ui->button(ui, "OK")) …
 *   ui->window_end(ui);
 *   ui->end_frame(ui)
 *   gfx2d->end(batch, pass)
 * Widgets geben zurück, ob sich in diesem Frame etwas geändert hat bzw. ob
 * geklickt wurde. Den Zustand (Werte, Fensterrechteck) hält die App.
 *
 * IDs: aus Fenster und Beschriftung. Gleiche Beschriftungen in einem Fenster
 * mit "Text##id" unterscheiden; der Teil ab "##" wird nicht angezeigt.
 *
 * Layout: Widgets stehen untereinander; same_line() setzt das nächste rechts
 * daneben. Fenster werden in Aufrufreihenfolge gezeichnet (das letzte liegt
 * oben) und lassen sich an der Titelleiste ziehen. Ist der Inhalt höher als
 * das Fenster, scrollt das Mausrad ihn (mit Leiste am rechten Rand); die
 * Höhe des Inhalts gilt jeweils aus dem letzten Frame.
 *
 * Farben: 0xAABBGGRR wie gfx2d.batch.
 */
#ifndef NHAL_FEATURES_UI_BASIC_H
#define NHAL_FEATURES_UI_BASIC_H

#include "nhal/features/gfx2d/batch.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_ui nhal_ui;

enum { NHAL_UI_MOUSE_LEFT = 1u << 0, NHAL_UI_MOUSE_RIGHT = 1u << 1 };

/* Tasten, die in diesem Frame gedrückt wurden (mit Tastenwiederholung). */
enum {
    NHAL_UI_KEY_BACKSPACE = 1u << 0,
    NHAL_UI_KEY_DELETE = 1u << 1,
    NHAL_UI_KEY_LEFT = 1u << 2,
    NHAL_UI_KEY_RIGHT = 1u << 3,
    NHAL_UI_KEY_HOME = 1u << 4,
    NHAL_UI_KEY_END = 1u << 5,
    NHAL_UI_KEY_ENTER = 1u << 6,
    NHAL_UI_KEY_ESCAPE = 1u << 7
};

typedef struct nhal_ui_input {
    float width, height;    /* Bildgröße in Pixeln (wie bei gfx2d begin) */
    float mouse_x, mouse_y; /* Pixel; außerhalb des Bildes = keine Maus */
    uint32_t mouse_buttons; /* gerade gedrückt: NHAL_UI_MOUSE_* */
    uint32_t keys;          /* NHAL_UI_KEY_* in diesem Frame */
    const char* text;       /* in diesem Frame getippter Text (UTF-8), NULL = keiner */
    float wheel;            /* Mausrad in Zeilen, positiv = nach oben */
} nhal_ui_input;

typedef struct nhal_ui_style {
    uint32_t scale; /* Schrift (5×8) ganzzahlig vergrößert; 0 = 2 */
    float padding;  /* Innenabstand in Fenstern und Feldern (Pixel) */
    float spacing;  /* Abstand zwischen Widgets */
    uint32_t window_bg, title_bg, title_active, border;
    uint32_t text, text_dim;
    uint32_t frame, frame_hover, frame_active; /* Hintergrund von Buttons und Feldern */
    uint32_t accent;                           /* Haken, Schieber, Balken, Cursor */
} nhal_ui_style;

typedef struct nhal_ui_desc {
    const nhal_gfx2d_batch_v1* gfx2d; /* Tabelle aus nhal_get_gfx2d_batch_v1 */
    nhal_gfx2d_batch* batch;          /* hierhin zeichnet die UI */
    const nhal_ui_style* style;       /* NULL = default_style() */
} nhal_ui_desc;

enum { NHAL_UI_WINDOW_NO_MOVE = 1u << 0, NHAL_UI_WINDOW_NO_TITLE = 1u << 1 };
enum { NHAL_UI_TREE_DEFAULT_OPEN = 1u << 0 }; /* beim ersten Erscheinen offen */
#define NHAL_UI_TABLE_MAX_COLUMNS 16

typedef struct nhal_ui_basic_v1 {
    uint32_t struct_size;
    nhal_status (*create)(const nhal_ui_desc* desc, nhal_ui** out);
    void (*destroy)(nhal_ui* ui);
    void (*default_style)(nhal_ui_style* out);
    void (*set_style)(nhal_ui* ui, const nhal_ui_style* style);

    /* Nach gfx2d begin(); input wird kopiert (text nur bis end_frame benutzt). */
    void (*begin_frame)(nhal_ui* ui, const nhal_ui_input* input);
    void (*end_frame)(nhal_ui* ui);
    /* Liegt die Maus über einem Fenster bzw. läuft eine Bedienung? Dann die
     * Maus nicht an das Spiel weitergeben. Gilt ab dem nächsten Frame. */
    bool (*want_mouse)(const nhal_ui* ui);
    /* Hat ein Textfeld den Fokus? Dann Tasten nicht an das Spiel weitergeben. */
    bool (*want_keyboard)(const nhal_ui* ui);

    /* rect: Lage und Größe in Pixeln; beim Ziehen ändert die UI rect->x/y. */
    void (*window_begin)(nhal_ui* ui, const char* title, nhal_gfx2d_rect* rect, uint32_t flags);
    void (*window_end)(nhal_ui* ui);

    void (*label)(nhal_ui* ui, const char* text);
    bool (*button)(nhal_ui* ui, const char* label);
    bool (*checkbox)(nhal_ui* ui, const char* label, bool* value);
    /* *value bekommt option, wenn angeklickt. */
    bool (*radio)(nhal_ui* ui, const char* label, int* value, int option);
    bool (*slider)(nhal_ui* ui, const char* label, float* value, float min, float max);
    /* buffer: nullterminiertes UTF-8 mit capacity Bytes; Enter oder Escape beendet die Eingabe. */
    bool (*text_input)(nhal_ui* ui, const char* label, char* buffer, size_t capacity);
    /* fraction 0..1; overlay darf NULL sein. */
    void (*progress)(nhal_ui* ui, float fraction, const char* overlay);
    void (*separator)(nhal_ui* ui);
    void (*same_line)(nhal_ui* ui);
    /* Rechteck des zuletzt gesetzten Widgets (z. B. für Tooltips). */
    nhal_gfx2d_rect (*last_item)(const nhal_ui* ui);
    /* Liste mit rows sichtbaren Zeilen, scrollt mit dem Mausrad; Klick wählt.
     * *selected: Index oder −1. true = Auswahl geändert. */
    bool (*listbox)(nhal_ui* ui, const char* label, const char* const* items, int count, int* selected, int rows);

    /* ── Bäume, Tabellen, auswählbare Zeilen (hinten angefügt) ──────────── */
    /* Aufklappbarer Knoten über die ganze Breite; Klick klappt um, der Zustand
     * bleibt über die Frames. true = offen: Dann folgen die eingerückten Kinder
     * und danach tree_pop(). IDs der Kinder hängen vom Elternknoten ab, gleiche
     * Namen in verschiedenen Ästen stören sich also nicht. Bis 16 Ebenen. */
    bool (*tree_node)(nhal_ui* ui, const char* label, uint32_t flags);
    void (*tree_pop)(nhal_ui* ui);
    /* Zeile über die ganze Breite (in Tabellen: der Zelle), hervorgehoben,
     * wenn selected. true = angeklickt; die Auswahl verwaltet die App. */
    bool (*selectable)(nhal_ui* ui, const char* label, bool selected);
    /* Tabelle mit columns Spalten (1–NHAL_UI_TABLE_MAX_COLUMNS). widths: Pixel
     * je Spalte, 0 = Rest gleich verteilt; NULL = alle gleich breit. Jede Zelle
     * beginnt mit table_next_column(); nach der letzten Spalte folgt eine neue
     * Zeile, so hoch wie ihre höchste Zelle. Keine verschachtelten Tabellen. */
    void (*table_begin)(nhal_ui* ui, const char* label, int columns, const float* widths);
    /* Kopfzeile aus columns Namen (füllt eine ganze Zeile). */
    void (*table_header)(nhal_ui* ui, const char* const* names);
    void (*table_next_column)(nhal_ui* ui);
    void (*table_end)(nhal_ui* ui);
    /* Schrift für allen Text, z. B. aus text.truetype bake() + gfx2d font_create();
     * scale wie in gfx2d text() (0 = 1). font NULL = wieder die eingebaute
     * 5×8-Schrift mit style.scale. Die Schrift muss leben, solange sie gilt. */
    void (*set_font)(nhal_ui* ui, const nhal_gfx2d_font* font, float scale);

    /* ── Eingabemethode (hinten angefügt, nhal_ui_has_text_cursor) ─────── */
    /* Textcursor des fokussierten Textfelds aus diesem Frame, in Pixeln wie
     * alle Lagen der UI. false = kein Textfeld hat den Fokus. Nach dem
     * text_input-Aufruf bzw. nach end_frame() abfragen und – durch den scale
     * des Fensters geteilt – an window.basic set_text_input_rect() geben;
     * dann erscheinen die Kandidaten für Japanisch, Chinesisch, Koreanisch
     * am Cursor. */
    bool (*text_cursor)(const nhal_ui* ui, nhal_gfx2d_rect* out);
} nhal_ui_basic_v1;

static inline bool nhal_ui_has_text_cursor(const nhal_ui_basic_v1* u) {
    return u && u->struct_size >= offsetof(nhal_ui_basic_v1, text_cursor) + sizeof u->text_cursor && u->text_cursor;
}

static inline const nhal_ui_basic_v1* nhal_get_ui_basic_v1(const nhal_context* ctx) {
    return (const nhal_ui_basic_v1*)nhal_get(ctx, NHAL_FEATURE_UI_BASIC, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_UI_BASIC_H */
