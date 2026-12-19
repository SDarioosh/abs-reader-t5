/* The reader's menu and its pages: Contents, Go to %, Text settings. Full screens rather than
 * pop-ups: on e-paper a whole-screen redraw costs the same and reads better. Text settings
 * are applied when the page is left (one re-pagination, not one per tap). */
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "rd_app.h"
#include "rd_layout.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

enum {
    A_CONTENTS = 1, A_GOTO, A_TEXT, A_LIGHT, A_SYNC, A_FINISHED, A_RESUME,
    A_TOC, A_PREV, A_NEXT,
    A_PCT, A_GO,
    A_SET, A_DONE,
};

/* ---- menu ---- */

static void menu_draw(void)
{
    char sub[48];
    snprintf(sub, sizeof(sub), "%d%% read", (int)(ui_reader_progress() * 100));
    ui_header(ui_reader_title(), sub);
    char light[16];
    snprintf(light, sizeof(light), rd_app_light() > 0 ? "%d%%" : "Off", rd_app_light());
    int y = TOP + 4;
    y = ui_list_row(y, "Chapters", NULL, A_CONTENTS, 0);
    y = ui_list_row(y, "Jump to a place", NULL, A_GOTO, 0);
    y = ui_list_row(y, "Text and font", NULL, A_TEXT, 0);
    y = ui_list_row(y, "Light", light, A_LIGHT, 0);
    y = ui_list_row(y, "Sync my place", NULL, A_SYNC, 0);
    y = ui_list_row(y, "Mark as finished", NULL, A_FINISHED, 0);
    (void)y;
    ui_button((EpdRect){MARGIN, ROW_Y, LIST_W, ROW_H - 8}, "Back to the book", A_RESUME, 0, true);
}

extern const ui_screen_t ui_toc_screen, ui_goto_screen, ui_text_screen;

static void menu_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_CONTENTS: ui_push(&ui_toc_screen); break;
    case A_GOTO: ui_push(&ui_goto_screen); break;
    case A_TEXT: ui_push(&ui_text_screen); break;
    case A_LIGHT: ui_light_open(); break;
    case A_SYNC: ui_reader_sync_now(); break;
    case A_FINISHED: ui_reader_mark_finished(); break;
    case A_RESUME: ui_pop(); break;
    default: break;
    }
}

static bool menu_gesture(gesture_kind_t k, int x, int y)
{
    (void)x;
    (void)y;
    if (k == GESTURE_SWIPE_UP) {
        ui_pop();
        return true;
    }
    return false;
}

/* Back (the header button or BOOT short) closes the book, as it does on the page itself;
 * "Back to the book" and a swipe up return to the page. */
static bool menu_back(void)
{
    ui_reader_close(); /* saves, pushes, and shows the library */
    return true;
}

const ui_screen_t ui_menu_screen = {
    .name = "menu",
    .draw = menu_draw,
    .on_hit = menu_hit,
    .on_gesture = menu_gesture,
    .on_back = menu_back,
};

void ui_reader_menu_open(void)
{
    if (ui_reader_is_open()) {
        ui_push(&ui_menu_screen);
    }
}

/* ---- contents ---- */

#define TOC_ROW 64
#define TOC_ROWS ((LIST_BOTTOM - TOP - 10) / TOC_ROW)

static int s_toc_page = -1;

static void toc_draw(void)
{
    const rd_toc_entry_t *toc = NULL;
    const int n = ui_reader_toc(&toc);
    const int pages = n > 0 ? (n + TOC_ROWS - 1) / TOC_ROWS : 1;
    if (s_toc_page < 0) {
        /* open on the page holding the current chapter */
        const int spine = ui_reader_spine();
        int cur = 0;
        for (int i = 0; i < n && toc[i].spine_index <= spine; i++) {
            cur = i;
        }
        s_toc_page = cur / TOC_ROWS;
    }
    if (s_toc_page >= pages) {
        s_toc_page = pages - 1;
    }
    ui_header("Chapters", ui_reader_title());
    if (n == 0) {
        ui_paragraph(TEXT, TOP + 50, "This book has no table of contents. Use Jump to a place instead.", 4);
    }
    const int spine = ui_reader_spine();
    int y = TOP + 10;
    for (int i = s_toc_page * TOC_ROWS; i < n && i < (s_toc_page + 1) * TOC_ROWS; i++) {
        const int indent = (toc[i].level > 3 ? 3 : toc[i].level) * 28;
        const bool here = toc[i].spine_index == spine &&
                          (i + 1 >= n || toc[i + 1].spine_index != spine);
        gfx_text_fit(here ? TEXT_B : TEXT, MARGIN + indent, y + 42, LIST_W - indent, toc[i].title, GFX_INK);
        gfx_hline(MARGIN, y + TOC_ROW - 1, LIST_W, 0x00);
        ui_hit((EpdRect){0, y, W, TOC_ROW}, A_TOC, i, true);
        y += TOC_ROW;
    }
    ui_pager(s_toc_page, pages, A_PREV, A_NEXT);
}

static void toc_page(int d)
{
    s_toc_page += d;
    if (s_toc_page < 0) {
        s_toc_page = 0;
    }
    ui_invalidate();
}

static void toc_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_TOC: ui_reader_goto_toc(arg); break;
    case A_PREV: toc_page(-1); break;
    case A_NEXT: toc_page(1); break;
    default: break;
    }
}

static bool toc_gesture(gesture_kind_t k, int x, int y)
{
    (void)x;
    (void)y;
    if (k == GESTURE_SWIPE_UP || k == GESTURE_SWIPE_LEFT) {
        toc_page(1);
        return true;
    }
    if (k == GESTURE_SWIPE_DOWN || k == GESTURE_SWIPE_RIGHT) {
        toc_page(-1);
        return true;
    }
    return false;
}

static void toc_enter(void)
{
    s_toc_page = -1;
}

const ui_screen_t ui_toc_screen = {
    .name = "contents",
    .enter = toc_enter,
    .draw = toc_draw,
    .on_hit = toc_hit,
    .on_gesture = toc_gesture,
};

/* ---- go to % ---- */

static int s_pct = -1;
#define BAR_Y 420
#define BAR_H 70

static void goto_draw(void)
{
    if (s_pct < 0) {
        s_pct = (int)(ui_reader_progress() * 100);
    }
    ui_header("Jump to a place", ui_reader_title());
    char big[16];
    snprintf(big, sizeof(big), "%d%%", s_pct);
    gfx_text(HUGE, (W - gfx_text_width(HUGE, big)) / 2, 330, big, GFX_INK);
    const EpdRect bar = {MARGIN, BAR_Y, LIST_W, BAR_H};
    ui_progress_bar(bar, s_pct, 100);
    static const char *const steps[] = {"-10", "-1", "+1", "+10"};
    static const int deltas[] = {-10, -1, 1, 10};
    const int bw = (LIST_W - 3 * 12) / 4;
    for (int i = 0; i < 4; i++) {
        ui_button((EpdRect){MARGIN + i * (bw + 12), BAR_Y + BAR_H + 40, bw, 64}, steps[i], A_PCT, deltas[i], false);
    }
    ui_paragraph(TEXT, BAR_Y + BAR_H + 160, "Tap the bar to pick a spot, or use the buttons.", 3);
    ui_button((EpdRect){MARGIN, ROW_Y, LIST_W, ROW_H - 8}, "Go there", A_GO, 0, true);
}

static void set_pct(int p)
{
    s_pct = p < 0 ? 0 : p > 100 ? 100 : p;
    ui_invalidate_area((EpdRect){0, 250, W, BAR_Y + BAR_H - 250 + 10});
}

static void goto_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_PCT: set_pct(s_pct + arg); break;
    case A_GO: ui_reader_goto_progress(s_pct / 100.0); break;
    default: break;
    }
}

static bool goto_gesture(gesture_kind_t k, int x, int y)
{
    /* the bar is a hit region without feedback; its tap arrives here with the position */
    if (k == GESTURE_TAP && y >= BAR_Y - 20 && y < BAR_Y + BAR_H + 20) {
        set_pct((x - MARGIN) * 100 / LIST_W);
        return true;
    }
    return false;
}

static void goto_enter(void)
{
    s_pct = -1;
}

const ui_screen_t ui_goto_screen = {
    .name = "goto",
    .enter = goto_enter,
    .draw = goto_draw,
    .on_hit = goto_hit,
    .on_gesture = goto_gesture,
};

/* ---- text settings ---- */

enum {
    S_FONT, S_SIZE, S_SPACING, S_MARGIN, S_JUSTIFY, S_PARA, S_CLEAN, S_FAST, S_SLEEP, S_COUNT
};

static rd_layout_settings_t s_lay;
static rd_prefs_t s_prefs;
static bool s_edit_open;

static const uint8_t SPACINGS[] = {100, 115, 130, 150, 175};

static int spacing_index(uint8_t v)
{
    for (int i = 0; i < 5; i++) {
        if (SPACINGS[i] >= v) {
            return i;
        }
    }
    return 4;
}

static void value_of(int row, char *out, size_t len)
{
    static const char *const margins[] = {"Small", "Medium", "Large"};
    switch (row) {
    case S_FONT: snprintf(out, len, "%s", s_lay.family == RD_FONT_SANS ? "Sans" : "Serif"); break;
    case S_SIZE: snprintf(out, len, "%d of %d", s_lay.size + 1, RD_FONT_SIZES); break;
    case S_SPACING: snprintf(out, len, "%d%%", s_lay.line_spacing); break;
    case S_MARGIN: snprintf(out, len, "%s", margins[s_lay.margin > 2 ? 2 : s_lay.margin]); break;
    case S_JUSTIFY: snprintf(out, len, "%s", s_lay.justify ? "Justified" : "Ragged right"); break;
    case S_PARA: snprintf(out, len, "%s", s_lay.para_spacing ? "Space between" : "Indent"); break;
    case S_CLEAN: snprintf(out, len, "every %d pages", s_prefs.clean_every); break;
    case S_FAST: snprintf(out, len, "%s", s_prefs.fast_turns ? "Faster" : "Sharper"); break;
    case S_SLEEP: snprintf(out, len, "after %d min", s_prefs.sleep_min); break;
    default: out[0] = '\0'; break;
    }
}

static const char *const ROW_NAMES[S_COUNT] = {
    "Font", "Text size", "Line spacing", "Margins", "Alignment", "Paragraphs", "Clear screen",
    "Page turns", "Auto sleep",
};

#define SET_ROW 74

static void text_draw(void)
{
    if (!s_edit_open) {
        s_lay = rd_app()->layout;
        s_prefs = rd_app()->prefs;
        s_edit_open = true;
    }
    ui_header("Text and font", "Applied when you go back");
    int y = TOP + 6;
    for (int r = 0; r < S_COUNT; r++) {
        char v[40];
        value_of(r, v, sizeof(v));
        gfx_text(TEXT, MARGIN, y + 46, ROW_NAMES[r], GFX_INK);
        const bool stepped = r == S_SIZE || r == S_SPACING || r == S_MARGIN || r == S_CLEAN || r == S_SLEEP;
        if (stepped) {
            const int bx = W - MARGIN - 64;
            ui_button((EpdRect){bx, y + 8, 64, 56}, "+", A_SET, r * 2 + 1, false);
            ui_button((EpdRect){bx - 72, y + 8, 64, 56}, "-", A_SET, r * 2, false);
            gfx_text_right(TEXT_B, bx - 72 - 16, y + 46, v, GFX_INK);
        } else {
            const int vw = gfx_text_width(TEXT_B, v) + 32;
            ui_button((EpdRect){W - MARGIN - vw, y + 8, vw, 56}, v, A_SET, r * 2 + 1, false);
        }
        gfx_hline(MARGIN, y + SET_ROW - 1, LIST_W, 0x00);
        y += SET_ROW;
    }
    ui_button((EpdRect){MARGIN, ROW_Y, LIST_W, ROW_H - 8}, "Done", A_DONE, 0, true);
}

static int step(int v, int d, int lo, int hi)
{
    v += d;
    return v < lo ? lo : v > hi ? hi : v;
}

static void text_change(int row, int dir)
{
    switch (row) {
    case S_FONT: s_lay.family = s_lay.family == RD_FONT_SANS ? RD_FONT_SERIF : RD_FONT_SANS; break;
    case S_SIZE: s_lay.size = (uint8_t)step(s_lay.size, dir, 0, RD_FONT_SIZES - 1); break;
    case S_SPACING: s_lay.line_spacing = SPACINGS[step(spacing_index(s_lay.line_spacing), dir, 0, 4)]; break;
    case S_MARGIN: s_lay.margin = (uint8_t)step(s_lay.margin, dir, 0, 2); break;
    case S_JUSTIFY: s_lay.justify = !s_lay.justify; break;
    case S_PARA: s_lay.para_spacing = !s_lay.para_spacing; break;
    case S_CLEAN: {
        static const uint8_t opts[] = {1, 2, 3, 5, 8, 10, 15, 20, 30, 50};
        int i = 0;
        while (i < 9 && opts[i] < s_prefs.clean_every) {
            i++;
        }
        s_prefs.clean_every = opts[step(i, dir, 0, 9)];
        break;
    }
    case S_FAST: s_prefs.fast_turns = !s_prefs.fast_turns; break;
    case S_SLEEP: {
        static const uint8_t opts[] = {2, 5, 10, 15, 20, 30, 60, 120};
        int i = 0;
        while (i < 7 && opts[i] < s_prefs.sleep_min) {
            i++;
        }
        s_prefs.sleep_min = opts[step(i, dir, 0, 7)];
        break;
    }
    default: break;
    }
}

/* Save and re-paginate (keeping the first word on screen) when the layout changed. Not
 * now: the reader paginates when it is drawn next (from a screen change or sleep, where moving
 * between screens isn't safe). */
static void text_apply_now(bool now)
{
    if (!s_edit_open) {
        return;
    }
    s_edit_open = false;
    rd_app_state_t *a = rd_app();
    const bool relayout = memcmp(&s_lay, &a->layout, sizeof(s_lay)) != 0;
    if (memcmp(&s_prefs, &a->prefs, sizeof(s_prefs)) != 0) {
        a->prefs = s_prefs;
        rd_settings_save_prefs(&a->prefs);
        rd_epd_set_clean_every(a->prefs.clean_every);
    }
    if (relayout) {
        a->layout = s_lay;
        rd_settings_save_layout(&a->layout);
        if (now) {
            ui_reader_relayout(); /* back on the page */
        } else {
            ui_reader_layout_changed();
        }
    }
}

static void text_apply(void)
{
    text_apply_now(true);
}

void ui_text_settings_flush(void)
{
    text_apply_now(false);
}

static void text_hit(int id, int arg, bool lng)
{
    (void)lng;
    if (id == A_SET) {
        text_change(arg / 2, arg % 2 ? 1 : -1);
        ui_invalidate();
    } else if (id == A_DONE) {
        text_apply();
        if (ui_top() == &ui_text_screen) {
            ui_pop();
        }
    }
}

static bool text_back(void)
{
    text_apply();
    if (ui_top() == &ui_text_screen) {
        ui_pop();
    }
    return true;
}

static void text_leave(void)
{
    /* left some other way than Done or Back (the reader closed under it): keep the changes */
    text_apply_now(false);
}

const ui_screen_t ui_text_screen = {
    .name = "text",
    .draw = text_draw,
    .on_hit = text_hit,
    .on_back = text_back,
    .leave = text_leave,
};
