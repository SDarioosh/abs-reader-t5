#include "ui_widgets.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "gfx.h"
#include "rd_board.h"
#include "rd_wifi.h"
#include "ui_layout.h"

int ui_battery_percent(bool *charging)
{
    static t5_battery_t cached = {.percent = -1};
    static int64_t cached_at = -60000;
    const int64_t now = esp_timer_get_time() / 1000;
    t5_battery_t b;
    if (now - cached_at > 30000 && t5_battery_read(&b) == ESP_OK) {
        cached = b;
        cached_at = now;
    }
    if (charging) {
        *charging = cached.charging;
    }
    return cached.present ? cached.percent : -1;
}

void ui_header(const char *title, const char *sub)
{
    gfx_fill((EpdRect){0, 0, W, HEADER_H}, 0xFF);
    /* A Back button on every screen above the first: BOOT is not obvious to everyone. */
    int x0 = MARGIN;
    if (ui_can_go_back()) {
        const EpdRect b = {8, 10, 124, 62};
        gfx_button(b, "\xe2\x80\xb9 Back", false);
        ui_hit(b, UI_HIT_BACK, 0, true);
        x0 = b.x + b.width + 14;
    }
    bool chg = false;
    const int pct = ui_battery_percent(&chg);
    int right = W - MARGIN;
    if (pct >= 0) {
        right = gfx_battery(right, SUB_Y, pct, chg) - 12;
        if (pct <= 15 && !chg) {
            /* the icon alone is easy to miss: say it (ui_main.c warns at the same level) */
            right -= gfx_text_width(TEXT_B, "Charge");
            gfx_text(TEXT_B, right, SUB_Y, "Charge", GFX_INK);
            right -= 12;
        }
    }
    if (rd_wifi_state() == RD_WIFI_UP) {
        right -= gfx_text_width(TEXT_B, "Wi-Fi");
        gfx_text(TEXT_B, right, SUB_Y, "Wi-Fi", GFX_INK);
        right -= 12;
    }
    gfx_text_fit(BIG, x0, TITLE_Y, W - x0 - MARGIN, title ? title : "", GFX_INK);
    if (sub && *sub) {
        gfx_text_fit(TEXT, x0, SUB_Y, right - x0 - 8, sub, GFX_INK);
    }
    gfx_hline(0, HEADER_H - 2, W, 0x00);
    gfx_hline(0, HEADER_H - 1, W, 0x00);
}

int ui_list_row(int y, const char *label, const char *value, int id, int arg)
{
    gfx_text_fit(BIG, MARGIN + 4, y + 54, LIST_W - 40 - (value ? gfx_text_width(TEXT_B, value) + 16 : 0),
                 label, GFX_INK);
    if (value && *value) {
        gfx_text_right(TEXT_B, W - MARGIN - 36, y + 52, value, GFX_INK);
    }
    gfx_text(BIG, W - MARGIN - 20, y + 54, "\xe2\x80\xba", GFX_INK);
    gfx_hline(MARGIN, y + LIST_ROW_H - 1, LIST_W, 0x00);
    ui_hit((EpdRect){0, y, W, LIST_ROW_H}, id, arg, true);
    return y + LIST_ROW_H;
}

void ui_button(EpdRect r, const char *label, int id, int arg, bool inverted)
{
    gfx_button(r, label, inverted);
    ui_hit(r, id, arg, true);
}

void ui_button_row(const char *const *labels, const int *ids, int n)
{
    if (n <= 0) {
        return;
    }
    const int gap = 10;
    const int bw = (W - 2 * MARGIN - (n - 1) * gap) / n;
    for (int i = 0; i < n; i++) {
        if (labels[i]) {
            ui_button((EpdRect){MARGIN + i * (bw + gap), ROW_Y, bw, ROW_H - 8}, labels[i], ids[i], 0,
                      false);
        }
    }
}

void ui_pager(int page, int pages, int id_prev, int id_next)
{
    if (pages <= 1) {
        return;
    }
    char t[32];
    snprintf(t, sizeof(t), "%d / %d", page + 1, pages);
    const int y = ROW_Y + 38;
    const int tw = gfx_text_width(TEXT_B, t);
    gfx_text(TEXT_B, (W - tw) / 2, y, t, GFX_INK);
    const int bw = 80, bh = ROW_H - 8;
    if (page > 0) {
        ui_button((EpdRect){W / 2 - tw / 2 - 16 - bw, ROW_Y, bw, bh}, "\xe2\x80\xb9", id_prev, 0, false);
    }
    if (page + 1 < pages) {
        ui_button((EpdRect){W / 2 + tw / 2 + 16, ROW_Y, bw, bh}, "\xe2\x80\xba", id_next, 0, false);
    }
}

void ui_progress_bar(EpdRect r, long done, long total)
{
    gfx_fill(r, 0xFF);
    gfx_frame(r, 0x00);
    if (total > 0 && done > 0) {
        long w = (long)(r.width - 8) * (done > total ? total : done) / total;
        if (w > 0) {
            gfx_fill((EpdRect){r.x + 4, r.y + 4, (int)w, r.height - 8}, 0x00);
        }
    }
}

int ui_paragraph(const EpdFont *f, int y, const char *text, int max_lines)
{
    const int lines = gfx_wrap(f, MARGIN, y, LIST_W, text, GFX_INK, 0, max_lines);
    const int shown = lines < max_lines ? lines : max_lines;
    return y + shown * gfx_line(f);
}

void ui_fmt_size(long long bytes, char *out, size_t len)
{
    if (bytes < 0) {
        snprintf(out, len, "size unknown");
    } else if (bytes < 1024 * 1024) {
        snprintf(out, len, "%lld KB", (bytes + 1023) / 1024);
    } else {
        snprintf(out, len, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    }
}

/* ---- the dialog ---- */

enum { D_FIRST = 1, D_SECOND };

static struct {
    char title[96];
    char text[320];
    char first[32], second[32];
    ui_dialog_cb_t cb;
    void *ctx;
} s_dlg;

static void dlg_close(int choice)
{
    const ui_dialog_cb_t cb = s_dlg.cb;
    void *ctx = s_dlg.ctx;
    s_dlg.cb = NULL;
    ui_pop();
    if (cb) {
        cb(choice, ctx);
    }
}

static void dlg_draw(void)
{
    const int bx = 30, bw = W - 60;
    const int text_lines = gfx_wrap(TEXT, 0, -1000, bw - 40, s_dlg.text, GFX_INK, 1 << 20, 0);
    const int lines = text_lines > 8 ? 8 : text_lines;
    const int bh = 70 + lines * LH + 30 + 64 + 24;
    const int by = (H - bh) / 2;
    const EpdRect box = {bx, by, bw, bh};
    gfx_fill(box, 0xFF);
    gfx_frame(box, 0x00);
    gfx_frame((EpdRect){bx + 2, by + 2, bw - 4, bh - 4}, 0x00);
    gfx_text_fit(BIG, bx + 20, by + 48, bw - 40, s_dlg.title, GFX_INK);
    gfx_wrap(TEXT, bx + 20, by + 70 + 24, bw - 40, s_dlg.text, GFX_INK, 0, lines);
    const int btn_y = by + bh - 64 - 20;
#if CONFIG_RD_TARGET_QEMU
    /* where to tap (tools/qemu/scenarios.py): the text's line count moves the buttons */
    ESP_LOGI("ui", "dialog \"%s\": buttons at y %d", s_dlg.title, btn_y + 32);
#endif
    if (s_dlg.second[0]) {
        const int w2 = (bw - 60) / 2;
        ui_button((EpdRect){bx + 20, btn_y, w2, 64}, s_dlg.first, D_FIRST, 0, true);
        ui_button((EpdRect){bx + 40 + w2, btn_y, w2, 64}, s_dlg.second, D_SECOND, 0, false);
    } else {
        ui_button((EpdRect){bx + 20, btn_y, bw - 40, 64}, s_dlg.first, D_FIRST, 0, true);
    }
}

static void dlg_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    dlg_close(id == D_FIRST ? 0 : 1);
}

static bool dlg_gesture(gesture_kind_t k, int x, int y)
{
    (void)k;
    (void)x;
    (void)y;
    return true; /* modal: nothing reaches the screen below */
}

static bool dlg_back(void)
{
    dlg_close(-1);
    return true;
}

static const ui_screen_t s_dialog = {
    .name = "dialog",
    .draw = dlg_draw,
    .on_hit = dlg_hit,
    .on_gesture = dlg_gesture,
    .on_back = dlg_back,
    .overlay = true,
};

void ui_dialog(const char *title, const char *text, const char *first, const char *second,
               ui_dialog_cb_t cb, void *ctx)
{
    snprintf(s_dlg.title, sizeof(s_dlg.title), "%s", title ? title : "");
    snprintf(s_dlg.text, sizeof(s_dlg.text), "%s", text ? text : "");
    snprintf(s_dlg.first, sizeof(s_dlg.first), "%s", first ? first : "OK");
    snprintf(s_dlg.second, sizeof(s_dlg.second), "%s", second ? second : "");
    s_dlg.cb = cb;
    s_dlg.ctx = ctx;
    if (ui_top() == &s_dialog) {
        ui_invalidate(); /* replace the one showing (its callback is dropped) */
        return;
    }
    ui_push(&s_dialog);
}
