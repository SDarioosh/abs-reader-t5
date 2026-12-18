/* Status: what the reader knows about itself (Wi-Fi, server, account, battery, card, firmware,
 * rotation, light, last sync) and the few device actions: sign out, turn the screen, light
 * level, clean refresh, sync now. */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_net.h"
#include "rd_ota.h"
#include "rd_board.h"
#include "rd_sd.h"
#include "rd_wifi.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

extern const ui_screen_t ui_status_screen_def;

enum { A_SIGNOUT = 1, A_ROTATE, A_LIGHT, A_CLEAN, A_SYNC, A_SETUP, A_UPDATE };

/* An update being checked or installed (the network task does it; the result comes back
 * through st_job, an installed one through ui_main's on_job, which restarts). */
static struct {
    bool checking, installing;
    int done_kb, total_kb;
    char version[32];
} U;

static void line(int *y, const char *label, const char *value)
{
    gfx_text(TEXT, MARGIN, *y, label, GFX_INK);
    gfx_text_fit(TEXT_B, MARGIN + 170, *y, LIST_W - 170, value, GFX_INK);
    *y += LH + 6;
}

static void st_draw(void)
{
    const rd_app_state_t *a = rd_app();
    char head[64];
    snprintf(head, sizeof(head), "abs-reader %s", rd_ota_version());
    ui_header("Status", head);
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
    if (U.installing) {
        if (U.total_kb > 0) {
            snprintf(v, sizeof(v), "installing %s: %d%%", U.version, (int)(100LL * U.done_kb / U.total_kb));
        } else {
            snprintf(v, sizeof(v), "installing %s", U.version);
        }
    } else if (U.checking) {
        snprintf(v, sizeof(v), "%s, checking for an update", rd_ota_version());
    } else {
        snprintf(v, sizeof(v), "%s", rd_ota_version());
    }
    line(&y, "Firmware", v);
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
    ui_button((EpdRect){MARGIN + bw + 16, by, bw, bh}, U.installing ? "Stop update" : "Update", A_UPDATE, 0,
              false);
}

static void install_chosen(int choice, void *ctx)
{
    (void)ctx;
    if (choice != 0) {
        return;
    }
    rd_job_t j = {.kind = RD_JOB_UPDATE};
    snprintf(j.id, sizeof(j.id), "%s", U.version); /* refuse a file that changed since the check */
    if (rd_net_submit(&j)) {
        U.installing = true;
        U.done_kb = 0;
        U.total_kb = -1;
        ui_toast("Downloading %s\xe2\x80\xa6", U.version);
        ui_invalidate();
    }
}

static void update_pressed(void)
{
    if (U.installing) {
        ESP_LOGI("ui", "update %s: stop asked", U.version);
        rd_net_cancel_item(U.version); /* stops at the next read: the running firmware stays */
        return;
    }
    if (U.checking) {
        return;
    }
    if (!rd_ota_has_source(rd_app()->cfg.update_url)) {
        ui_toast("Add \"update_url\" to config.json to get updates");
        return;
    }
    const rd_job_t j = {.kind = RD_JOB_UPDATE_CHECK};
    if (rd_net_submit(&j)) {
        U.checking = true;
        ui_toast("Checking for an update\xe2\x80\xa6");
        ui_invalidate();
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
    case A_UPDATE: update_pressed(); break;
    default: break;
    }
}

static void st_job(const rd_job_result_t *r)
{
    if (r->kind == RD_JOB_UPDATE) {
        U.installing = false; /* ok: ui_main restarts; else it says why */
        ui_invalidate();
    }
    if (r->kind == RD_JOB_UPDATE_CHECK) {
        U.checking = false;
        ui_invalidate();
        if (r->err != ABS_OK) {
            ui_toast("Update check failed: %s", r->detail[0] ? r->detail : abs_err_str((abs_err_t)r->err));
        } else if (!r->changed) {
            ui_toast("Up to date (%s)", rd_ota_version());
        } else if (ui_top() == &ui_status_screen_def) {
            static char text[200];
            snprintf(U.version, sizeof(U.version), "%.31s", r->detail);
            snprintf(text, sizeof(text),
                     "Version %s is ready (this reader has %s). The reader restarts to run it, and "
                     "goes back to %s by itself if the new one doesn't start.",
                     U.version, rd_ota_version(), rd_ota_version());
            ui_dialog("Install update?", text, "Install", "Not now", install_chosen, NULL);
        }
        return;
    }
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

static void st_leave(void)
{
    if (U.installing) {
        rd_net_cancel_item(U.version); /* leaving Status stops it (ui_main says so); the running firmware stays */
    }
    U.checking = U.installing = false; /* their results don't reach this screen once it's gone */
}

static void st_progress(int kind, int phase, int done, int total)
{
    (void)phase;
    if (kind == RD_JOB_UPDATE && U.installing) {
        /* redraw in 10% steps: each is a refresh of the panel */
        const int before = U.total_kb > 0 ? (int)(10LL * U.done_kb / U.total_kb) : -1;
        const int after = total > 0 ? (int)(10LL * done / total) : -1;
        U.done_kb = done;
        U.total_kb = total;
        if (after != before) {
            ui_invalidate();
        }
    }
}

const ui_screen_t ui_status_screen_def = {
    .name = "status",
    .leave = st_leave,
    .draw = st_draw,
    .on_hit = st_hit,
    .on_job = st_job,
    .on_progress = st_progress,
    .on_tick = st_tick,
};

void ui_status_open(void)
{
    if (ui_top() != &ui_status_screen_def) {
        ui_push(&ui_status_screen_def);
    }
}
