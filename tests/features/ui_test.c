/*
 * ui.basic: Eingaben über mehrere Frames – Button (Drücken, Loslassen),
 * Checkbox, Radio, Slider (Ziehen), Textfeld (Fokus, Tippen mit Umlaut,
 * Rücktaste, Pfeiltasten, Enter), Fenster ziehen, want_mouse/want_keyboard,
 * Klick durch ein oberes Fenster; Baum (Aufklappen, Einrücken, IDs je Ast),
 * auswählbare Zeilen und Tabelle (Spalten, Zeilenhöhe). Zum Schluss wird gezeichnet und
 * pixelweise geprüft (Fensterhintergrund, Haken der Checkbox, leerer Rand).
 *
 * Zustandsmaschine wie gfx2d_test, weil im Browser Gerät und Lesen erst in
 * der Ereignisschleife ankommen.
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/ui/basic.h"
#include "check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

enum { W = 320, H = 420, ROW = W * 4 };

static nhal_context* g_ctx;
static const nhal_gfx_device_v2* G;
static const nhal_gfx2d_batch_v1* B;
static const nhal_ui_basic_v1* U;
static nhal_gfx2d_batch* g_batch;
static nhal_ui* g_ui;
static nhal_gfx_texture* g_target;
static nhal_gfx_buffer* g_rb;
static uint8_t g_px[ROW * H];
static int g_step, g_frames, g_pending, g_rc;
static bool g_finished;

/* Zustand der App */
static nhal_gfx2d_rect g_win = { 20, 20, 260, 380 };
static nhal_gfx2d_rect g_top = { 200, 150, 100, 60 };
static bool g_check, g_show_top;
static int g_choice;
static float g_volume = 0.5f;
static char g_name[32] = "Al";
static int g_clicks;
static int g_pick = -1;
static float g_wheel;
static const char* const k_items[8] = { "Eins", "Zwei", "Drei", "Vier", "Fünf", "Sechs", "Sieben", "Acht" };

/* Rechtecke der Widgets aus dem letzten Frame */
/* Ansicht 1: Baum und Tabelle */
static int g_view;
static bool g_open_root, g_open_sub;
static int g_sel = -1, g_row_sel = -1;
static nhal_gfx2d_rect r_root, r_leaf, r_sub, r_deep, r_cell[2][3], r_table;
static const char* const k_cols[3] = { "Name", "Größe", "Typ" };

static void run_data(void) {
    U->window_begin(g_ui, "Daten", &g_win, 0);
    g_open_root = U->tree_node(g_ui, "Ordner", 0);
    r_root = U->last_item(g_ui);
    if (g_open_root) {
        if (U->selectable(g_ui, "Datei A", g_sel == 0)) g_sel = 0;
        r_leaf = U->last_item(g_ui);
        g_open_sub = U->tree_node(g_ui, "Unter", NHAL_UI_TREE_DEFAULT_OPEN);
        r_sub = U->last_item(g_ui);
        if (g_open_sub) {
            if (U->selectable(g_ui, "Datei A", g_sel == 1)) g_sel = 1; /* gleicher Name, anderer Ast */
            r_deep = U->last_item(g_ui);
            U->tree_pop(g_ui);
        }
        U->tree_pop(g_ui);
    }
    const float widths[3] = { 0.0f, 60.0f, 0.0f };
    U->table_begin(g_ui, "Tabelle", 3, widths);
    U->table_header(g_ui, k_cols);
    static const char* const names[2] = { "a.txt##r0", "b.png##r1" };
    static const char* const sizes[2] = { "12", "3400" };
    for (int r = 0; r < 2; ++r) {
        U->table_next_column(g_ui);
        if (U->selectable(g_ui, names[r], g_row_sel == r)) g_row_sel = r;
        r_cell[r][0] = U->last_item(g_ui);
        U->table_next_column(g_ui);
        U->label(g_ui, sizes[r]);
        r_cell[r][1] = U->last_item(g_ui);
        U->table_next_column(g_ui);
        U->label(g_ui, r ? "Bild" : "Text");
        if (r == 1) U->label(g_ui, "(2 Zeilen)"); /* höhere Zelle */
        r_cell[r][2] = U->last_item(g_ui);
    }
    U->table_end(g_ui);
    r_table = U->last_item(g_ui);
    U->label(g_ui, "nach der Tabelle");
    U->window_end(g_ui);
}

static nhal_gfx2d_rect r_button, r_check, r_radio2, r_slider, r_text, r_list, r_label;

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static void finish(void) {
    if (U) U->destroy(g_ui);
    if (B) B->destroy(g_batch);
    if (G) {
        G->texture_destroy(g_target);
        G->buffer_destroy(g_rb);
    }
    nhal_shutdown(g_ctx);
    g_rc = check_report("ui_test");
    g_finished = true;
#ifdef __EMSCRIPTEN__
    emscripten_cancel_main_loop();
#endif
}

/* Ein Frame der App mit gegebener Eingabe; nur auf der CPU (Batch wird nicht abgeschickt). */
static void run(float mx, float my, uint32_t buttons, uint32_t keys, const char* text) {
    const nhal_ui_input in = { (float)W, (float)H, mx, my, buttons, keys, text, g_wheel };
    B->begin(g_batch, W, H);
    U->begin_frame(g_ui, &in);
    if (g_view == 1) {
        run_data();
        U->end_frame(g_ui);
        return;
    }
    U->window_begin(g_ui, "Einstellungen", &g_win, 0);
    U->label(g_ui, "Hallo, Welt");
    r_label = U->last_item(g_ui);
    U->listbox(g_ui, "Liste", k_items, 8, &g_pick, 3);
    r_list = U->last_item(g_ui);
    if (U->button(g_ui, "Klick")) ++g_clicks;
    r_button = U->last_item(g_ui);
    U->checkbox(g_ui, "Ton an", &g_check);
    r_check = U->last_item(g_ui);
    U->radio(g_ui, "A", &g_choice, 0);
    U->same_line(g_ui);
    U->radio(g_ui, "B", &g_choice, 1);
    r_radio2 = U->last_item(g_ui);
    U->slider(g_ui, "Lautst.", &g_volume, 0.0f, 1.0f);
    r_slider = U->last_item(g_ui);
    U->text_input(g_ui, "Name", g_name, sizeof g_name);
    r_text = U->last_item(g_ui);
    U->separator(g_ui);
    U->progress(g_ui, 0.25f, "25 %");
    U->window_end(g_ui);
    if (g_show_top) {
        U->window_begin(g_ui, "Oben", &g_top, NHAL_UI_WINDOW_NO_MOVE);
        U->label(g_ui, "x");
        U->window_end(g_ui);
    }
    U->end_frame(g_ui);
}

static float cx(nhal_gfx2d_rect r) { return r.x + r.w * 0.5f; }
static float cy(nhal_gfx2d_rect r) { return r.y + r.h * 0.5f; }

/* Klick: ein Frame gedrückt, einer losgelassen. */
static void click(float x, float y) {
    run(x, y, NHAL_UI_MOUSE_LEFT, 0, NULL);
    run(x, y, 0, 0, NULL);
}

static float st_padding(void) {
    nhal_ui_style st;
    U->default_style(&st);
    return st.padding;
}

static void logic(void) {
    run(-1, -1, 0, 0, NULL); /* Layout ermitteln */
    run(-1, -1, 0, 0, NULL);
    CHECK(!U->want_mouse(g_ui) && !U->want_keyboard(g_ui));
    nhal_gfx2d_rect caret;
    CHECK(nhal_ui_has_text_cursor(U) && !U->text_cursor(g_ui, &caret));

    /* Button: erst beim Loslassen auf dem Button. */
    run(cx(r_button), cy(r_button), NHAL_UI_MOUSE_LEFT, 0, NULL);
    CHECK(g_clicks == 0);
    run(cx(r_button), cy(r_button), 0, 0, NULL);
    CHECK(g_clicks == 1);
    CHECK(U->want_mouse(g_ui));
    /* Drücken auf dem Button, Loslassen daneben: kein Klick. */
    run(cx(r_button), cy(r_button), NHAL_UI_MOUSE_LEFT, 0, NULL);
    run(r_button.x + r_button.w + 40, cy(r_button), 0, 0, NULL);
    CHECK(g_clicks == 1);

    click(cx(r_check), cy(r_check));
    CHECK(g_check);
    click(cx(r_radio2), cy(r_radio2));
    CHECK(g_choice == 1);

    /* Slider: ganz rechts ziehen, dann ganz links. */
    const float sx = r_slider.x + 4, sy = cy(r_slider);
    run(sx + 30, sy, NHAL_UI_MOUSE_LEFT, 0, NULL);
    run(sx + 1000, sy, NHAL_UI_MOUSE_LEFT, 0, NULL); /* Ziehen auch außerhalb */
    CHECK(fabsf(g_volume - 1.0f) < 1e-6f);
    run(sx - 1000, sy, NHAL_UI_MOUSE_LEFT, 0, NULL);
    run(sx - 1000, sy, 0, 0, NULL);
    CHECK(fabsf(g_volume) < 1e-6f);

    /* Textfeld: fokussieren, tippen, löschen, Cursor bewegen, Enter. */
    click(r_text.x + 10, cy(r_text));
    CHECK(U->want_keyboard(g_ui));
    run(-1, -1, 0, 0, "i ü");
    CHECK(strcmp(g_name, "Ali ü") == 0);
    run(-1, -1, 0, NHAL_UI_KEY_BACKSPACE, NULL); /* löscht ü (2 Bytes) */
    CHECK(strcmp(g_name, "Ali ") == 0);
    /* Textcursor für die Eingabemethode: im Feld, rückt beim Tippen weiter. */
    CHECK(U->text_cursor(g_ui, &caret));
    CHECK(caret.x > r_text.x && caret.x < r_text.x + r_text.w && caret.y >= r_text.y && caret.h > 0.0f);
    const float before = caret.x;
    run(-1, -1, 0, NHAL_UI_KEY_HOME, "X");
    CHECK(strcmp(g_name, "XAli ") == 0);
    CHECK(U->text_cursor(g_ui, &caret) && caret.x < before); /* nach Pos1 + X steht er weiter links */
    run(-1, -1, 0, NHAL_UI_KEY_END | NHAL_UI_KEY_ENTER, NULL);
    CHECK(!U->want_keyboard(g_ui));
    CHECK(!U->text_cursor(g_ui, &caret));
    run(-1, -1, 0, 0, "zz"); /* ohne Fokus kein Text */
    CHECK(strcmp(g_name, "XAli ") == 0);
    /* Klick daneben beendet die Eingabe ebenfalls. */
    click(r_text.x + 10, cy(r_text));
    CHECK(U->want_keyboard(g_ui));
    click(5, 5);
    CHECK(!U->want_keyboard(g_ui));

    /* Fenster an der Titelleiste ziehen. */
    const float tx = g_win.x + 60, ty = g_win.y + 6;
    run(tx, ty, NHAL_UI_MOUSE_LEFT, 0, NULL);
    run(tx + 15, ty + 10, NHAL_UI_MOUSE_LEFT, 0, NULL);
    run(tx + 15, ty + 10, 0, 0, NULL);
    CHECK(fabsf(g_win.x - 35.0f) < 1e-3f && fabsf(g_win.y - 30.0f) < 1e-3f);

    /* Ein oberes Fenster verdeckt die Checkbox: Klick geht nicht durch. */
    g_top = (nhal_gfx2d_rect){ r_check.x - 4, r_check.y - 4, 120, 60 };
    g_show_top = true;
    run(-1, -1, 0, 0, NULL);
    run(-1, -1, 0, 0, NULL);
    click(cx(r_check), cy(r_check));
    CHECK(g_check); /* unverändert */
    g_show_top = false;
    run(-1, -1, 0, 0, NULL);
    run(-1, -1, 0, 0, NULL);
    CHECK(!U->want_mouse(g_ui));

    /* Liste: Rad scrollt nur die Liste, Klick wählt die Zeile unter der Maus. */
    const float by = r_button.y;
    g_wheel = -1.0f;
    run(cx(r_list), r_list.y + 4, 0, 0, NULL);
    g_wheel = 0.0f;
    run(cx(r_list), r_list.y + 4, 0, 0, NULL);
    CHECK(fabsf(r_button.y - by) < 1e-3f); /* Fenster blieb stehen */
    click(r_list.x + 10, r_list.y + 4);
    CHECK(g_pick == 1); /* erste sichtbare Zeile ist jetzt „Zwei“ */

    /* Fenster: Rad über dem Inhalt scrollt, Leiste erscheint; zurück nach oben. */
    const float full = g_win.h;
    g_win.h = 150.0f; /* Inhalt höher als das Fenster */
    run(-1, -1, 0, 0, NULL);
    run(-1, -1, 0, 0, NULL);
    g_wheel = -2.0f;
    run(cx(r_label), cy(r_label), 0, 0, NULL);
    g_wheel = 0.0f;
    run(cx(r_label), cy(r_label), 0, 0, NULL);
    CHECK(r_button.y < by - 10.0f);
    g_wheel = 10.0f;
    run(g_win.x + g_win.w - 20, g_win.y + 40, 0, 0, NULL); /* rechts neben der Liste */
    g_wheel = 0.0f;
    run(-1, -1, 0, 0, NULL);
    CHECK(fabsf(r_button.y - by) < 1e-3f);
    g_win.h = full;

    /* Baum und Tabelle */
    g_view = 1;
    run(-1, -1, 0, 0, NULL);
    run(-1, -1, 0, 0, NULL);
    CHECK(!g_open_root);
    const float table_y = r_table.y;
    click(cx(r_root), cy(r_root));
    run(-1, -1, 0, 0, NULL);
    CHECK(g_open_root && g_open_sub); /* Unterknoten beim ersten Mal offen */
    CHECK(r_leaf.x > r_root.x + 4.0f && r_deep.x > r_leaf.x + 4.0f); /* eingerückt */
    CHECK(r_table.y > table_y + 3.0f * r_root.h); /* Tabelle rutscht nach unten */
    click(cx(r_deep), cy(r_deep));
    CHECK(g_sel == 1); /* gleicher Name im Unterast hat eigene ID */
    click(cx(r_leaf), cy(r_leaf));
    CHECK(g_sel == 0);
    click(cx(r_sub), cy(r_sub));
    run(-1, -1, 0, 0, NULL);
    CHECK(!g_open_sub && g_open_root);
    /* Tabelle: Spalten nebeneinander, mittlere 60 px, Zeile so hoch wie die höchste Zelle */
    CHECK(r_cell[0][1].x > r_cell[0][0].x && r_cell[0][2].x > r_cell[0][1].x);
    CHECK(fabsf((r_cell[0][2].x - r_cell[0][1].x) - 60.0f) < 1e-3f);
    CHECK(fabsf(r_cell[0][0].y - r_cell[0][2].y) < 1e-3f);
    CHECK(r_cell[1][0].y > r_cell[0][0].y + r_cell[0][0].h);
    CHECK(r_cell[1][2].y > r_cell[1][0].y); /* zweites Label in der höheren Zelle */
    CHECK(r_table.h >= r_cell[1][2].y + r_cell[1][2].h - r_table.y - 1.0f);
    click(cx(r_cell[1][0]), cy(r_cell[1][0]));
    CHECK(g_row_sel == 1);
    {
        const char* v = getenv("NHAL_UI_VIEW");
        g_view = v && v[0] == '1';
    }
    /* Eigene Schrift (wie aus text.truetype): Zeilenhöhe folgt ihr, NULL stellt zurück */
    {
        const nhal_gfx_texture_desc ad = { 8, 8, NHAL_GFX_FORMAT_RGBA8_UNORM, NHAL_GFX_TEXTURE_SAMPLED, 1, 1, 1,
                                           NHAL_GFX_DIM_2D };
        nhal_gfx_texture* atlas = NULL;
        CHECK_OK(G->texture_create(&ad, &atlas));
        const nhal_gfx2d_glyph gl[2] = { { 'A', 0, 0, 4, 6, 0, 2, 7 }, { '?', 4, 0, 4, 6, 0, 2, 5 } };
        const nhal_gfx2d_font_desc fd = { atlas, 8, 8, gl, 2, 11 };
        nhal_gfx2d_font* font = NULL;
        CHECK_OK(B->font_create(g_batch, &fd, &font));
        const int view = g_view;
        g_view = 1;
        run(-1, -1, 0, 0, NULL);
        const float builtin_h = r_root.h;
        U->set_font(g_ui, font, 2.0f);
        run(-1, -1, 0, 0, NULL);
        CHECK(fabsf(r_root.h - (22.0f + st_padding())) < 1e-3f); /* Zeile = 2 × 11 + Innenabstand */
        U->set_font(g_ui, NULL, 0.0f);
        run(-1, -1, 0, 0, NULL);
        CHECK(fabsf(r_root.h - builtin_h) < 1e-3f); /* wieder die eingebaute Schrift */
        CHECK(fabsf(builtin_h - (22.0f + st_padding())) > 0.5f);
        g_view = view;
        B->font_destroy(g_batch, font);
        G->texture_destroy(atlas);
    }
    printf("ui_test: Baum (Aufklappen, Einrücken, IDs je Ast), auswählbare Zeilen, Tabelle geprüft\n");
    printf("ui_test: Button, Checkbox, Radio, Slider, Textfeld, Liste, Scrollen, Fenster ziehen, Verdecken geprüft\n");
}

static void render(void) {
    run(-1, -1, 0, 0, NULL);
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    const nhal_gfx_render_pass_desc rp = { .color_count = 1,
                                           .colors = { { .texture = g_target, .clear_color = { 0, 0, 0, 1 } } } };
    nhal_gfx_pass* p = G->render_pass_begin(c, &rp);
    CHECK_OK(B->end(g_batch, p));
    G->pass_end(p);
    G->commands_copy_texture_to_buffer(c, g_target, g_rb, 0, ROW);
    CHECK_OK(G->commands_submit(c, NULL));
    CHECK_OK(G->buffer_read(g_rb, 0, sizeof g_px, g_px, read_done, NULL));
    ++g_pending;
}

static const uint8_t* px(int x, int y) { return &g_px[y * ROW + x * 4]; }

/* NHAL_UI_DUMP=<datei.ppm>: Bild zum Anschauen ablegen (nur Desktop). */
static void dump(void) {
#ifndef __EMSCRIPTEN__
    const char* path = getenv("NHAL_UI_DUMP");
    FILE* f = path ? fopen(path, "wb") : NULL;
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; ++i) fwrite(&g_px[i * 4], 1, 3, f);
    fclose(f);
#endif
}

static void verify(void) {
    dump();
    nhal_ui_style st;
    U->default_style(&st);
    const uint8_t* outside = px(W - 2, 2);
    CHECK(outside[0] == 0 && outside[1] == 0 && outside[2] == 0);
    /* Fensterhintergrund in der Nähe der unteren rechten Ecke (über Schwarz gemischt) */
    const uint8_t* bg = px((int)(g_win.x + g_win.w - 6), (int)(g_win.y + g_win.h - 6));
    const float a = (float)(st.window_bg >> 24) / 255.0f;
    const int er = (int)((float)(st.window_bg & 0xFF) * a + 0.5f);
    CHECK(bg[0] >= er - 2 && bg[0] <= er + 2);
    if (g_view == 1) { /* NHAL_UI_VIEW=1: Baum und Tabelle zum Anschauen */
        const uint8_t* sel = px((int)cx(r_cell[1][0]) + 30, (int)cy(r_cell[1][0]) - 2);
        CHECK(sel[0] == (st.accent & 0xFF) && sel[1] == ((st.accent >> 8) & 0xFF));
        printf("ui_test: Ansicht Baum/Tabelle gezeichnet\n");
        return;
    }
    /* Haken der Checkbox: Mitte des Kästchens in Akzentfarbe */
    const uint8_t* tick = px((int)(r_check.x + r_check.h * 0.5f), (int)(r_check.y + r_check.h * 0.5f));
    CHECK(tick[0] == (st.accent & 0xFF) && tick[1] == ((st.accent >> 8) & 0xFF) && tick[2] == ((st.accent >> 16) & 0xFF));
    printf("ui_test: gezeichnet – Rand (%d,%d,%d), Fenster %d, Haken (%d,%d,%d)\n", outside[0], outside[1], outside[2],
           bg[0], tick[0], tick[1], tick[2]);
}

static void frame(void) {
    if (g_finished) return;
    ++g_frames;
    G->poll();
    if (g_step == 0) {
        const nhal_status s = G->ready();
        if (s.code == NHAL_ERR_BUSY) {
            if (g_frames > 1200) {
                fprintf(stderr, "ui_test: Gerät kam nicht\n");
                ++g_failures;
                finish();
            }
            return;
        }
        if (s.code != NHAL_OK) {
            printf("ui_test: keine GPU – %s\n", s.reason);
            finish();
            return;
        }
        const nhal_gfx2d_desc bd = { NHAL_GFX_FORMAT_RGBA8_UNORM, 1, NHAL_GFX_FILTER_NEAREST, 0, 0 };
        CHECK_OK(B->create(G, &bd, &g_batch));
        const nhal_ui_desc ud = { B, g_batch, NULL };
        CHECK_OK(U->create(&ud, &g_ui));
        const nhal_gfx_texture_desc td = { W, H, NHAL_GFX_FORMAT_RGBA8_UNORM,
                                           NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC, 1, 1, 1,
                                           NHAL_GFX_DIM_2D };
        CHECK_OK(G->texture_create(&td, &g_target));
        const nhal_gfx_buffer_desc rd = { sizeof g_px, NHAL_GFX_BUFFER_COPY_DST | NHAL_GFX_BUFFER_COPY_SRC };
        CHECK_OK(G->buffer_create(&rd, NULL, &g_rb));
        if (!g_batch || !g_ui || !g_target || !g_rb) {
            finish();
            return;
        }
        const nhal_ui_desc none = { NULL, NULL, NULL };
        nhal_ui* bad = NULL;
        CHECK(U->create(&none, &bad).code == NHAL_ERR_INVALID_ARGUMENT && !bad);
        logic();
        render();
        g_step = 1;
        g_frames = 0;
        return;
    }
    if (g_pending > 0) {
        if (g_frames > 1200) {
            fprintf(stderr, "ui_test: Lesen kam nicht\n");
            ++g_failures;
            finish();
        }
        return;
    }
    verify();
    finish();
}

int main(void) {
    const nhal_request req[2] = { { NHAL_FEATURE_GFX2D_BATCH, 1u, NHAL_REQUIRED }, { NHAL_FEATURE_UI_BASIC, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 2 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    const nhal_status s = nhal_init(&info, &g_ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("ui_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(g_ctx);
    B = nhal_get_gfx2d_batch_v1(g_ctx);
    U = nhal_get_ui_basic_v1(g_ctx);
    if (!G || !B || !U) return check_report("ui_test");
    frame();
#ifdef __EMSCRIPTEN__
    if (!g_finished) emscripten_set_main_loop(frame, 0, false);
#else
    while (!g_finished) {
        frame();
        usleep(1000);
    }
#endif
    return g_rc;
}
