#include "ui_sleep.h"

#include <stdio.h>

#include "gfx.h"
#include "ui_fonts.h"

#define W UI_SLEEP_W
#define H UI_SLEEP_H
#define MARGIN 16

static void draw_text_screen(const char *title, int pct, bool charging)
{
    const EpdFont *huge = &FONT_HUGE, *text = &FONT_TEXT, *big = &FONT_BIG;
    const int tw = gfx_text_width(huge, "Asleep");
    gfx_text(huge, (W - tw) / 2, 330, "Asleep", GFX_INK);
    const char *hint = "Press BOOT to wake";
    gfx_text(text, (W - gfx_text_width(text, hint)) / 2, 380, hint, GFX_INK);
    if (title && *title) {
        gfx_hline(MARGIN, 450, W - 2 * MARGIN, 0x00);
        gfx_hline(MARGIN, 451, W - 2 * MARGIN, 0x00);
        gfx_wrap(big, MARGIN, 510, W - 2 * MARGIN, title, GFX_INK, 0, 3);
    }
    if (pct >= 0) {
        char t[16];
        snprintf(t, sizeof(t), "%s%d%%", charging ? "+" : "", pct);
        gfx_battery_icon(MARGIN, H - 40, pct);
        gfx_text(text, MARGIN + GFX_BATTERY_W + 10, H - 40, t, GFX_INK);
    }
}

void ui_sleep_draw(const rd_cover_img_t *cover, const char *title, int battery_pct, bool charging)
{
    if (!cover || !cover->px || cover->w < 1 || cover->h < 1 || cover->w > W || cover->h > H) {
        draw_text_screen(title, battery_pct, charging);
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
    char line[64];
    if (battery_pct >= 0) {
        snprintf(line, sizeof(line), "Press BOOT to wake  \xc2\xb7  %s%d%%", charging ? "+" : "", battery_pct);
    } else {
        snprintf(line, sizeof(line), "Press BOOT to wake");
    }
    const EpdFont *f = &FONT_TEXT;
    const int lw = gfx_text_width(f, line);
    const int base = y + cover->h + (bar + f->ascender + f->descender) / 2;
    if (dark) {
        gfx_text_inv(f, (W - lw) / 2, base, line);
    } else {
        gfx_text(f, (W - lw) / 2, base, line, GFX_INK);
    }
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
