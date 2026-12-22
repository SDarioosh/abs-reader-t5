/* The reader's menu and its pages: Contents, Go to %, Text and font, Screen and sleep. Full
 * screens rather than pop-ups: on e-paper a whole-screen redraw costs the same and reads
 * better. Text and font shows a sample paragraph laid out with the choices as they are made
 * (a fast update of the rows and the sample after each tap); the book itself is paginated
 * again once, when the page is left, not once per tap. */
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
    A_SET, A_DONE, A_SCREEN, A_CLEAN, A_WHERE,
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
    y = ui_list_row(y, "Screen and sleep", NULL, A_SCREEN, 0);
    /* With the side button turning pages, this is the clean refresh its hold used to do. */
    y = ui_list_row(y, "Clear ghosting", NULL, A_CLEAN, 0);
    /* Last, so the rows above never move (it comes and goes): after a jump, the way back. */
    const int back = ui_reader_back_pct();
    if (back >= 0) {
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", back);
        y = ui_list_row(y, "Back to where I was", pct, A_WHERE, 0);
    }
    (void)y;
    ui_button((EpdRect){MARGIN, ROW_Y, LIST_W, ROW_H - 8}, "Back to the book", A_RESUME, 0, true);
}

extern const ui_screen_t ui_toc_screen, ui_goto_screen, ui_text_screen, ui_screen_screen;

static void menu_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_CONTENTS: ui_push(&ui_toc_screen); break;
    case A_GOTO: ui_push(&ui_goto_screen); break;
    case A_TEXT: ui_push(&ui_text_screen); break;
    case A_LIGHT: ui_light_open(); break;
    case A_SCREEN: ui_push(&ui_screen_screen); break;
    case A_SYNC: ui_reader_sync_now(); break;
    case A_FINISHED: ui_reader_mark_finished(); break;
    case A_CLEAN:
        ui_pop(); /* the page, with one flash */
        ui_invalidate_clean();
        break;
    case A_WHERE: ui_reader_go_back_place(); break;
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

/* Text and font rows, then the Screen and sleep rows (one table: both pages edit the same
 * copy of the settings and save it the same way). */
enum {
    S_FONT, S_SIZE, S_SPACING, S_MARGIN, S_JUSTIFY, S_PARA, S_HYPH, S_FOOTER, S_TEXT_ROWS,
    S_CLEAN = S_TEXT_ROWS, S_FAST, S_SLEEP, S_SIDE, S_COUNT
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
    case S_HYPH: snprintf(out, len, "%s", s_lay.hyphenate ? "Yes" : "No"); break;
    case S_FOOTER: snprintf(out, len, "%s", rd_footer_name(s_prefs.footer)); break;
    case S_CLEAN: snprintf(out, len, "every %d pages", s_prefs.clean_every); break;
    case S_FAST: snprintf(out, len, "%s", s_prefs.fast_turns ? "Faster" : "Sharper"); break;
    case S_SLEEP: snprintf(out, len, "after %d min", s_prefs.sleep_min); break;
    case S_SIDE: snprintf(out, len, "%s", s_prefs.side_button == RD_SIDE_LIGHT ? "Light" : "Turn pages"); break;
    default: out[0] = '\0'; break;
    }
}

static const char *const ROW_NAMES[S_COUNT] = {
    "Font", "Text size", "Line spacing", "Margins", "Alignment", "Paragraphs", "Hyphenate words",
    "Page footer", "Clear screen", "Page turns", "Auto sleep", "Side button",
};

#define SET_ROW 60
#define SCREEN_ROW 74
#define PREVIEW_Y (TOP + 4 + S_TEXT_ROWS * SET_ROW + 10) /* the sample's frame line */

static void edit_begin(void)
{
    if (!s_edit_open) {
        s_lay = rd_app()->layout;
        s_prefs = rd_app()->prefs;
        s_edit_open = true;
    }
}

static bool stepped(int r)
{
    return r == S_SIZE || r == S_SPACING || r == S_MARGIN || r == S_CLEAN || r == S_SLEEP;
}

/* One settings row: its name, and "-" "+" buttons or one button that cycles the value. */
static void setting_row(int r, int y, int row_h)
{
    char v[40];
    value_of(r, v, sizeof(v));
    const int bh = row_h - 12, by = y + 6, base = y + row_h / 2 + 10;
    gfx_text(TEXT, MARGIN, base, ROW_NAMES[r], GFX_INK);
    if (stepped(r)) {
        const int bx = W - MARGIN - 64;
        ui_button((EpdRect){bx, by, 64, bh}, "+", A_SET, r * 2 + 1, false);
        ui_button((EpdRect){bx - 72, by, 64, bh}, "-", A_SET, r * 2, false);
        gfx_text_right(TEXT_B, bx - 72 - 16, base, v, GFX_INK);
    } else {
        const int vw = gfx_text_width(TEXT_B, v) + 32;
        ui_button((EpdRect){W - MARGIN - vw, by, vw, bh}, v, A_SET, r * 2 + 1, false);
    }
    gfx_hline(MARGIN, y + row_h - 1, LIST_W, 0x00);
}

/* The sample paragraphs: long words for the hyphenation, an italic word, a second paragraph
 * for the indent or the space between paragraphs. */
static const char SAMPLE1[] = "It was nearly dark when the letter finally arrived. Mara read it twice by the "
                              "kitchen window, then folded it carefully, wondering how long the extraordinary "
                              "news had been travelling to reach her.";
static const char SAMPLE2[] = "Tomorrow, she decided, everything would be different. She put the kettle on, "
                              "found a pencil and began to write her answer.";
static const rd_run_t RUNS1[] = {{0, 0}};
static const rd_run_t RUNS2[] = {{0, RD_STYLE_ITALIC}, {8, 0}};

static void draw_preview(void)
{
    const rd_block_t blocks[2] = {
        {.kind = RD_BLK_PARA, .flags = RD_BLKF_NO_INDENT, .text = SAMPLE1, .text_len = sizeof(SAMPLE1) - 1,
         .runs = RUNS1, .nruns = 1, .cfi_path = ""},
        {.kind = RD_BLK_PARA, .text = SAMPLE2, .text_len = sizeof(SAMPLE2) - 1, .runs = RUNS2, .nruns = 2,
         .cfi_path = ""},
    };
    gfx_hline(MARGIN, PREVIEW_Y, LIST_W, 0x80);
    const rd_page_geom_t geom = {.width = W, .height = H, .footer_height = 0};
    rd_layout_preview(&s_lay, &geom, blocks, 2, PREVIEW_Y + 12, LIST_BOTTOM, rd_epd_fb());
}

static void text_draw(void)
{
    edit_begin();
    ui_header("Text and font", "Sample below");
    int y = TOP + 4;
    for (int r = 0; r < S_TEXT_ROWS; r++) {
        setting_row(r, y, SET_ROW);
        y += SET_ROW;
    }
    draw_preview();
    ui_button((EpdRect){MARGIN, ROW_Y, LIST_W, ROW_H - 8}, "Done", A_DONE, 0, true);
}

static void screen_draw(void)
{
    edit_begin();
    ui_header("Screen and sleep", "How pages are drawn, and when the reader sleeps");
    int y = TOP + 6;
    for (int r = S_TEXT_ROWS; r < S_COUNT; r++) {
        setting_row(r, y, SCREEN_ROW);
        y += SCREEN_ROW;
    }
    ui_paragraph(TEXT, y + 36,
                 "Clear screen: how often a page turn flashes once to clean up faint traces of earlier pages "
                 "(a new chapter and a page with a picture flash too). Faster page turns are black and white "
                 "only. Side button on a page: Turn pages is next page, held for the page before; the light "
                 "is then in the book's menu.",
                 8);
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
    case S_HYPH: s_lay.hyphenate = !s_lay.hyphenate; break;
    case S_FOOTER: s_prefs.footer = (uint8_t)rd_footer_next(s_prefs.footer); break;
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
    case S_SIDE: s_prefs.side_button = s_prefs.side_button == RD_SIDE_LIGHT ? RD_SIDE_TURN : RD_SIDE_LIGHT; break;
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

/* Done, Back or BOOT: save, and back to the page (the menu when nothing needs a new layout). */
static void settings_close(const ui_screen_t *self)
{
    text_apply();
    if (ui_top() == self) {
        ui_pop();
    }
}

static void text_hit(int id, int arg, bool lng)
{
    (void)lng;
    if (id == A_SET) {
        const int row = arg / 2;
        text_change(row, arg % 2 ? 1 : -1);
        /* a fast update of the row and the sample under it, not the whole screen */
        const int y = TOP + 4 + row * SET_ROW;
        ui_invalidate_area((EpdRect){0, y, W, (row == S_FOOTER ? y + SET_ROW : LIST_BOTTOM) - y});
    } else if (id == A_DONE) {
        settings_close(&ui_text_screen);
    }
}

static bool text_back(void)
{
    settings_close(&ui_text_screen);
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

static void screen_hit(int id, int arg, bool lng)
{
    (void)lng;
    if (id == A_SET) {
        const int row = arg / 2;
        text_change(row, arg % 2 ? 1 : -1);
        const int y = TOP + 6 + (row - S_TEXT_ROWS) * SCREEN_ROW;
        ui_invalidate_area((EpdRect){0, y, W, SCREEN_ROW});
    } else if (id == A_DONE) {
        settings_close(&ui_screen_screen);
    }
}

static bool screen_back(void)
{
    settings_close(&ui_screen_screen);
    return true;
}

const ui_screen_t ui_screen_screen = {
    .name = "screen",
    .draw = screen_draw,
    .on_hit = screen_hit,
    .on_back = screen_back,
    .leave = text_leave,
};
