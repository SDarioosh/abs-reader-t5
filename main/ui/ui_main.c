/* The UI task: the event loop, the screen stack, drawing and the refresh policy, buttons,
 * the idle timer and deep sleep. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_board.h"
#include "rd_console.h"
#include "rd_cover.h"
#include "rd_http_esp.h"
#include "rd_ota.h"
#include "rd_sd.h"
#include "rd_touch.h"
#include "rd_wifi.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_sleep.h"
#include "ui_tick.h"
#include "ui_widgets.h"

static const char *TAG = "ui";

#define TASK_STACK 12288
#define STACK_MAX 8
#define MAX_HITS 64
#define TOAST_MS 4000
/* Deep sleep waits this long at most for the last push (Wi-Fi included). */
#define SLEEP_PUSH_WIFI_MS 5000
#define SLEEP_PUSH_WAIT_MS 12000
/* and this long at most for a cancelled download or conversion to stop writing to the card */
#define SLEEP_NET_IDLE_MS 20000
/* Battery (not charging): a warning at BATT_LOW_PCT and below, once until it charges; at
 * BATT_EMPTY_PCT and below (two readings in a row) the book is saved and the reader sleeps
 * cleanly instead of dying in the middle of a write to the card. */
#define BATT_LOW_PCT 15
#define BATT_EMPTY_PCT 5
/* A cell this low (resting, no charger) is empty whatever the gauge says: a gauge that never
 * learned the cell (rd_board.c gauge_heal) can read 40% here. Below it the 3.3 V regulator
 * and the SD card are close to their limits, and a Wi-Fi burst could reset the reader while
 * it writes. */
#define BATT_EMPTY_MV 3350
#define BATT_CHECK_MS 60000

typedef struct {
    EpdRect r;
    int id, arg;
    bool feedback;
} hit_t;

typedef enum { REF_NONE, REF_AREA, REF_PARTIAL, REF_PAGE, REF_CLEAN } refresh_t;

static const ui_screen_t *s_stack[STACK_MAX];
static int s_depth;
static hit_t s_hits[MAX_HITS];
static int s_nhits;
static refresh_t s_ref;
static EpdRect s_ref_area;
static char s_toast[120];
static int64_t s_toast_until;
static esp_timer_handle_t s_tick;
static int s_tick_ms; /* the tick timer's period now; 0 before it runs */
/* Held while the UI task handles an event and draws: DFS would otherwise leave the CPU at
 * 40 MHz for the page's layout and glyph decompression (six times slower than 240), and a
 * page turn waited on that before the panel update even started (which holds its own lock).
 * Released before the task waits again, so light sleep comes back between events. */
static esp_pm_lock_handle_t s_busy_lock;
static bool s_busy;

static void busy(bool on)
{
    if (s_busy_lock && on != s_busy) {
        s_busy = on;
        if (on) {
            esp_pm_lock_acquire(s_busy_lock);
        } else {
            esp_pm_lock_release(s_busy_lock);
        }
    }
}

void ui_work(void)
{
    busy(true); /* the UI loop lets go before it waits again */
}

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ---- stack ---- */

const ui_screen_t *ui_top(void)
{
    return s_depth ? s_stack[s_depth - 1] : NULL;
}

bool ui_in_stack(const ui_screen_t *s)
{
    for (int i = 0; i < s_depth; i++) {
        if (s_stack[i] == s) {
            return true;
        }
    }
    return false;
}

void ui_invalidate(void)
{
    if (s_ref < REF_PARTIAL) {
        s_ref = REF_PARTIAL;
    }
}

void ui_invalidate_clean(void)
{
    s_ref = REF_CLEAN;
}

void ui_invalidate_page(void)
{
    if (s_ref < REF_PAGE) {
        s_ref = REF_PAGE;
    }
}

void ui_invalidate_area(EpdRect area)
{
    if (s_ref == REF_NONE) {
        s_ref = REF_AREA;
        s_ref_area = area;
    } else if (s_ref == REF_AREA) {
        /* two areas in one event: their bounding box */
        const int x0 = area.x < s_ref_area.x ? area.x : s_ref_area.x;
        const int y0 = area.y < s_ref_area.y ? area.y : s_ref_area.y;
        const int x1a = area.x + area.width, x1b = s_ref_area.x + s_ref_area.width;
        const int y1a = area.y + area.height, y1b = s_ref_area.y + s_ref_area.height;
        s_ref_area = (EpdRect){x0, y0, (x1a > x1b ? x1a : x1b) - x0, (y1a > y1b ? y1a : y1b) - y0};
    }
}

void ui_push(const ui_screen_t *s)
{
    if (s_depth == STACK_MAX) {
        ESP_LOGW(TAG, "screen stack full: %s replaces the top", s->name);
        ui_replace(s);
        return;
    }
    s_stack[s_depth++] = s;
    if (s->enter) {
        s->enter();
    }
    ui_invalidate();
}

void ui_pop(void)
{
    if (s_depth <= 1) {
        return;
    }
    const ui_screen_t *old = s_stack[--s_depth];
    if (old->leave) {
        old->leave();
    }
    const ui_screen_t *t = ui_top();
    if (t && t->enter && !old->overlay) {
        t->enter();
    }
    ui_invalidate();
}

void ui_replace(const ui_screen_t *s)
{
    if (s_depth == 0) {
        ui_push(s);
        return;
    }
    const ui_screen_t *old = s_stack[s_depth - 1];
    if (old->leave) {
        old->leave();
    }
    s_stack[s_depth - 1] = s;
    if (s->enter) {
        s->enter();
    }
    ui_invalidate();
}

void ui_reset(const ui_screen_t *s)
{
    while (s_depth > 0) {
        const ui_screen_t *old = s_stack[--s_depth];
        if (old->leave) {
            old->leave();
        }
    }
    ui_push(s);
}

void ui_hit(EpdRect r, int id, int arg, bool feedback)
{
    if (s_nhits < MAX_HITS) {
        s_hits[s_nhits++] = (hit_t){.r = r, .id = id, .arg = arg, .feedback = feedback};
    }
}

/* The toast's box. Showing or clearing it updates only this area (unless the same event
 * changed more): a fast area update instead of the whole panel. */
static EpdRect toast_rect(void)
{
    return (EpdRect){MARGIN, H - 150, W - 2 * MARGIN, 56};
}

void ui_toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_toast, sizeof(s_toast), fmt, ap);
    va_end(ap);
    s_toast_until = mono_ms() + TOAST_MS;
    ESP_LOGI(TAG, "toast: %s", s_toast);
    ui_invalidate_area(toast_rect());
}

/* ---- drawing ---- */

static void draw_toast(void)
{
    if (!s_toast[0]) {
        return;
    }
    const EpdRect box = toast_rect();
    const int y = box.y;
    gfx_fill(box, 0x00);
    char line[120];
    snprintf(line, sizeof(line), "%s", s_toast);
    /* cut to the box: white on black, no fitting helper for inverted text */
    while (strlen(line) > 4 && gfx_text_width(TEXT_B, line) > W - 2 * MARGIN - 32) {
        size_t n = strlen(line) - 1;
        while (n > 0 && (line[n] & 0xC0) == 0x80) {
            n--; /* whole UTF-8 characters */
        }
        line[n] = '\0';
    }
    const int tw = gfx_text_width(TEXT_B, line);
    gfx_text_inv(TEXT_B, (W - tw) / 2, y + 37, line);
}

static void draw_all(void)
{
    gfx_begin(rd_epd_fb());
    rd_epd_clear_fb();
    int base = s_depth - 1;
    while (base > 0 && s_stack[base]->overlay) {
        base--;
    }
    for (int i = base; i < s_depth; i++) {
        s_nhits = 0; /* only the topmost screen's regions take taps */
        if (s_stack[i]->draw) {
            s_stack[i]->draw();
        }
    }
    draw_toast();
}

static int s_draw_ms; /* the last draw_all(), for the console's `power` */

int ui_last_draw_ms(void)
{
    return s_draw_ms;
}

static void refresh(void)
{
    const refresh_t r = s_ref;
    s_ref = REF_NONE;
    if (r == REF_NONE) {
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    draw_all();
    s_draw_ms = (int)((esp_timer_get_time() - t0 + 500) / 1000);
    switch (r) {
    case REF_CLEAN: rd_epd_update(RD_EPD_CLEAN); break;
    case REF_PAGE: rd_epd_update_page(rd_app()->prefs.fast_turns); break;
    case REF_AREA: rd_epd_update_light(s_ref_area); break;
    default: rd_epd_update(RD_EPD_PARTIAL); break;
    }
}

/* A tap that opens something: a black frame shown at once with a fast update, so the tap
 * visibly landed before the next screen's update repaints it (Athena's press feedback). */
static void press_feedback(const hit_t *h)
{
    EpdRect r = h->r;
    if (r.x < 0) {
        r.width += r.x;
        r.x = 0;
    }
    if (r.x + r.width > W) {
        r.width = W - r.x;
    }
    if (r.width < 8 || r.height < 8) {
        return;
    }
    gfx_begin(rd_epd_fb());
    gfx_frame(r, 0x00);
    gfx_frame((EpdRect){r.x + 2, r.y + 2, r.width - 4, r.height - 4}, 0x00);
    rd_epd_update_fast(r);
}

/* ---- input ---- */

static void on_gesture(gesture_kind_t k, int x, int y)
{
    rd_app_activity();
    const ui_screen_t *t = ui_top();
    if (!t) {
        return;
    }
    if (k == GESTURE_TAP || k == GESTURE_LONG) {
        for (int i = s_nhits - 1; i >= 0; i--) { /* the last drawn wins: buttons over rows */
            const EpdRect *r = &s_hits[i].r;
            if (x >= r->x && x < r->x + r->width && y >= r->y && y < r->y + r->height) {
                const hit_t h = s_hits[i];
                if (k == GESTURE_TAP && h.feedback) {
                    press_feedback(&h);
                }
                if (h.id == UI_HIT_BACK) {
                    ui_go_back();
                    return;
                }
                if (t->on_hit) {
                    t->on_hit(h.id, h.arg, k == GESTURE_LONG);
                }
                ui_invalidate();
                return;
            }
        }
    }
    if (t->on_gesture) {
        t->on_gesture(k, x, y);
    }
}

bool ui_can_go_back(void)
{
    const ui_screen_t *t = ui_top();
    return s_depth > 1 && t && !t->overlay;
}

void ui_go_back(void)
{
    const ui_screen_t *t = ui_top();
    if (t && t->on_back && t->on_back()) {
        ui_invalidate();
        return;
    }
    ui_pop();
}

static void on_button(t5_button_t b, bool lng)
{
    rd_app_activity();
    if (b == T5_BUTTON_BOOT && lng) {
        ui_sleep_now();
        return;
    }
    if (b == T5_BUTTON_SIDE) {
        /* On the reading page it turns pages (Kobo's page buttons), unless Screen and sleep
         * says Light; the light and a clean refresh are then in the reader's menu. Every other
         * screen keeps the light, and the hold for a clean refresh. */
        if (ui_reader_side_button(lng)) {
            return;
        }
        if (lng) {
            ui_invalidate_clean(); /* held: a clean refresh against ghosting */
        } else {
            rd_app_light_toggle();
            ui_invalidate(); /* Status shows the level */
        }
        return;
    }
    ui_go_back();
}

static void on_job(rd_job_result_t *r)
{
    /* The server turned the key down (revoked, or the server changed): the key stays in NVS,
     * so check it again at once. If it is really gone the setup screen says so. Each screen
     * still gets the result. */
    if (r->err == ABS_ERR_UNAUTHORIZED && r->kind != RD_JOB_SIGN_IN && rd_app()->signed_in) {
        rd_app_sign_out();
        const rd_job_t j = {.kind = RD_JOB_SIGN_IN};
        rd_net_submit(&j);
        ui_toast("The server turned this reader's key down: checking it again");
    }
    if (r->kind == RD_JOB_UPDATE) {
        if (r->err == ABS_OK) {
            ui_restart_after_update(r->detail); /* doesn't return */
        } else if (r->err == ABS_ERR_CANCELLED) {
            ui_toast("Update stopped: this firmware stays");
        } else {
            ui_toast("Update failed: %s", r->detail[0] ? r->detail : abs_err_str((abs_err_t)r->err));
        }
    }
    if (r->kind == RD_JOB_SIGN_IN && !ui_in_stack(&ui_setup_screen)) {
        if (r->err == ABS_OK) {
            ui_toast("Signed in");
        } else {
            ui_toast("Sign-in failed: %s", abs_err_str((abs_err_t)r->err));
        }
    }
    for (int i = s_depth - 1; i >= 0; i--) {
        if (s_stack[i]->on_job) {
            s_stack[i]->on_job(r);
        }
    }
    rd_job_result_free(r);
}

static void sleep_now(const char *note);
static void keep_update_if_started(bool going_to_sleep);

static void check_battery(void)
{
    static int64_t next;
    static bool warned;
    static int empty;
    if (mono_ms() < next) {
        return;
    }
    next = mono_ms() + BATT_CHECK_MS;
    t5_battery_t b;
    if (t5_battery_read(&b) != ESP_OK || !b.present || b.charging) {
        warned = false; /* unknown, or charging: a new discharge starts */
        empty = 0;
        return;
    }
    const int pct = b.percent;
    if ((pct >= 0 && pct <= BATT_EMPTY_PCT) || b.millivolts < BATT_EMPTY_MV) {
        if (++empty >= 2) {
            ESP_LOGW(TAG, "battery at %d%% (%d mV): saving and sleeping", pct, b.millivolts);
            sleep_now("Battery empty. Plug in the charger, then press BOOT.");
        }
        return;
    }
    empty = 0;
    if (pct >= 0 && pct <= BATT_LOW_PCT && !warned) {
        warned = true;
        ui_toast("Battery low (%d%%): plug in the charger soon", pct);
    }
}

static void on_tick(void)
{
    if (s_toast[0] && mono_ms() > s_toast_until) {
        s_toast[0] = '\0';
        ui_invalidate_area(toast_rect());
    }
    check_battery();
    const int sleep_ms = rd_app()->prefs.sleep_min * 60000;
    if (rd_app_idle_ms() > sleep_ms && !rd_net_long_job()) {
        ESP_LOGI(TAG, "%d min without input: sleeping", rd_app()->prefs.sleep_min);
        ui_sleep_now();
    }
    const ui_screen_t *t = ui_top();
    if (t && t->on_tick) {
        t->on_tick();
    }
}

static void on_screen_request(const char *name)
{
    if (!name) {
        return;
    }
    if (strcmp(name, "setup") == 0) {
        ui_setup_show();
    } else if (strcmp(name, "library") == 0) {
        ui_library_show(false);
    } else if (strcmp(name, "downloaded") == 0) {
        ui_library_show(true);
    } else if (strcmp(name, "status") == 0) {
        ui_status_open();
    } else if (strcmp(name, "wifi") == 0) {
        ui_wifi_open();
    } else if (strcmp(name, "phone") == 0) {
        ui_phone_setup_open();
    } else if (strcmp(name, "reader") == 0) {
        char id[ABS_ID_LEN];
        rd_settings_get_str("last_book", id, sizeof(id));
        if (id[0]) {
            ui_reader_open(id);
        } else {
            ui_toast("No book opened yet");
        }
    } else if (strcmp(name, "menu") == 0 && ui_reader_is_open()) {
        ui_reader_menu_open();
    } else {
        ui_toast("Unknown screen \"%s\"", name);
    }
}

/* ---- start-up flow ---- */

void ui_flow_start(bool resume)
{
    if (!rd_app_has_key()) {
        rd_console_start(); /* a reader without a key takes it over the USB console ("apikey") */
    }
    if (rd_sd_mount() != RD_SD_OK) {
        ui_setup_show();
        return;
    }
    rd_http_esp_init(RD_SD_CA_PEM);
    rd_fs_mkdirs(RD_SD_BOOKS_DIR);
    if (rd_app_load_config() != RD_CFG_OK) {
        ui_setup_show();
        return;
    }
    rd_app_state_t *a = rd_app();
    char last[ABS_ID_LEN];
    rd_settings_get_str("last_book", last, sizeof(last));
    if (!a->signed_in && resume && last[0]) {
        /* Woke while reading: back on the page at once, offline; checking the key (if there
         * is one) runs in the background and only shows a toast. */
        if (rd_app_has_key()) {
            const rd_job_t j = {.kind = RD_JOB_SIGN_IN};
            rd_net_submit(&j);
        }
        ui_library_show(true);
        ui_reader_open(last);
        return;
    }
    if (!a->signed_in) {
        if (rd_app_has_key()) {
            const rd_job_t j = {.kind = RD_JOB_SIGN_IN};
            rd_net_submit(&j);
            ui_setup_signing_in();
        } else {
            ui_setup_show();
        }
        return;
    }
    if (resume && last[0]) {
        /* The whole-library sync waits until the book is closed: run now, it pushed the page
         * from the card before the book's own pull, which then offered that page back as
         * "further on elsewhere" once a page had been turned. */
        ui_library_show_behind();
        ui_reader_open(last);
        if (ui_reader_is_open()) {
            return;
        }
    }
    ui_library_show(false);
}

void ui_flow_signed_in(void)
{
    ui_library_show(false);
}

/* ---- deep sleep ---- */

/* The Asleep screen (ui_sleep.c): the last read book's cover when its Asleep image is on the
 * card (made at download time, or on the next open or sync while online), else text. Read
 * from the card only: no Wi-Fi involved. Works from any screen, reader open or not. */
_Static_assert(UI_SLEEP_W == W && UI_SLEEP_H == H, "the Asleep screen is the portrait screen");
_Static_assert(RD_SLEEP_COVER_W == UI_SLEEP_COVER_W && RD_SLEEP_COVER_H == UI_SLEEP_COVER_H,
               "sleep.rdc is rendered for the Asleep screen's box");

static void draw_asleep(const char *title, const char *note)
{
    gfx_begin(rd_epd_fb());
    rd_epd_clear_fb();
    char id[ABS_ID_LEN];
    rd_settings_get_str("last_book", id, sizeof(id));
    rd_cover_img_t cover = {0};
    bool have = false;
    if (note) {
        title = note; /* the text screen, so the note can't hide behind a cover */
    } else if (id[0] && rd_sd_state() == RD_SD_OK) {
        char path[200];
        rd_app_cover_path(id, RD_COVER_SLEEP, path, sizeof(path));
        const int64_t t0 = mono_ms();
        have = rd_cover_load(path, &cover) == RD_COVER_OK;
        ESP_LOGI(TAG, "Asleep screen: %s (%lld ms)", have ? "cover" : "text", (long long)(mono_ms() - t0));
    }
    bool chg = false;
    const int pct = ui_battery_percent(&chg);
    static ui_sleep_book_t book; /* title, % read and chapter (ui_library.c); static: 300 bytes */
    ui_library_sleep_book(note ? NULL : id, title, &book);
    ui_sleep_draw_book(have ? &cover : NULL, &book, pct, chg);
    rd_cover_free(&cover);
}

/* Wait for the result of the last push; other events are dropped (we're going to sleep). */
static void wait_for_push(void)
{
    const int64_t until = mono_ms() + SLEEP_PUSH_WAIT_MS;
    while (mono_ms() < until) {
        rd_ev_t ev;
        if (!rd_app_wait(&ev, 200)) {
            continue;
        }
        if (ev.type == RD_EV_JOB) {
            rd_job_result_t *r = ev.data;
            const bool done = r && r->kind == RD_JOB_PUSH;
            ESP_LOGI(TAG, "before sleep: %s %s", rd_job_name((rd_job_kind_t)ev.arg),
                     ev.arg2 == ABS_OK ? "ok" : abs_err_str((abs_err_t)ev.arg2));
            rd_job_result_free(r);
            if (done) {
                return;
            }
        } else if (ev.type == RD_EV_SCREEN) {
            free(ev.data);
        }
    }
    ESP_LOGW(TAG, "before sleep: push didn't finish in time (kept locally, pushed later)");
}

/* Wait until the network task has stopped (it may be writing to the card: a download, a
 * conversion, a cover); events are dropped, as in wait_for_push. */
static void wait_for_net_idle(void)
{
    const int64_t until = mono_ms() + SLEEP_NET_IDLE_MS;
    while (rd_net_busy() && mono_ms() < until) {
        rd_ev_t ev;
        if (!rd_app_wait(&ev, 100)) {
            continue;
        }
        if (ev.type == RD_EV_JOB) {
            rd_job_result_free(ev.data);
        } else if (ev.type == RD_EV_SCREEN) {
            free(ev.data);
        }
    }
    if (rd_net_busy()) {
        ESP_LOGW(TAG, "before sleep: the network task is still busy after %d s", SLEEP_NET_IDLE_MS / 1000);
    }
}

void ui_sleep_now(void)
{
    sleep_now(NULL);
}

/* note: shown on the Asleep screen instead of the cover (a reason to act on), or NULL. */
static void sleep_now(const char *note)
{
    ESP_LOGI(TAG, "going to sleep");
    ui_text_settings_flush(); /* asleep from the Text settings page: the changes stay */
    const bool reading = ui_reader_is_open();
    char title[160] = "";
    if (reading) {
        snprintf(title, sizeof(title), "%s", ui_reader_title());
    }
    rd_settings_set_int("resume", reading ? 1 : 0);
    /* Nothing new starts, and what runs stops at its next check (a download's next read, a
     * conversion's next few thousand tokens). */
    rd_net_cancel();
    rd_net_covers_abandon();
    rd_net_drop_queued();
    draw_asleep(title, note);
    rd_epd_update(RD_EPD_CLEAN); /* the image stays for hours: no ghosting */
    if (reading) {
        rd_app_book_save(true);
        if (rd_app_book_dirty() && rd_app()->signed_in && !note) { /* empty battery: no Wi-Fi */
            /* "before deep sleep if Wi-Fi connects quickly" */
            char id[ABS_ID_LEN];
            rd_settings_get_str("last_book", id, sizeof(id));
            rd_job_t j = {.kind = RD_JOB_PUSH, .wifi_ms = SLEEP_PUSH_WIFI_MS};
            snprintf(j.id, sizeof(j.id), "%s", id);
            if (rd_net_submit(&j)) {
                wait_for_push();
            }
        }
        rd_app_book_save(true);
    }
    wait_for_net_idle();
    rd_wifi_stop();
    rd_touch_sleep();
    keep_update_if_started(true);
    t5_board_deep_sleep(0);
}

void ui_restart_after_update(const char *version)
{
    ESP_LOGI(TAG, "restarting into %s", version);
    ui_text_settings_flush();
    if (ui_reader_is_open()) {
        rd_app_book_save(true);
    }
    char note[96];
    snprintf(note, sizeof(note), "Updated to %s. Restarting\xe2\x80\xa6", version);
    draw_asleep("", note);
    rd_epd_update(RD_EPD_CLEAN);
    rd_net_drop_queued();
    wait_for_net_idle();
    rd_wifi_stop();
    /* The new firmware runs on trial: if it doesn't get through start-up, the next reset
     * brings this one back (rd_ota.h). */
    esp_restart();
}

void ui_reset_reader(bool erase_card)
{
    ESP_LOGW(TAG, "reset this reader%s", erase_card ? " (and the card's folder)" : "");
    draw_asleep("", "Resetting this reader\xe2\x80\xa6");
    rd_epd_update(RD_EPD_CLEAN);
    rd_net_cancel();
    rd_net_covers_abandon();
    rd_net_drop_queued();
    wait_for_net_idle();
    rd_wifi_stop();
    if (erase_card && rd_sd_state() == RD_SD_OK && rd_fs_rmtree(RD_SD_APP_DIR) != 0) {
        ESP_LOGE(TAG, "reset: the card's folder wasn't fully removed");
    }
    keep_update_if_started(true); /* a deliberate restart from a drawn screen */
    rd_settings_erase_all();
    esp_restart();
}

/* ---- keeping an update ---- */

/* A new build runs on trial (rd_ota.h): it is kept only once it has really started, i.e. the
 * first screen has been drawn and the card is mounted, or it has run for a minute (no card),
 * or it is going to sleep from a drawn screen (a deliberate sleep: the next wake must not
 * roll a working build back). Until then a crash or a reset boots the previous build. */
#define KEEP_UPDATE_AFTER_US (60LL * 1000 * 1000)
static bool s_first_drawn, s_update_kept;

static void keep_update_if_started(bool going_to_sleep)
{
    if (s_update_kept || !s_first_drawn) {
        return;
    }
    if (going_to_sleep || rd_sd_state() == RD_SD_OK || esp_timer_get_time() >= KEEP_UPDATE_AFTER_US) {
        rd_ota_confirm();
        s_update_kept = true;
    }
}

/* ---- the task ---- */

static void tick_cb(void *arg)
{
    (void)arg;
    const rd_ev_t ev = {.type = RD_EV_TICK};
    rd_app_post(&ev);
}

static int tick_wanted_ms(void)
{
    const ui_screen_t *t = ui_top();
    return ui_tick_period_for(s_toast[0] != '\0', t && t->on_tick && t != &ui_reader_screen);
}

/* After every event: the tick at the rate the screen on top needs (ui_tick.h). */
static void tick_retune(void)
{
    const int ms = tick_wanted_ms();
    if (s_tick && s_tick_ms && ms != s_tick_ms && esp_timer_restart(s_tick, (uint64_t)ms * 1000) == ESP_OK) {
        s_tick_ms = ms;
    }
}

int ui_tick_period_ms(void)
{
    return s_tick_ms;
}

static void ui_task(void *arg)
{
    const bool resume = (bool)(intptr_t)arg;
    busy(true);
    ui_flow_start(resume);
    /* rd_epd_init() left the panel as it was (the Asleep screen after a wake): one clean
     * refresh, a single flash, draws every pixel of the first screen. */
    s_ref = REF_CLEAN;
    refresh();
    s_first_drawn = true;
    keep_update_if_started(false);
    for (;;) {
        busy(false);
        rd_ev_t ev;
        if (!rd_app_wait(&ev, 60000)) {
            continue;
        }
        if (ev.type != RD_EV_TICK) {
            busy(true); /* a tick that changes nothing stays at the low clock */
        }
        switch (ev.type) {
        case RD_EV_GESTURE:
            on_gesture((gesture_kind_t)ev.gesture, ev.x, ev.y);
            break;
        case RD_EV_BUTTON:
            on_button((t5_button_t)(ev.arg >> 1), ev.arg & 1);
            break;
        case RD_EV_JOB:
            on_job(ev.data);
            break;
        case RD_EV_PROGRESS:
            for (int i = s_depth - 1; i >= 0; i--) {
                if (s_stack[i]->on_progress) {
                    s_stack[i]->on_progress(ev.arg, ev.arg2, ev.x, ev.y);
                }
            }
            break;
        case RD_EV_TICK:
            on_tick();
            break;
        case RD_EV_REDRAW:
            if (ev.arg) {
                ui_invalidate_clean();
            } else {
                ui_invalidate();
            }
            break;
        case RD_EV_SCREEN:
            on_screen_request(ev.data);
            free(ev.data);
            break;
        case RD_EV_SLEEP:
            ui_sleep_now();
            break;
        default:
            break;
        }
        if (s_ref != REF_NONE) {
            busy(true);
        }
        refresh();
        keep_update_if_started(false);
        tick_retune();
    }
}

void ui_start(void)
{
    if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui", &s_busy_lock) != ESP_OK) {
        s_busy_lock = NULL; /* no PM (emulator): nothing to hold */
    }
    rd_epd_set_clean_every(rd_app()->prefs.clean_every);
    const esp_timer_create_args_t t = {.callback = tick_cb, .name = "ui_tick"};
    if (esp_timer_create(&t, &s_tick) == ESP_OK && esp_timer_start_periodic(s_tick, UI_TICK_MS * 1000) == ESP_OK) {
        s_tick_ms = UI_TICK_MS; /* the UI task slows it once the first screen is up (tick_retune) */
    }
    const bool resume = t5_board_wake_reason() == T5_WAKE_BUTTON && rd_settings_get_int("resume", 0);
    if (xTaskCreatePinnedToCore(ui_task, "ui", TASK_STACK, (void *)(intptr_t)resume, 4, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "the UI task didn't start: no internal RAM for its stack");
        abort(); /* start again (counted, app_main.c) rather than sit on a frozen screen */
    }
}
