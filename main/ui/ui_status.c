/* Status: what the reader knows about itself (Wi-Fi, server, account, battery, card, firmware,
 * rotation, light, last sync) and the few device actions: sign out, turn the screen, light
 * level, clean refresh, sync now. */
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "rd_app.h"
#include "rd_board.h"
#include "rd_sd.h"
#include "rd_wifi.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

extern const ui_screen_t ui_status_screen_def;

enum { A_SIGNOUT = 1, A_ROTATE, A_LIGHT, A_CLEAN, A_SYNC, A_SETUP };

static void line(int *y, const char *label, const char *value)
{
    gfx_text(TEXT, MARGIN, *y, label, GFX_INK);
    gfx_text_fit(TEXT_B, MARGIN + 170, *y, LIST_W - 170, value, GFX_INK);
    *y += LH + 6;
}

static void st_draw(void)
{
    const rd_app_state_t *a = rd_app();
    ui_header("Status", "abs-reader " RD_FW_VERSION);
    int y = TOP + 40;
    char v[200];

    rd_wifi_describe(v, sizeof(v));
    line(&y, "Wi-Fi", v);
    line(&y, "Server", a->server[0] ? a->server : "not set");
    if (a->signed_in) {
        snprintf(v, sizeof(v), "%s", a->cfg.username);
    } else {
        snprintf(v, sizeof(v), "not signed in");
    }
    line(&y, "Signed in as", v);

    bool charging = false;
    const int pct = ui_battery_percent(&charging);
    if (pct < 0) {
        snprintf(v, sizeof(v), "unknown");
    } else {
        snprintf(v, sizeof(v), "%d%%%s", pct, charging ? ", charging" : "");
    }
    line(&y, "Battery", v);

    rd_sd_describe(v, sizeof(v));
    line(&y, "SD card", v);
    line(&y, "Firmware", RD_FW_VERSION);
    snprintf(v, sizeof(v), "%d\xc2\xb0", rd_epd_rotation());
    line(&y, "Rotation", v);
    const int light = rd_app_light();
    if (light > 0) {
        snprintf(v, sizeof(v), "%d%%", light);
    } else {
        snprintf(v, sizeof(v), "off (side button turns it on)");
    }
    line(&y, "Front light", v);
    snprintf(v, sizeof(v), "every %d pages", rd_epd_clean_every());
    line(&y, "Clean refresh", v);
    rd_net_last_sync(v, sizeof(v));
    line(&y, "Last sync", v[0] ? v : "none yet");

    /* actions: three rows of two */
    const int bw = (LIST_W - 16) / 2, bh = 60;
    int by = ROW_Y - 2 * (bh + 12);
    ui_button((EpdRect){MARGIN, by, bw, bh}, "Turn 180\xc2\xb0", A_ROTATE, 0, false);
    ui_button((EpdRect){MARGIN + bw + 16, by, bw, bh}, "Light level", A_LIGHT, 0, false);
    by += bh + 12;
    ui_button((EpdRect){MARGIN, by, bw, bh}, "Clean refresh", A_CLEAN, 0, false);
    ui_button((EpdRect){MARGIN + bw + 16, by, bw, bh}, "Sync now", A_SYNC, 0, false);
    by += bh + 12;
    if (a->signed_in) {
        ui_button((EpdRect){MARGIN, by, bw, bh}, "Sign out", A_SIGNOUT, 0, false);
    } else {
        ui_button((EpdRect){MARGIN, by, bw, bh}, "Setup", A_SETUP, 0, false);
    }
}

static void signed_out(int choice, void *ctx)
{
    (void)ctx;
    if (choice != 0) {
        return;
    }
    rd_app_sign_out();
    ui_toast("Signed out");
    ui_setup_show();
}

static void st_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_SIGNOUT:
        ui_dialog("Sign out?", "The sign-in is removed from this reader. Downloaded books and "
                  "their positions stay on the card. To sign in again, put the password back "
                  "in config.json.", "Sign out", "Cancel", signed_out, NULL);
        break;
    case A_ROTATE:
        rd_epd_set_rotation(rd_epd_rotation() == 270 ? 90 : 270);
        ui_invalidate_clean();
        break;
    case A_LIGHT: {
        const int next = rd_app_light_next(rd_app_light());
        rd_app_set_light(next);
        break;
    }
    case A_CLEAN: ui_invalidate_clean(); break;
    case A_SYNC:
        if (!rd_app()->signed_in) {
            ui_toast("Not signed in");
        } else if (ui_reader_is_open()) {
            ui_reader_sync_now();
        } else {
            const rd_job_t j = {.kind = RD_JOB_SYNC_ALL};
            if (rd_net_submit(&j)) {
                ui_toast("Syncing\xe2\x80\xa6");
            }
        }
        break;
    case A_SETUP: ui_setup_show(); break;
    default: break;
    }
}

static void st_job(const rd_job_result_t *r)
{
    if (r->kind == RD_JOB_SYNC_ALL && ui_top() == &ui_status_screen_def) {
        if (r->err == ABS_OK) {
            ui_toast("All downloaded books in sync");
        } else {
            ui_toast("Sync failed: %s", r->detail[0] ? r->detail : abs_err_str((abs_err_t)r->err));
        }
        ui_invalidate();
    }
}

static void st_tick(void)
{
    static int n;
    if (++n % 15 == 0) {
        ui_invalidate(); /* battery, Wi-Fi state */
    }
}

const ui_screen_t ui_status_screen_def = {
    .name = "status",
    .draw = st_draw,
    .on_hit = st_hit,
    .on_job = st_job,
    .on_tick = st_tick,
};

void ui_status_open(void)
{
    if (ui_top() != &ui_status_screen_def) {
        ui_push(&ui_status_screen_def);
    }
}
