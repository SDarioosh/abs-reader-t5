/* Settings: a short list of plain actions (light, Wi-Fi, sync, turn the screen, clear ghosting,
 * update) and a second screen, "About this reader", with what the reader knows
 * about itself (Wi-Fi, server, account, battery, card, firmware, last sync, why it last
 * restarted) and "Reset this reader". The update row says "Update available" when the last
 * check (a tap here, or the weekly look during a sync) saw a newer version: the reader is
 * never interrupted for it. */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_net.h"
#include "rd_ota.h"
#include "rd_board.h"
#include "rd_log.h"
#include "rd_sd.h"
#include "rd_wifi.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

extern const ui_screen_t ui_status_screen_def;

enum { A_ROTATE = 1, A_LIGHT, A_CLEAN, A_SYNC, A_SETUP, A_UPDATE, A_ABOUT, A_WIFI, A_RESET };

extern const ui_screen_t ui_about_screen;

/* An update being checked or installed (the network task does it; the result comes back
 * through st_job, an installed one through ui_main's on_job, which restarts). */
static struct {
    bool checking, installing;
    int done_kb, total_kb;
    char version[32];
    char seen[32]; /* a newer version the last check saw */
} U;

static void line(int *y, const char *label, const char *value)
{
    gfx_text(TEXT, MARGIN, *y, label, GFX_INK);
    gfx_text_fit(TEXT_B, MARGIN + 170, *y, LIST_W - 170, value, GFX_INK);
    *y += LH + 10;
}

/* ---- About this reader ---- */

static void about_draw(void)
{
    const rd_app_state_t *a = rd_app();
    char head[64];
    snprintf(head, sizeof(head), "abs-reader %s", rd_ota_version());
    ui_header("About", head);
    int y = TOP + 50;
    char v[200];

    rd_wifi_describe(v, sizeof(v));
    line(&y, "Wi-Fi", v);
    line(&y, "Server", a->server[0] ? a->server : "not set");
    snprintf(v, sizeof(v), "%s", a->signed_in ? a->username : "not signed in");
    line(&y, "Account", v);
    bool charging = false;
    const int pct = ui_battery_percent(&charging);
    if (pct < 0) {
        snprintf(v, sizeof(v), "unknown");
    } else {
        snprintf(v, sizeof(v), "%d%%%s", pct, charging ? ", charging" : "");
    }
    line(&y, "Battery", v);
    rd_sd_describe(v, sizeof(v));
    line(&y, "Memory card", v);
    line(&y, "Version", rd_ota_version());
    rd_net_last_sync(v, sizeof(v));
    line(&y, "Last sync", v[0] ? v : "none yet");
    line(&y, "Last start", rd_log_start_reason());
    rd_log_last_problem(v, sizeof(v));
    if (v[0]) {
        line(&y, "Last problem", v); /* crashes, freezes, power dips (log.txt on the card) */
    }
    ui_list_row(y + 20, "Reset this reader", NULL, A_RESET, 0);
}

/* Reset this reader: everything kept in flash (sign-in key, saved Wi-Fi, settings) goes, and
 * on a second question the reader's folder on the card (books, covers, config.json), so it
 * can be handed to someone else. Two questions, so one stray tap can't erase anything. */
static void reset_card_chosen(int choice, void *ctx)
{
    (void)ctx;
    if (choice < 0) {
        return; /* BOOT: nothing erased */
    }
    ui_reset_reader(choice == 0);
}

static void reset_chosen(int choice, void *ctx)
{
    (void)ctx;
    if (choice != 0) {
        return;
    }
    const bool card = rd_sd_state() == RD_SD_OK;
    if (!card) {
        ui_reset_reader(false);
        return;
    }
    ui_dialog("Erase the card too?",
              "Also erase the reader's folder on the memory card: downloaded books, covers and "
              "config.json (with its Wi-Fi passwords and server).",
              "Erase it", "Keep it", reset_card_chosen, NULL);
}

static void about_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    if (id == A_RESET) {
        ui_dialog("Reset this reader?",
                  "This erases the sign-in key, the saved Wi-Fi networks and all settings, then "
                  "restarts. Do this before giving the reader to someone else.",
                  "Reset", "Cancel", reset_chosen, NULL);
    }
}

static void about_tick(void)
{
    static int n;
    if (++n % 15 == 0) {
        ui_invalidate(); /* battery, Wi-Fi state */
    }
}

const ui_screen_t ui_about_screen = {
    .name = "about",
    .draw = about_draw,
    .on_hit = about_hit,
    .on_tick = about_tick,
};

/* ---- Settings ---- */

static void st_draw(void)
{
    const rd_app_state_t *a = rd_app();
    ui_header("Settings", NULL);
    int y = TOP + 4;
    char v[48];

    const int light = rd_app_light();
    if (light > 0) {
        snprintf(v, sizeof(v), "%d%%", light);
    } else {
        snprintf(v, sizeof(v), "Off");
    }
    y = ui_list_row(y, "Light", v, A_LIGHT, 0);
    rd_wifi_net_t nets[RD_WIFI_MAX];
    const int nnets = rd_app_wifi_networks(nets, RD_WIFI_MAX);
    memset(nets, 0, sizeof(nets));
    if (nnets > 0) {
        snprintf(v, sizeof(v), "%d saved", nnets);
    } else {
        snprintf(v, sizeof(v), "none yet");
    }
    y = ui_list_row(y, "Wi-Fi", v, A_WIFI, 0);
    y = ui_list_row(y, "Sync my books now", NULL, A_SYNC, 0);
    y = ui_list_row(y, "Turn the screen around", NULL, A_ROTATE, 0);
    y = ui_list_row(y, "Clear ghosting", NULL, A_CLEAN, 0);
    if (U.installing) {
        if (U.total_kb > 0) {
            snprintf(v, sizeof(v), "%d%%, tap to stop", (int)(100LL * U.done_kb / U.total_kb));
        } else {
            snprintf(v, sizeof(v), "tap to stop");
        }
    } else if (U.checking) {
        snprintf(v, sizeof(v), "checking\xe2\x80\xa6");
    } else if (rd_net_update_available(U.seen, sizeof(U.seen))) {
        snprintf(v, sizeof(v), "Update available");
    } else {
        snprintf(v, sizeof(v), "%s", rd_ota_version());
    }
    y = ui_list_row(y, "Update the reader", v, A_UPDATE, 0);
    y = ui_list_row(y, "About this reader", NULL, A_ABOUT, 0);
    /* No "Sign out": the reader's key is set over the USB console and a tap here must not be
     * able to undo it. */
    if (!a->signed_in) {
        y = ui_list_row(y, "Set up sign-in", NULL, A_SETUP, 0);
    }
    (void)y;
}

/* An update takes a few minutes of Wi-Fi and flash writes, and a reader that dies halfway is
 * only saved by the rollback: below this charge it waits for the charger. */
#define UPDATE_MIN_BATTERY 30

/* True when the battery is too low to install (and says so). Unknown charge doesn't stop it. */
static bool battery_too_low(void)
{
    bool charging = false;
    const int pct = ui_battery_percent(&charging);
    if (pct >= 0 && pct < UPDATE_MIN_BATTERY && !charging) {
        ui_toast("Battery %d%%: charge to %d%% or plug in first", pct, UPDATE_MIN_BATTERY);
        return true;
    }
    return false;
}

static void install_chosen(int choice, void *ctx)
{
    (void)ctx;
    if (choice != 0) {
        return;
    }
    if (battery_too_low()) {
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

static void st_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_ROTATE:
        rd_epd_set_rotation(rd_epd_rotation() == 270 ? 90 : 270);
        ui_invalidate_clean();
        break;
    case A_LIGHT: ui_light_open(); break;
    case A_WIFI: ui_wifi_open(); break;
    case A_ABOUT: ui_push(&ui_about_screen); break;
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
        } else if (ui_top() == &ui_status_screen_def && !battery_too_low()) {
            static char text[320]; /* the dialog's room */
            snprintf(U.version, sizeof(U.version), "%.31s", r->detail);
            if (r->notes && r->notes[0]) {
                /* what's new (the release's CHANGELOG section, shortened to fit) */
                snprintf(text, sizeof(text),
                         "New in %s: %.160s\nIt restarts to run it, and goes back to %s by itself if "
                         "it doesn't start properly.",
                         U.version, r->notes, rd_ota_version());
            } else {
                snprintf(text, sizeof(text),
                         "Version %s is ready (this reader has %s). The reader restarts to run it, and "
                         "goes back to %s by itself if the new one doesn't start properly.",
                         U.version, rd_ota_version(), rd_ota_version());
            }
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
