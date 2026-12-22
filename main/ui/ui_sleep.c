#include "ui_sleep.h"

#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "ui_fonts.h"

#define W UI_SLEEP_W
#define H UI_SLEEP_H
#define MARGIN 16

#define BAR_H 14 /* the progress bar under the progress line */

void ui_sleep_detail_line(const ui_sleep_book_t *book, char *out, size_t len)
{
    out[0] = '\0';
    if (!book) {
        return;
    }
    const bool p = book->progress[0], c = book->chapter[0];
    snprintf(out, len, "%s%s%s", p ? book->progress : "", p && c ? "  \xc2\xb7  " : "", c ? book->chapter : "");
}

/* s cut to max_w with "…" (whole characters), into out. */
static void fit_line(const EpdFont *f, const char *s, int max_w, char *out, size_t cap)
{
    snprintf(out, cap, "%s", s);
    if (gfx_text_width(f, out) <= max_w) {
        return;
    }
    static const char ELL[] = "\xe2\x80\xa6";
    size_t n = strlen(out);
    while (n > 0) {
        do {
            n--; /* back to the start of a character */
        } while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80);
        while (n > 0 && out[n - 1] == ' ') {
            n--;
        }
        if (n + sizeof(ELL) > cap) {
            continue;
        }
        memcpy(out + n, ELL, sizeof(ELL));
        if (gfx_text_width(f, out) <= max_w) {
            return;
        }
    }
    out[0] = '\0';
}

/* One line centred at baseline y, black on white or white on black. */
static void centred(const EpdFont *f, int y, const char *s, bool inv)
{
    char line[200];
    fit_line(f, s, W - 2 * MARGIN, line, sizeof(line));
    const int x = (W - gfx_text_width(f, line)) / 2;
    if (inv) {
        gfx_text_inv(f, x, y, line);
    } else {
        gfx_text(f, x, y, line, GFX_INK);
    }
}

/* s broken into at most max lines of whole words that fit the width (a word wider than the
 * line, and whatever is left for the last line, are cut with "…"). Returns the lines. */
#define TITLE_LINES 3
static int break_lines(const EpdFont *f, const char *s, int max, char out[][200])
{
    const int max_w = W - 2 * MARGIN;
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ') {
            s++;
        }
        if (!*s) {
            break;
        }
        if (n == max - 1) {
            fit_line(f, s, max_w, out[n++], 200); /* the last line takes the rest */
            break;
        }
        /* the longest run of whole words that fits */
        size_t best = 0;
        for (size_t i = 1;; i++) {
            if (s[i] == ' ' || s[i] == '\0') {
                char tmp[200];
                snprintf(tmp, sizeof(tmp), "%.*s", (int)i, s);
                if (i >= sizeof(tmp) - 1 || gfx_text_width(f, tmp) > max_w) {
                    break;
                }
                best = i;
            }
            if (s[i] == '\0') {
                break;
            }
        }
        if (best == 0) {
            fit_line(f, s, max_w, out[n++], 200); /* one word too wide for a line */
            break;
        }
        snprintf(out[n++], 200, "%.*s", (int)best, s);
        s += best;
    }
    return n;
}

static void progress_bar(EpdRect r, int percent, bool inv)
{
    const uint8_t ink = inv ? 0xFF : 0x00;
    gfx_frame(r, ink);
    const int w = (r.width - 6) * (percent > 100 ? 100 : percent) / 100;
    if (w > 0) {
        gfx_fill((EpdRect){r.x + 3, r.y + 3, w, r.height - 6}, ink);
    }
}

/* The baseline that centres a block of `lines` lines of f (block_h tall in all) in a bar from
 * y0, h tall: the first line's. */
static int first_base(const EpdFont *f, int y0, int h, int block_h)
{
    return y0 + (h - block_h) / 2 + (gfx_line(f) + f->ascender + f->descender) / 2;
}

static void draw_text_screen(const ui_sleep_book_t *book, int pct, bool charging)
{
    const EpdFont *huge = &FONT_HUGE, *text = &FONT_TEXT, *big = &FONT_BIG;
    const int tw = gfx_text_width(huge, "Asleep");
    gfx_text(huge, (W - tw) / 2, 330, "Asleep", GFX_INK);
    const char *hint = "Press BOOT to wake";
    gfx_text(text, (W - gfx_text_width(text, hint)) / 2, 380, hint, GFX_INK);
    if (book && book->title[0]) {
        gfx_hline(MARGIN, 450, W - 2 * MARGIN, 0x00);
        gfx_hline(MARGIN, 451, W - 2 * MARGIN, 0x00);
        const int lines = gfx_wrap(big, MARGIN, 510, W - 2 * MARGIN, book->title, GFX_INK, 0, 3);
        int y = 510 + ((lines < 3 ? lines : 3) - 1) * gfx_line(big) + 50;
        char detail[160];
        ui_sleep_detail_line(book, detail, sizeof(detail));
        if (detail[0]) {
            char line[200];
            fit_line(text, detail, W - 2 * MARGIN, line, sizeof(line));
            gfx_text(text, MARGIN, y, line, GFX_INK);
            y += 20;
        }
        if (book->percent >= 0) {
            progress_bar((EpdRect){MARGIN, y, W - 2 * MARGIN, BAR_H}, book->percent, false);
        }
    }
    if (pct >= 0) {
        char t[16];
        snprintf(t, sizeof(t), "%s%d%%", charging ? "+" : "", pct);
        gfx_battery_icon(MARGIN, H - 40, pct);
        gfx_text(text, MARGIN + GFX_BATTERY_W + 10, H - 40, t, GFX_INK);
    }
}

/* The bar above the cover: the title, in the large font when it fits there, on as many
 * centred lines as the bar has room for (three at most). */
static void draw_title_bar(const ui_sleep_book_t *book, int h, bool inv)
{
    if (!book || !book->title[0] || h < UI_SLEEP_STRIP_MIN) {
        return;
    }
    const EpdFont *f = h >= gfx_line(&FONT_BIG) + 16 ? &FONT_BIG : &FONT_TEXT_B;
    const int lh = gfx_line(f);
    int max = (h - 16) / lh;
    max = max < 1 ? 1 : max > TITLE_LINES ? TITLE_LINES : max;
    char lines[TITLE_LINES][200];
    const int n = break_lines(f, book->title, max, lines);
    int y = first_base(f, 0, h, n * lh);
    for (int i = 0; i < n; i++, y += lh) {
        centred(f, y, lines[i], inv);
    }
}

/* The bar under the cover, from y0 and h tall: the progress line and its bar when there is
 * room, over the hint with the battery. */
static void draw_info_bar(const ui_sleep_book_t *book, int y0, int h, int pct, bool charging, bool inv)
{
    const EpdFont *f = &FONT_TEXT;
    const int lh = gfx_line(f);
    char hint[64];
    if (pct >= 0) {
        snprintf(hint, sizeof(hint), "Press BOOT to wake  \xc2\xb7  %s%d%%", charging ? "+" : "", pct);
    } else {
        snprintf(hint, sizeof(hint), "Press BOOT to wake");
    }
    char detail[160];
    ui_sleep_detail_line(book, detail, sizeof(detail));
    const bool with_detail = detail[0] && h >= 2 * lh + 14;
    const bool with_bar = with_detail && book->percent >= 0 && h >= 2 * lh + BAR_H + 30;
    const int block = (with_detail ? 2 * lh : lh) + (with_bar ? BAR_H + 12 : 0);
    int y = first_base(f, y0, h, block);
    if (with_detail) {
        centred(f, y, detail, inv);
        y += lh;
    }
    if (with_bar) {
        progress_bar((EpdRect){MARGIN + 40, y - lh + 12, W - 2 * MARGIN - 80, BAR_H}, book->percent, inv);
        y += BAR_H + 12;
    }
    centred(f, y, hint, inv);
}

void ui_sleep_draw_book(const rd_cover_img_t *cover, const ui_sleep_book_t *book, int battery_pct,
                        bool charging)
{
    if (!cover || !cover->px || cover->w < 1 || cover->h < 1 || cover->w > W || cover->h > H) {
        draw_text_screen(book, battery_pct, charging);
        return;
    }
    const int x = (W - cover->w) / 2, y = (H - cover->h) / 2;
    const bool bars_tb = cover->h < H, bars_lr = cover->w < W;
    const bool dark = (bars_tb || bars_lr) && rd_cover_edges_dark(cover, bars_tb);
    if (dark) {
        gfx_fill((EpdRect){0, 0, W, H}, 0x00);
    }
    gfx_image4(x, y, cover->w, cover->h, cover->px);
    const int bar = H - (y + cover->h);
    if (bar < UI_SLEEP_STRIP_MIN) {
        return; /* the cover fills the screen: nothing over it */
    }
    draw_title_bar(book, y, dark);
    draw_info_bar(book, y + cover->h, bar, battery_pct, charging, dark);
}

void ui_sleep_draw(const rd_cover_img_t *cover, const char *title, int battery_pct, bool charging)
{
    ui_sleep_book_t book = {.percent = -1};
    snprintf(book.title, sizeof(book.title), "%s", title ? title : "");
    ui_sleep_draw_book(cover, &book, battery_pct, charging);
}

void ui_fault_draw(const char *message, const char *detail)
{
    const EpdFont *big = &FONT_BIG, *text = &FONT_TEXT;
    const int lines = gfx_wrap(big, MARGIN, 300, W - 2 * MARGIN, message, GFX_INK, 0, 4);
    int y = 300 + ((lines < 4 ? lines : 4) - 1) * gfx_line(big);
    const char *hint = "Press BOOT to try again.";
    y += 30;
    gfx_text(text, MARGIN, y, hint, GFX_INK);
    if (detail && *detail) {
        gfx_hline(MARGIN, y + 40, W - 2 * MARGIN, 0x00);
        gfx_wrap(text, MARGIN, y + 90, W - 2 * MARGIN, detail, GFX_INK, 0, 4);
    }
}
