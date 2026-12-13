/*
 * ui.basic – plattformunabhängig auf gfx2d.batch (eingebaute 5×8-Schrift).
 *
 * Immediate Mode: Jeder Widget-Aufruf legt sein Rechteck fest, prüft die
 * Eingabe und zeichnet sofort in den Batch. Zwischen den Frames merkt sich die
 * UI nur IDs (hot/active/Fokus), die Fensterrechtecke des letzten Frames (für
 * die Frage, welches Fenster oben unter der Maus liegt) und den Cursor im
 * Textfeld.
 */
#include "nhal/features/ui/basic.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

#define MAX_WINDOWS 32u
#define MAX_SCROLL 64u
#define TEXT_MAX 512u
#define MAX_TREE_STATES 256u
#define MAX_TREE_DEPTH 16u

typedef struct win_rect {
    uint32_t id;
    nhal_gfx2d_rect r;
} win_rect;

/* Scrollstand eines Fensters oder einer Liste. */
typedef struct scroll_state {
    uint32_t id;
    float offset;  /* Pixel nach unten */
    float content; /* Höhe des Inhalts im letzten Frame */
} scroll_state;

typedef struct tree_state {
    uint32_t id;
    bool open;
} tree_state;

typedef struct table_state {
    bool on;
    int cols, col;
    float x[NHAL_UI_TABLE_MAX_COLUMNS + 1]; /* Spaltengrenzen */
    float top, row_top, row_bottom;
    float saved_x, saved_w;
    nhal_gfx2d_rect saved_clip;
} table_state;

struct nhal_ui {
    const nhal_gfx2d_batch_v1* g;
    nhal_gfx2d_batch* b;
    const nhal_gfx2d_font* font;
    float font_scale; /* 0 = st.scale (eingebaute Schrift) */
    nhal_ui_style st;
    float glyph_h, row;

    nhal_ui_input in;
    bool mouse_in, down, pressed, released, was_down;

    uint32_t active, focus;
    size_t caret;
    bool caret_valid;          /* Textcursor in diesem Frame gezeichnet */
    nhal_gfx2d_rect caret_rect;
    bool focus_seen, focus_clicked;
    float drag_dx, drag_dy;

    win_rect prev[MAX_WINDOWS], cur[MAX_WINDOWS];
    scroll_state scroll[MAX_SCROLL];
    bool wheel_used; /* eine Liste hat das Rad in diesem Frame genommen */
    scroll_state* win_scroll; /* des aktuellen Fensters */
    nhal_gfx2d_rect body;     /* Inhaltsbereich des aktuellen Fensters */
    uint32_t nprev, ncur;
    uint32_t hover_window; /* oberstes Fenster unter der Maus, 0 = keins */
    bool want_mouse;

    /* aktuelles Fenster (0 = Bildschirm) */
    uint32_t win_id;
    nhal_gfx2d_rect clip;
    float content_x, content_w, cy;
    bool same;
    nhal_gfx2d_rect last;

    tree_state trees[MAX_TREE_STATES];
    uint32_t tree_stack[MAX_TREE_DEPTH];
    uint32_t tree_depth;
    table_state table;
};

static const nhal_allocator* g_alloc;

/* ── Hilfen ────────────────────────────────────────────────────────────── */

static uint32_t hash(const char* s, uint32_t seed) {
    uint32_t h = 2166136261u ^ seed;
    for (; s && *s; ++s) h = (h ^ (unsigned char)*s) * 16777619u;
    return h ? h : 1u;
}

/* Sichtbarer Teil einer Beschriftung (bis "##"). */
static const char* visible(const char* label, char* buf, size_t cap) {
    if (!label) return "";
    const char* cut = strstr(label, "##");
    if (!cut) return label;
    size_t n = (size_t)(cut - label);
    if (n >= cap) n = cap - 1u;
    memcpy(buf, label, n);
    buf[n] = '\0';
    return buf;
}

static bool inside(const nhal_gfx2d_rect* r, float x, float y) {
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

static nhal_gfx2d_rect intersect(nhal_gfx2d_rect a, nhal_gfx2d_rect b) {
    const float x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    const float x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    const float y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    nhal_gfx2d_rect r = { x0, y0, x1 > x0 ? x1 - x0 : 0.0f, y1 > y0 ? y1 - y0 : 0.0f };
    return r;
}

static scroll_state* scroll_of(nhal_ui* ui, uint32_t id) {
    scroll_state* free_slot = NULL;
    for (uint32_t i = 0; i < MAX_SCROLL; ++i) {
        if (ui->scroll[i].id == id) return &ui->scroll[i];
        if (!ui->scroll[i].id && !free_slot) free_slot = &ui->scroll[i];
    }
    if (!free_slot) free_slot = &ui->scroll[id % MAX_SCROLL]; /* voll: einen verdrängen */
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->id = id;
    return free_slot;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static float text_scale(const nhal_ui* ui) { return ui->font_scale > 0.0f ? ui->font_scale : (float)ui->st.scale; }

static float text_w(nhal_ui* ui, const char* s) { return ui->g->measure(ui->b, ui->font, text_scale(ui), s, NULL); }

static void text_at(nhal_ui* ui, float x, float y, uint32_t color, const char* s) {
    ui->g->text(ui->b, ui->font, x, y, text_scale(ui), color, s);
}

static void fill(nhal_ui* ui, nhal_gfx2d_rect r, uint32_t color) { ui->g->rect(ui->b, r.x, r.y, r.w, r.h, color); }

static void outline(nhal_ui* ui, nhal_gfx2d_rect r, uint32_t color) {
    const float t = (float)ui->st.scale * 0.5f > 1.0f ? (float)ui->st.scale * 0.5f : 1.0f;
    ui->g->rect(ui->b, r.x, r.y, r.w, t, color);
    ui->g->rect(ui->b, r.x, r.y + r.h - t, r.w, t, color);
    ui->g->rect(ui->b, r.x, r.y, t, r.h, color);
    ui->g->rect(ui->b, r.x + r.w - t, r.y, t, r.h, color);
}

/* Nächstes Widget-Rechteck (w × h) im Layout. */
static nhal_gfx2d_rect place(nhal_ui* ui, float w, float h) {
    nhal_gfx2d_rect r;
    if (ui->same) {
        r.x = ui->last.x + ui->last.w + ui->st.spacing;
        r.y = ui->last.y;
    } else {
        r.x = ui->content_x;
        r.y = ui->cy;
    }
    r.w = w;
    r.h = h;
    const float bottom = r.y + h + ui->st.spacing;
    if (bottom > ui->cy) ui->cy = bottom;
    ui->same = false;
    ui->last = r;
    return r;
}

/* Darf das Widget im Rechteck r die Maus sehen? */
static bool hovered(const nhal_ui* ui, const nhal_gfx2d_rect* r) {
    if (!ui->mouse_in || !inside(r, ui->in.mouse_x, ui->in.mouse_y)) return false;
    if (!inside(&ui->clip, ui->in.mouse_x, ui->in.mouse_y)) return false;
    return ui->hover_window == ui->win_id;
}

/* Klick-Logik: true, wenn auf dem Widget losgelassen wurde, das gedrückt war. */
static bool clicked(nhal_ui* ui, uint32_t id, bool hover) {
    if (hover && ui->pressed && !ui->active) ui->active = id;
    return ui->released && ui->active == id && hover;
}

static uint32_t frame_color(const nhal_ui* ui, uint32_t id, bool hover) {
    if (ui->active == id) return ui->st.frame_active;
    return hover ? ui->st.frame_hover : ui->st.frame;
}

/* Innerhalb eines Baums hängt die ID vom Elternknoten ab. */
static uint32_t widget_id(const nhal_ui* ui, const char* label) {
    const uint32_t parent = ui->tree_depth ? ui->tree_stack[ui->tree_depth - 1u] : 0u;
    return hash(label, ui->win_id * 2654435761u ^ parent);
}

/* ── Stil, Anlegen ─────────────────────────────────────────────────────── */

static void ui_default_style(nhal_ui_style* s) {
    if (!s) return;
    s->scale = 2;
    s->padding = 8.0f;
    s->spacing = 6.0f;
    s->window_bg = 0xF0282420u;
    s->title_bg = 0xFF3C3430u;
    s->title_active = 0xFF6A4A30u;
    s->border = 0xFF5A5450u;
    s->text = 0xFFF0F0F0u;
    s->text_dim = 0xFFA0A0A0u;
    s->frame = 0xFF4A4440u;
    s->frame_hover = 0xFF5E5650u;
    s->frame_active = 0xFF786E66u;
    s->accent = 0xFFE09A3Cu;
}

static void update_metrics(nhal_ui* ui);

static void apply_style(nhal_ui* ui, const nhal_ui_style* s) {
    if (s) ui->st = *s;
    else ui_default_style(&ui->st);
    if (!ui->st.scale) ui->st.scale = 2;
    update_metrics(ui);
}

/* Zeilenhöhe aus der aktuellen Schrift. */
static void update_metrics(nhal_ui* ui) {
    float h = 0.0f;
    ui->g->measure(ui->b, ui->font, text_scale(ui), "Ag", &h);
    ui->glyph_h = h > 0.0f ? h : 8.0f * (float)ui->st.scale;
    ui->row = ui->glyph_h + ui->st.padding;
}

static nhal_status ui_create(const nhal_ui_desc* d, nhal_ui** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!d || !d->gfx2d || !d->batch) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "gfx2d oder batch fehlt");
    nhal_ui* ui = (nhal_ui*)g_alloc->alloc(g_alloc->user, sizeof *ui, _Alignof(nhal_ui));
    if (!ui) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die UI");
    memset(ui, 0, sizeof *ui);
    ui->g = d->gfx2d;
    ui->b = d->batch;
    ui->font = d->gfx2d->font_builtin(d->batch);
    apply_style(ui, d->style);
    *out = ui;
    return nhal_status_ok();
}

static void ui_destroy(nhal_ui* ui) {
    if (ui) g_alloc->free(g_alloc->user, ui, sizeof *ui);
}

static void ui_set_style(nhal_ui* ui, const nhal_ui_style* s) {
    if (ui) apply_style(ui, s);
}

static void ui_set_font(nhal_ui* ui, const nhal_gfx2d_font* font, float scale) {
    if (!ui) return;
    ui->font = font ? font : ui->g->font_builtin(ui->b);
    ui->font_scale = font ? (scale > 0.0f ? scale : 1.0f) : 0.0f;
    update_metrics(ui);
}

/* ── Frame ─────────────────────────────────────────────────────────────── */

static void root_area(nhal_ui* ui) {
    ui->win_id = 0;
    ui->clip = (nhal_gfx2d_rect){ 0, 0, ui->in.width, ui->in.height };
    ui->content_x = ui->st.padding;
    ui->content_w = ui->in.width - 2.0f * ui->st.padding;
    ui->cy = ui->st.padding;
    ui->same = false;
    ui->tree_depth = 0;
    ui->table.on = false;
}

static void ui_begin_frame(nhal_ui* ui, const nhal_ui_input* in) {
    if (!ui || !in) return;
    ui->in = *in;
    ui->caret_valid = false;
    ui->mouse_in = in->mouse_x >= 0 && in->mouse_y >= 0 && in->mouse_x < in->width && in->mouse_y < in->height;
    ui->down = (in->mouse_buttons & NHAL_UI_MOUSE_LEFT) != 0;
    ui->pressed = ui->down && !ui->was_down;
    ui->released = !ui->down && ui->was_down;
    ui->was_down = ui->down;
    ui->hover_window = 0;
    for (uint32_t i = 0; i < ui->nprev && ui->mouse_in; ++i) {
        if (inside(&ui->prev[i].r, in->mouse_x, in->mouse_y)) ui->hover_window = ui->prev[i].id;
    }
    ui->ncur = 0;
    ui->focus_seen = ui->focus_clicked = false;
    ui->wheel_used = false;
    ui->win_scroll = NULL;
    memset(&ui->last, 0, sizeof ui->last);
    root_area(ui);
}

static void ui_end_frame(nhal_ui* ui) {
    if (!ui) return;
    memcpy(ui->prev, ui->cur, ui->ncur * sizeof ui->cur[0]);
    ui->nprev = ui->ncur;
    if (ui->pressed && !ui->focus_clicked) ui->focus = 0; /* Klick daneben beendet die Eingabe */
    if (!ui->focus_seen) ui->focus = 0;
    ui->want_mouse = ui->hover_window != 0 || ui->active != 0;
    if (!ui->down) ui->active = 0;
}

static bool ui_want_mouse(const nhal_ui* ui) { return ui && (ui->want_mouse || ui->active != 0); }
static bool ui_want_keyboard(const nhal_ui* ui) { return ui && ui->focus != 0; }

static bool ui_text_cursor(const nhal_ui* ui, nhal_gfx2d_rect* out) {
    if (!ui || !out || !ui->caret_valid || !ui->focus) return false;
    *out = ui->caret_rect;
    return true;
}

/* ── Fenster ───────────────────────────────────────────────────────────── */

static void ui_window_begin(nhal_ui* ui, const char* title, nhal_gfx2d_rect* rect, uint32_t flags) {
    if (!ui || !rect) return;
    const uint32_t id = hash(title, 0x9E3779B9u);
    const float th = (flags & NHAL_UI_WINDOW_NO_TITLE) ? 0.0f : ui->glyph_h + ui->st.padding;
    const nhal_gfx2d_rect bar = { rect->x, rect->y, rect->w, th };
    const bool over_bar = ui->mouse_in && ui->hover_window == id && inside(&bar, ui->in.mouse_x, ui->in.mouse_y);
    if (!(flags & NHAL_UI_WINDOW_NO_MOVE) && th > 0.0f) {
        if (over_bar && ui->pressed && !ui->active) {
            ui->active = id;
            ui->drag_dx = ui->in.mouse_x - rect->x;
            ui->drag_dy = ui->in.mouse_y - rect->y;
        }
        if (ui->active == id && ui->down) {
            rect->x = ui->in.mouse_x - ui->drag_dx;
            rect->y = ui->in.mouse_y - ui->drag_dy;
        }
    }
    if (ui->ncur < MAX_WINDOWS) ui->cur[ui->ncur++] = (win_rect){ id, *rect };

    ui->g->set_clip(ui->b, NULL);
    fill(ui, *rect, ui->st.window_bg);
    if (th > 0.0f) {
        char buf[TEXT_MAX];
        fill(ui, (nhal_gfx2d_rect){ rect->x, rect->y, rect->w, th }, ui->active == id ? ui->st.title_active : ui->st.title_bg);
        const nhal_gfx2d_rect tclip = intersect(bar, (nhal_gfx2d_rect){ 0, 0, ui->in.width, ui->in.height });
        ui->g->set_clip(ui->b, &tclip);
        text_at(ui, rect->x + ui->st.padding, rect->y + ui->st.padding * 0.5f, ui->st.text, visible(title, buf, sizeof buf));
        ui->g->set_clip(ui->b, NULL);
    }
    outline(ui, *rect, ui->st.border);

    ui->win_id = id;
    const nhal_gfx2d_rect body = { rect->x, rect->y + th, rect->w, rect->h - th };
    ui->body = body;
    ui->clip = intersect(body, (nhal_gfx2d_rect){ 0, 0, ui->in.width, ui->in.height });
    ui->g->set_clip(ui->b, &ui->clip);
    scroll_state* sc = scroll_of(ui, id);
    sc->offset = clampf(sc->offset, 0.0f, sc->content > body.h ? sc->content - body.h : 0.0f);
    ui->win_scroll = sc;
    const bool has_bar = sc->content > body.h;
    ui->tree_depth = 0;
    ui->table.on = false;
    ui->content_x = rect->x + ui->st.padding;
    ui->content_w = rect->w - 2.0f * ui->st.padding - (has_bar ? 2.0f * (float)ui->st.scale + ui->st.spacing : 0.0f);
    ui->cy = rect->y + th + ui->st.padding - sc->offset;
    ui->same = false;
}

static void ui_window_end(nhal_ui* ui) {
    if (!ui) return;
    scroll_state* sc = ui->win_scroll;
    if (sc) {
        const nhal_gfx2d_rect b = ui->body;
        sc->content = ui->cy + sc->offset - b.y + ui->st.padding - ui->st.spacing;
        const float range = sc->content > b.h ? sc->content - b.h : 0.0f;
        if (range > 0.0f && !ui->wheel_used && ui->in.wheel != 0.0f && ui->hover_window == ui->win_id &&
            ui->mouse_in && inside(&b, ui->in.mouse_x, ui->in.mouse_y))
            sc->offset = clampf(sc->offset - ui->in.wheel * ui->row, 0.0f, range);
        if (range > 0.0f) { /* Leiste am rechten Rand */
            const float w = 2.0f * (float)ui->st.scale;
            const float h = b.h * b.h / sc->content;
            const float y = b.y + (b.h - h) * (sc->offset / range);
            fill(ui, (nhal_gfx2d_rect){ b.x + b.w - w - 2.0f, y, w, h }, ui->st.frame_active);
        }
    }
    ui->g->set_clip(ui->b, NULL);
    root_area(ui);
    ui->win_scroll = NULL;
}

/* ── Widgets ───────────────────────────────────────────────────────────── */

static void ui_label(nhal_ui* ui, const char* s) {
    if (!ui || !s) return;
    float h = 0.0f;
    const float w = ui->g->measure(ui->b, ui->font, text_scale(ui), s, &h);
    const nhal_gfx2d_rect r = place(ui, w, h > ui->glyph_h ? h : ui->glyph_h);
    text_at(ui, r.x, r.y, ui->st.text, s);
}

static bool ui_button(nhal_ui* ui, const char* label) {
    if (!ui) return false;
    char buf[TEXT_MAX];
    const char* shown = visible(label, buf, sizeof buf);
    const uint32_t id = widget_id(ui, label);
    const float tw = text_w(ui, shown);
    const nhal_gfx2d_rect r = place(ui, tw + 2.0f * ui->st.padding, ui->row);
    const bool hover = hovered(ui, &r);
    const bool hit = clicked(ui, id, hover);
    fill(ui, r, frame_color(ui, id, hover));
    text_at(ui, r.x + ui->st.padding, r.y + ui->st.padding * 0.5f, ui->st.text, shown);
    return hit;
}

/* Kästchen mit Beschriftung; round = Radio (kleinerer Innenpunkt). */
static bool box_widget(nhal_ui* ui, const char* label, bool on, bool round) {
    char buf[TEXT_MAX];
    const char* shown = visible(label, buf, sizeof buf);
    const uint32_t id = widget_id(ui, label);
    const float box = ui->row;
    const float tw = text_w(ui, shown);
    const nhal_gfx2d_rect r = place(ui, box + (tw > 0 ? ui->st.spacing + tw : 0.0f), ui->row);
    const bool hover = hovered(ui, &r);
    const bool hit = clicked(ui, id, hover);
    const nhal_gfx2d_rect b = { r.x, r.y, box, box };
    fill(ui, b, frame_color(ui, id, hover));
    if (on) {
        const float inset = round ? box * 0.3f : box * 0.2f;
        fill(ui, (nhal_gfx2d_rect){ b.x + inset, b.y + inset, box - 2.0f * inset, box - 2.0f * inset }, ui->st.accent);
    }
    text_at(ui, r.x + box + ui->st.spacing, r.y + ui->st.padding * 0.5f, ui->st.text, shown);
    return hit;
}

static bool ui_checkbox(nhal_ui* ui, const char* label, bool* value) {
    if (!ui || !value) return false;
    if (!box_widget(ui, label, *value, false)) return false;
    *value = !*value;
    return true;
}

static bool ui_radio(nhal_ui* ui, const char* label, int* value, int option) {
    if (!ui || !value) return false;
    if (!box_widget(ui, label, *value == option, true) || *value == option) return false;
    *value = option;
    return true;
}

static float field_width(const nhal_ui* ui) {
    const float w = ui->content_w * 0.6f;
    return w > 6.0f * ui->row ? w : 6.0f * ui->row;
}

static bool ui_slider(nhal_ui* ui, const char* label, float* value, float min, float max) {
    if (!ui || !value || !(max > min)) return false;
    char buf[TEXT_MAX];
    const char* shown = visible(label, buf, sizeof buf);
    const uint32_t id = widget_id(ui, label);
    const float fw = field_width(ui);
    const float tw = text_w(ui, shown);
    const nhal_gfx2d_rect r = place(ui, fw + (tw > 0 ? ui->st.spacing + tw : 0.0f), ui->row);
    const nhal_gfx2d_rect track = { r.x, r.y, fw, ui->row };
    const bool hover = hovered(ui, &track);
    if (hover && ui->pressed && !ui->active) ui->active = id;
    bool changed = false;
    const float knob = ui->row * 0.5f;
    if (ui->active == id && ui->down) {
        float t = (ui->in.mouse_x - track.x - knob * 0.5f) / (track.w - knob);
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        const float v = min + t * (max - min);
        if (v != *value) {
            *value = v;
            changed = true;
        }
    }
    float t = (*value - min) / (max - min);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    fill(ui, track, frame_color(ui, id, hover));
    fill(ui, (nhal_gfx2d_rect){ track.x + t * (track.w - knob), track.y, knob, track.h }, ui->st.accent);
    char num[32];
    snprintf(num, sizeof num, "%.2f", (double)*value);
    text_at(ui, track.x + (track.w - text_w(ui, num)) * 0.5f, r.y + ui->st.padding * 0.5f, ui->st.text, num);
    text_at(ui, r.x + fw + ui->st.spacing, r.y + ui->st.padding * 0.5f, ui->st.text, shown);
    return changed;
}

static size_t bounded_len(const char* s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) ++n;
    return n;
}

/* Länge des UTF-8-Zeichens, das bei s beginnt. */
static size_t utf8_len(unsigned char c) { return c < 0x80u ? 1u : c < 0xE0u ? 2u : c < 0xF0u ? 3u : 4u; }

static size_t utf8_prev(const char* s, size_t at) {
    if (!at) return 0;
    --at;
    while (at && ((unsigned char)s[at] & 0xC0u) == 0x80u) --at;
    return at;
}

static bool ui_text_input(nhal_ui* ui, const char* label, char* buf, size_t cap) {
    if (!ui || !buf || !cap) return false;
    char lbuf[TEXT_MAX];
    const char* shown = visible(label, lbuf, sizeof lbuf);
    const uint32_t id = widget_id(ui, label);
    const float fw = field_width(ui);
    const float tw = text_w(ui, shown);
    const nhal_gfx2d_rect r = place(ui, fw + (tw > 0 ? ui->st.spacing + tw : 0.0f), ui->row);
    const nhal_gfx2d_rect field = { r.x, r.y, fw, ui->row };
    const bool hover = hovered(ui, &field);
    size_t len = bounded_len(buf, cap - 1u);
    buf[len] = '\0';
    if (hover && ui->pressed) {
        ui->focus = id;
        ui->caret = len;
        ui->focus_clicked = true;
    }
    bool changed = false;
    if (ui->focus == id) {
        ui->focus_seen = true;
        if (ui->caret > len) ui->caret = len;
        /* erst Tasten, dann Text: Pos1 + "X" setzt X an den Anfang */
        const uint32_t k = ui->in.keys;
        if ((k & NHAL_UI_KEY_BACKSPACE) && ui->caret > 0) {
            const size_t p = utf8_prev(buf, ui->caret);
            memmove(buf + p, buf + ui->caret, len - ui->caret + 1u);
            len -= ui->caret - p;
            ui->caret = p;
            changed = true;
        }
        if ((k & NHAL_UI_KEY_DELETE) && ui->caret < len) {
            const size_t n = utf8_len((unsigned char)buf[ui->caret]);
            memmove(buf + ui->caret, buf + ui->caret + n, len - ui->caret - n + 1u);
            len -= n;
            changed = true;
        }
        if ((k & NHAL_UI_KEY_LEFT) && ui->caret > 0) ui->caret = utf8_prev(buf, ui->caret);
        if ((k & NHAL_UI_KEY_RIGHT) && ui->caret < len) ui->caret += utf8_len((unsigned char)buf[ui->caret]);
        if (k & NHAL_UI_KEY_HOME) ui->caret = 0;
        if (k & NHAL_UI_KEY_END) ui->caret = len;
        const char* t = ui->in.text;
        while (t && *t) {
            const size_t n = utf8_len((unsigned char)*t);
            if (bounded_len(t, n) < n) break;
            if ((unsigned char)*t >= 0x20u && len + n < cap) {
                memmove(buf + ui->caret + n, buf + ui->caret, len - ui->caret + 1u);
                memcpy(buf + ui->caret, t, n);
                ui->caret += n;
                len += n;
                changed = true;
            }
            t += n;
        }
        if (k & (NHAL_UI_KEY_ENTER | NHAL_UI_KEY_ESCAPE)) ui->focus = 0;
    }
    const bool focused = ui->focus == id;
    fill(ui, field, focused ? ui->st.frame_active : hover ? ui->st.frame_hover : ui->st.frame);
    const nhal_gfx2d_rect inner = intersect((nhal_gfx2d_rect){ field.x + 2.0f, field.y, field.w - 4.0f, field.h }, ui->clip);
    ui->g->set_clip(ui->b, &inner);
    const float tx = field.x + ui->st.padding, ty = r.y + ui->st.padding * 0.5f;
    text_at(ui, tx, ty, ui->st.text, buf);
    if (focused) {
        char prefix[TEXT_MAX];
        size_t n = ui->caret < sizeof prefix - 1u ? ui->caret : sizeof prefix - 1u;
        memcpy(prefix, buf, n);
        prefix[n] = '\0';
        const float cx = tx + text_w(ui, prefix);
        fill(ui, (nhal_gfx2d_rect){ cx, ty, (float)ui->st.scale, ui->glyph_h }, ui->st.accent);
        ui->caret_rect = (nhal_gfx2d_rect){ cx, ty, (float)ui->st.scale, ui->glyph_h };
        ui->caret_valid = true;
    }
    ui->g->set_clip(ui->b, &ui->clip);
    text_at(ui, r.x + fw + ui->st.spacing, ty, ui->st.text, shown);
    return changed;
}

static void ui_progress(nhal_ui* ui, float f, const char* overlay) {
    if (!ui) return;
    f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    const nhal_gfx2d_rect r = place(ui, ui->content_w, ui->row);
    fill(ui, r, ui->st.frame);
    fill(ui, (nhal_gfx2d_rect){ r.x, r.y, r.w * f, r.h }, ui->st.accent);
    if (overlay) text_at(ui, r.x + (r.w - text_w(ui, overlay)) * 0.5f, r.y + ui->st.padding * 0.5f, ui->st.text, overlay);
}

static void ui_separator(nhal_ui* ui) {
    if (!ui) return;
    const nhal_gfx2d_rect r = place(ui, ui->content_w, (float)ui->st.scale);
    fill(ui, r, ui->st.border);
}

static void ui_same_line(nhal_ui* ui) {
    if (ui && ui->last.w > 0.0f) ui->same = true;
}

static bool ui_listbox(nhal_ui* ui, const char* label, const char* const* items, int count, int* selected, int rows) {
    if (!ui || !selected || count < 0 || (count && !items)) return false;
    if (rows < 1) rows = 5;
    char buf[TEXT_MAX];
    const char* shown = visible(label, buf, sizeof buf);
    const uint32_t id = widget_id(ui, label);
    const float line = ui->glyph_h + ui->st.padding * 0.5f;
    const float fw = field_width(ui);
    const float tw = text_w(ui, shown);
    const nhal_gfx2d_rect r = place(ui, fw + (tw > 0 ? ui->st.spacing + tw : 0.0f), line * (float)rows + 4.0f);
    const nhal_gfx2d_rect box = { r.x, r.y, fw, r.h };
    const bool hover = hovered(ui, &box);
    scroll_state* sc = scroll_of(ui, id);
    sc->content = line * (float)count;
    const float range = sc->content > box.h - 4.0f ? sc->content - (box.h - 4.0f) : 0.0f;
    if (hover && ui->in.wheel != 0.0f && range > 0.0f) {
        sc->offset -= ui->in.wheel * line;
        ui->wheel_used = true;
    }
    sc->offset = clampf(sc->offset, 0.0f, range);
    bool changed = false;
    const bool hit = clicked(ui, id, hover);
    if (hit) {
        const int i = (int)((ui->in.mouse_y - box.y - 2.0f + sc->offset) / line);
        if (i >= 0 && i < count && i != *selected) {
            *selected = i;
            changed = true;
        }
    }
    fill(ui, box, ui->st.frame);
    const nhal_gfx2d_rect inner = intersect((nhal_gfx2d_rect){ box.x, box.y + 2.0f, box.w, box.h - 4.0f }, ui->clip);
    ui->g->set_clip(ui->b, &inner);
    const int first = (int)(sc->offset / line);
    for (int i = first; i < count && i <= first + rows; ++i) {
        const float y = box.y + 2.0f + (float)i * line - sc->offset;
        if (i == *selected) fill(ui, (nhal_gfx2d_rect){ box.x, y, box.w, line }, ui->st.accent);
        else if (hover && ui->in.mouse_y >= y && ui->in.mouse_y < y + line)
            fill(ui, (nhal_gfx2d_rect){ box.x, y, box.w, line }, ui->st.frame_hover);
        text_at(ui, box.x + ui->st.padding, y + ui->st.padding * 0.25f, ui->st.text, items[i] ? items[i] : "");
    }
    if (range > 0.0f) {
        const float w = 2.0f * (float)ui->st.scale, ih = box.h - 4.0f;
        const float h = ih * ih / sc->content;
        fill(ui, (nhal_gfx2d_rect){ box.x + box.w - w - 2.0f, box.y + 2.0f + (ih - h) * (sc->offset / range), w, h },
             ui->st.frame_active);
    }
    ui->g->set_clip(ui->b, &ui->clip);
    text_at(ui, r.x + fw + ui->st.spacing, r.y + ui->st.padding * 0.5f, ui->st.text, shown);
    return changed;
}

/* ── Bäume ──────────────────────────────────────────────────────────── */

static tree_state* tree_of(nhal_ui* ui, uint32_t id, bool default_open) {
    tree_state* free_slot = NULL;
    for (uint32_t i = 0; i < MAX_TREE_STATES; ++i) {
        if (ui->trees[i].id == id) return &ui->trees[i];
        if (!ui->trees[i].id && !free_slot) free_slot = &ui->trees[i];
    }
    if (!free_slot) free_slot = &ui->trees[id % MAX_TREE_STATES]; /* voll: einen verdrängen */
    free_slot->id = id;
    free_slot->open = default_open;
    return free_slot;
}

static float tree_indent(const nhal_ui* ui) { return ui->glyph_h; }

static bool ui_tree_node(nhal_ui* ui, const char* label, uint32_t flags) {
    if (!ui) return false;
    char buf[TEXT_MAX];
    const char* shown = visible(label, buf, sizeof buf);
    const uint32_t id = widget_id(ui, label);
    tree_state* t = tree_of(ui, id, (flags & NHAL_UI_TREE_DEFAULT_OPEN) != 0);
    const nhal_gfx2d_rect r = place(ui, ui->content_w, ui->row);
    const bool hover = hovered(ui, &r);
    if (clicked(ui, id, hover)) t->open = !t->open;
    if (hover || ui->active == id) fill(ui, r, frame_color(ui, id, hover));
    /* Pfeil als Quadrat bzw. Balken: zu = ausgefülltes Kästchen, offen = flacher Balken */
    const float s = (float)ui->st.scale, m = ui->glyph_h * 0.5f;
    const float mx = r.x + ui->st.padding * 0.5f, my = r.y + (r.h - m) * 0.5f;
    if (t->open) fill(ui, (nhal_gfx2d_rect){ mx, my + m * 0.5f - s * 0.5f, m, s }, ui->st.text);
    else {
        fill(ui, (nhal_gfx2d_rect){ mx, my + m * 0.5f - s * 0.5f, m, s }, ui->st.text);
        fill(ui, (nhal_gfx2d_rect){ mx + m * 0.5f - s * 0.5f, my, s, m }, ui->st.text);
    }
    text_at(ui, mx + m + ui->st.padding * 0.5f, r.y + ui->st.padding * 0.5f, ui->st.text, shown);
    if (t->open) {
        if (ui->tree_depth < MAX_TREE_DEPTH) ui->tree_stack[ui->tree_depth] = id;
        ++ui->tree_depth;
        ui->content_x += tree_indent(ui);
        ui->content_w -= tree_indent(ui);
    }
    return t->open;
}

static void ui_tree_pop(nhal_ui* ui) {
    if (!ui || !ui->tree_depth) return;
    --ui->tree_depth;
    ui->content_x -= tree_indent(ui);
    ui->content_w += tree_indent(ui);
}

static bool ui_selectable(nhal_ui* ui, const char* label, bool selected) {
    if (!ui) return false;
    char buf[TEXT_MAX];
    const char* shown = visible(label, buf, sizeof buf);
    const uint32_t id = widget_id(ui, label);
    const nhal_gfx2d_rect r = place(ui, ui->content_w, ui->row);
    const bool hover = hovered(ui, &r);
    const bool hit = clicked(ui, id, hover);
    if (selected) fill(ui, r, ui->st.accent);
    else if (hover || ui->active == id) fill(ui, r, frame_color(ui, id, hover));
    text_at(ui, r.x + ui->st.padding * 0.5f, r.y + ui->st.padding * 0.5f, ui->st.text, shown);
    return hit;
}

/* ── Tabellen ─────────────────────────────────────────────────────────── */

static void ui_table_begin(nhal_ui* ui, const char* label, int columns, const float* widths) {
    (void)label;
    if (!ui || ui->table.on || columns < 1 || columns > NHAL_UI_TABLE_MAX_COLUMNS) return;
    table_state* t = &ui->table;
    float fixed = 0.0f;
    int flexible = 0;
    for (int i = 0; i < columns; ++i) {
        const float w = widths ? widths[i] : 0.0f;
        if (w > 0.0f) fixed += w;
        else ++flexible;
    }
    const float rest = ui->content_w > fixed ? ui->content_w - fixed : 0.0f;
    t->x[0] = ui->content_x;
    for (int i = 0; i < columns; ++i) {
        const float w = widths && widths[i] > 0.0f ? widths[i] : rest / (float)(flexible ? flexible : 1);
        t->x[i + 1] = t->x[i] + w;
    }
    t->cols = columns;
    t->col = -1;
    t->saved_x = ui->content_x;
    t->saved_w = ui->content_w;
    t->saved_clip = ui->clip;
    t->top = t->row_top = t->row_bottom = ui->cy;
    t->on = true;
    ui->same = false;
}

static void ui_table_next_column(nhal_ui* ui) {
    if (!ui || !ui->table.on) return;
    table_state* t = &ui->table;
    if (t->col >= 0 && ui->cy > t->row_bottom) t->row_bottom = ui->cy;
    if (t->col + 1 >= t->cols) { /* neue Zeile mit Trennlinie */
        ui->g->set_clip(ui->b, &t->saved_clip);
        const float s = (float)ui->st.scale * 0.5f > 1.0f ? (float)ui->st.scale * 0.5f : 1.0f;
        fill(ui, (nhal_gfx2d_rect){ t->x[0], t->row_bottom - ui->st.spacing * 0.5f - s * 0.5f, t->x[t->cols] - t->x[0], s },
             ui->st.border);
        t->row_top = t->row_bottom;
        t->col = 0;
    } else {
        ++t->col;
    }
    ui->content_x = t->x[t->col] + ui->st.padding * 0.5f;
    ui->content_w = t->x[t->col + 1] - t->x[t->col] - ui->st.padding;
    /* Zelle auf ihre Spalte beschneiden (Linien zeichnet die Tabelle ohne diese Grenze) */
    const nhal_gfx2d_rect col = { t->x[t->col], t->saved_clip.y, t->x[t->col + 1] - t->x[t->col], t->saved_clip.h };
    ui->clip = intersect(col, t->saved_clip);
    ui->g->set_clip(ui->b, &ui->clip);
    ui->cy = t->row_top;
    ui->same = false;
}

static void ui_table_header(nhal_ui* ui, const char* const* names) {
    if (!ui || !ui->table.on) return;
    table_state* t = &ui->table;
    for (int c = 0; c < t->cols; ++c) {
        ui_table_next_column(ui);
        const nhal_gfx2d_rect cell = { t->x[t->col], t->row_top, t->x[t->col + 1] - t->x[t->col], ui->row };
        fill(ui, cell, ui->st.title_bg);
        place(ui, ui->content_w, ui->row);
        if (names && names[c]) text_at(ui, ui->content_x, t->row_top + ui->st.padding * 0.5f, ui->st.text, names[c]);
    }
    t->col = t->cols - 1; /* die nächste Zelle beginnt eine neue Zeile */
}

static void ui_table_end(nhal_ui* ui) {
    if (!ui || !ui->table.on) return;
    table_state* t = &ui->table;
    if (t->col >= 0 && ui->cy > t->row_bottom) t->row_bottom = ui->cy;
    ui->clip = t->saved_clip;
    ui->g->set_clip(ui->b, &ui->clip);
    const float s = (float)ui->st.scale * 0.5f > 1.0f ? (float)ui->st.scale * 0.5f : 1.0f;
    const float h = t->row_bottom - ui->st.spacing - t->top;
    for (int c = 1; c < t->cols && h > 0.0f; ++c)
        fill(ui, (nhal_gfx2d_rect){ t->x[c] - s * 0.5f, t->top, s, h }, ui->st.border);
    ui->content_x = t->saved_x;
    ui->content_w = t->saved_w;
    ui->cy = t->row_bottom;
    ui->same = false;
    ui->last = (nhal_gfx2d_rect){ t->x[0], t->top, t->x[t->cols] - t->x[0], h > 0.0f ? h : 0.0f };
    t->on = false;
}

static nhal_gfx2d_rect ui_last_item(const nhal_ui* ui) {
    nhal_gfx2d_rect r = { 0, 0, 0, 0 };
    return ui ? ui->last : r;
}

/* ── Feature ───────────────────────────────────────────────────────────── */

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_ui_basic_v1 table = {
    sizeof(nhal_ui_basic_v1),
    ui_create, ui_destroy, ui_default_style, ui_set_style,
    ui_begin_frame, ui_end_frame, ui_want_mouse, ui_want_keyboard,
    ui_window_begin, ui_window_end,
    ui_label, ui_button, ui_checkbox, ui_radio, ui_slider, ui_text_input, ui_progress, ui_separator, ui_same_line,
    ui_last_item, ui_listbox,
    ui_tree_node, ui_tree_pop, ui_selectable,
    ui_table_begin, ui_table_header, ui_table_next_column, ui_table_end,
    ui_set_font,
    ui_text_cursor,
};

const nhal_feature_impl nhal_impl_ui_basic = { 1u, feature_init, feature_shutdown, &table };
