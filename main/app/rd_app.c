#include "rd_app.h"
#include "cJSON.h"
#include "rd_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "rd_board.h"
#include "rd_sd.h"
#include "rd_time.h"
#include "rd_wifi.h"

static const char *TAG = "app";

#define QUEUE_LEN 24
#define SAVE_EVERY_MS 10000
#define CONFIG_MAX 16384

static QueueHandle_t s_q;
static rd_app_state_t s_app;

static SemaphoreHandle_t s_clock_lock;
static rd_clock_t s_clock;

static SemaphoreHandle_t s_book_lock, s_files_lock;
static SemaphoreHandle_t s_wifi_lock; /* the NVS Wi-Fi lists: UI task and network task */
static struct {
    bool open;
    char item_id[ABS_ID_LEN];
    char path[200];
    rd_progress_t p;
    uint32_t gen;
    bool needs_save;
    int64_t saved_at_ms;
} s_book;

static esp_timer_handle_t s_light_timer;
static volatile bool s_lit;
static volatile int64_t s_last_input_ms;

/* cJSON makes one small block per value: a library page or /api/me is thousands of them,
 * and each is under the 16 KB "always internal" size, so by default they all land in internal
 * RAM, the RAM the SD card's DMA and the radio need, and leave it in pieces. In PSRAM they
 * cost nothing that matters (the parse is a fraction of the network wait). free() releases
 * either kind, so blocks made before this or by the fallback free the same way. */
static void *json_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

void rd_app_init(void)
{
    cJSON_Hooks hooks = {.malloc_fn = json_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    s_q = xQueueCreate(QUEUE_LEN, sizeof(rd_ev_t));
    s_clock_lock = xSemaphoreCreateMutex();
    s_book_lock = xSemaphoreCreateMutex();
    s_files_lock = xSemaphoreCreateMutex();
    s_wifi_lock = xSemaphoreCreateMutex();
    rd_settings_load_clock(&s_clock);
    rd_settings_load_prefs(&s_app.prefs);
    rd_settings_load_layout(&s_app.layout);
    s_last_input_ms = esp_timer_get_time() / 1000;
}

/* Ticks and progress come again soon: they leave the last places in the queue to the events
 * that don't (a job's result, a button), so a slow UI (the panel busy, or the flash busy
 * writing an update) drops a progress step, never a result. */
#define QUEUE_KEEP_FREE 6

bool rd_app_post(const rd_ev_t *ev)
{
    if ((ev->type == RD_EV_TICK || ev->type == RD_EV_PROGRESS) && uxQueueSpacesAvailable(s_q) <= QUEUE_KEEP_FREE) {
        return false; /* the next one says the same, newer */
    }
    if (xQueueSend(s_q, ev, 0) != pdTRUE) {
        ESP_LOGW(TAG, "event queue full: event %d dropped", ev->type);
        return false;
    }
    return true;
}

bool rd_app_wait(rd_ev_t *ev, int timeout_ms)
{
    return xQueueReceive(s_q, ev, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

rd_app_state_t *rd_app(void)
{
    return &s_app;
}

/* ---- config ---- */

int rd_app_config_wifi(rd_wifi_net_t *out)
{
    rd_wifi_net_t hidden[RD_CFG_MAX_WIFI];
    const int nh = rd_settings_load_wifi_hidden(hidden, RD_CFG_MAX_WIFI);
    const int n = rd_wifilist_drop_hidden(out, s_app.cfg.wifi, s_app.cfg.nwifi, hidden, nh);
    memset(hidden, 0, sizeof(hidden));
    return n;
}

int rd_app_wifi_networks(rd_wifi_net_t *out, int max)
{
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX], cfg[RD_CFG_MAX_WIFI];
    const int ns = rd_settings_load_wifi(saved, RD_WIFI_SAVED_MAX);
    const int nc = rd_app_config_wifi(cfg);
    const int n = rd_wifilist_merge(out, max, saved, ns, cfg, nc);
    memset(saved, 0, sizeof(saved));
    memset(cfg, 0, sizeof(cfg));
    return n;
}

void rd_app_apply_wifi(void)
{
    rd_wifi_net_t all[RD_WIFI_MAX];
    const int n = rd_app_wifi_networks(all, RD_WIFI_MAX);
    rd_wifi_set_networks(all, n);
    memset(all, 0, sizeof(all));
}

static void wifi_lock(void)
{
    if (s_wifi_lock) {
        xSemaphoreTake(s_wifi_lock, portMAX_DELAY);
    }
}

static void wifi_unlock(void)
{
    if (s_wifi_lock) {
        xSemaphoreGive(s_wifi_lock);
    }
}

int rd_app_save_wifi(const rd_wifi_net_t *net)
{
    wifi_lock();
    rd_wifi_net_t list[RD_WIFI_SAVED_MAX], hidden[RD_CFG_MAX_WIFI];
    int n = rd_settings_load_wifi(list, RD_WIFI_SAVED_MAX);
    bool known = false;
    for (int i = 0; i < n && !known; i++) {
        known = strcmp(list[i].ssid, net->ssid) == 0;
    }
    const bool full = n == RD_WIFI_SAVED_MAX && !known;
    n = rd_wifilist_add(list, n, RD_WIFI_SAVED_MAX, net);
    bool ok = rd_settings_save_wifi(list, n);
    /* config.json's entries of that name, if forgotten here, count again */
    int nh = rd_settings_load_wifi_hidden(hidden, RD_CFG_MAX_WIFI);
    const int left = rd_wifilist_unhide(hidden, nh, net->ssid);
    if (left != nh) {
        ok = rd_settings_save_wifi_hidden(hidden, left) && ok;
    }
    rd_app_apply_wifi();
    wifi_unlock();
    ESP_LOGI(TAG, "saved \"%s\" (%d on the reader)%s", net->ssid, n, ok ? "" : ": NOT written to flash");
    memset(list, 0, sizeof(list));
    memset(hidden, 0, sizeof(hidden));
    return !ok ? RD_WIFI_SAVE_FAILED : full ? RD_WIFI_SAVED_REPLACED : RD_WIFI_SAVED;
}

bool rd_app_forget_wifi(const char *ssid)
{
    wifi_lock();
    rd_wifi_net_t list[RD_WIFI_SAVED_MAX], hidden[RD_CFG_MAX_WIFI];
    const int n0 = rd_settings_load_wifi(list, RD_WIFI_SAVED_MAX);
    const int n = rd_wifilist_remove(list, n0, ssid);
    bool ok = n == n0 || rd_settings_save_wifi(list, n);
    /* and config.json's entries of that name: the file stays as it is. Only when it names it:
     * with no card in, the file's other forgotten entries must not be dropped. */
    int nh = rd_settings_load_wifi_hidden(hidden, RD_CFG_MAX_WIFI);
    bool named = false;
    for (int i = 0; i < s_app.cfg.nwifi && !named; i++) {
        named = strcmp(s_app.cfg.wifi[i].ssid, ssid) == 0;
    }
    if (named) {
        nh = rd_wifilist_hide(hidden, nh, RD_CFG_MAX_WIFI, s_app.cfg.wifi, s_app.cfg.nwifi, ssid);
        ok = rd_settings_save_wifi_hidden(hidden, nh) && ok;
    }
    rd_app_apply_wifi();
    wifi_unlock();
    ESP_LOGI(TAG, "forgot \"%s\" (%d on the reader, %d of config.json's left out)%s", ssid, n, nh,
             ok ? "" : ": NOT written to flash");
    memset(list, 0, sizeof(list));
    memset(hidden, 0, sizeof(hidden));
    return ok;
}

rd_cfg_state_t rd_app_load_config(void)
{
    rd_app_state_t *a = &s_app;
    a->cfg_err[0] = '\0';
    char *json = rd_fs_read_all(RD_SD_CONFIG, CONFIG_MAX, NULL);
    if (!json && !rd_fs_exists(RD_SD_CONFIG)) {
        /* A rewrite (rd_fs_write_all) cut off between removing the old file and renaming the
         * new one: the .tmp is the complete new copy. Put it back in place. */
        const char *tmp = RD_SD_CONFIG ".tmp";
        json = rd_fs_read_all(tmp, CONFIG_MAX, NULL);
        if (json) {
            ESP_LOGW(TAG, "config.json missing: using config.json.tmp");
            if (rename(tmp, RD_SD_CONFIG) != 0) {
                ESP_LOGW(TAG, "couldn't rename config.json.tmp back");
            }
        }
    }
    rd_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    bool from_reader = false; /* no config.json: the server that came with the key (console) */
    if (!json && !rd_fs_exists(RD_SD_CONFIG)) {
        from_reader = rd_settings_load_login(cfg.server, sizeof(cfg.server));
    }
    if (!from_reader) {
        if (!json) {
            a->cfg_state = rd_fs_exists(RD_SD_CONFIG) ? RD_CFG_INVALID : RD_CFG_MISSING;
            if (a->cfg_state == RD_CFG_INVALID) {
                snprintf(a->cfg_err, sizeof(a->cfg_err), "config.json can't be read (larger than %d KB?)",
                         CONFIG_MAX / 1024);
            }
            a->signed_in = false;
            return a->cfg_state;
        }
        const int rc = rd_config_parse(json, &cfg, a->cfg_err, sizeof(a->cfg_err));
        free(json);
        if (rc != 0) {
            a->cfg_state = RD_CFG_INVALID;
            a->signed_in = false;
            ESP_LOGW(TAG, "%s", a->cfg_err);
            return a->cfg_state;
        }
    }
    a->cfg = cfg;
    a->cfg_state = RD_CFG_OK;
    abs_normalize_url(cfg.server, a->server, sizeof(a->server));
    if (cfg.timezone[0]) {
        setenv("TZ", cfg.timezone, 1);
        tzset();
    }
    rd_app_apply_wifi();

    /* The stored key counts only for the server it was checked against: a config.json
     * pointing somewhere else checks it again. */
    char srv[ABS_URL_LEN];
    abs_tokens_t tok;
    const bool have_key = rd_settings_load_tokens(&tok);
    const bool have_acc = rd_settings_load_account(srv, sizeof(srv), a->username, sizeof(a->username),
                                                   a->user_id, sizeof(a->user_id));
    a->signed_in = have_key && have_acc && strcmp(srv, a->server) == 0;
    if (have_acc && !a->signed_in) {
        ESP_LOGI(TAG, "the key was checked for another server: checking it again");
        rd_settings_sign_out();
    }
    if (!a->signed_in) {
        a->user_id[0] = '\0';
        a->username[0] = '\0';
    }
    memset(&tok, 0, sizeof(tok));

    /* The console is off unless config.json asks for it (it can drive the whole reader), except
     * on a reader that isn't signed in (no key yet, a wrong server, a revoked key): that's how
     * the key gets in or is replaced ("apikey"). A signed-in reader has no console. */
    if (cfg.console || !a->signed_in) {
        rd_console_start();
    }
    ESP_LOGI(TAG, "config: %d Wi-Fi network(s) in config.json, %s, %s", cfg.nwifi,
             a->signed_in ? "signed in" : "not signed in", have_key ? "key present" : "no key");
    return a->cfg_state;
}

void rd_app_set_signed_in(const char *user_id, const char *username)
{
    snprintf(s_app.user_id, sizeof(s_app.user_id), "%s", user_id ? user_id : "");
    snprintf(s_app.username, sizeof(s_app.username), "%s", username ? username : "");
    rd_settings_save_account(s_app.server, s_app.username, s_app.user_id);
    s_app.signed_in = true;
}

void rd_app_sign_out(void)
{
    rd_settings_sign_out(); /* the key stays: the next start checks it again */
    s_app.signed_in = false;
    s_app.user_id[0] = '\0';
    s_app.username[0] = '\0';
}

bool rd_app_has_key(void)
{
    abs_tokens_t tok;
    const bool have = rd_settings_load_tokens(&tok);
    memset(&tok, 0, sizeof(tok));
    return have;
}

/* ---- clock ---- */

int64_t rd_app_now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

void rd_app_clock_get(rd_clock_t *out)
{
    xSemaphoreTake(s_clock_lock, portMAX_DELAY);
    *out = s_clock;
    xSemaphoreGive(s_clock_lock);
}

rd_clock_t *rd_app_clock_ptr(void)
{
    return &s_clock;
}

void rd_app_clock_record(int64_t server_ms, int64_t local_ms)
{
    /* A device clock that was never set (no RTC time, no SNTP yet) is put right from the
     * server's Date header: file times and the Status screen's clock read sensibly. The
     * offset is then measured against the clock as set (rd_clock_observe), and the clock is
     * set under the lock so no reader pairs the new offset with the old clock. */
    const bool local_ok = rd_time_is_plausible(local_ms / 1000);
    const bool server_ok = rd_time_is_plausible(server_ms / 1000);
    xSemaphoreTake(s_clock_lock, portMAX_DELAY);
    const rd_clock_step_t step = rd_clock_observe(&s_clock, server_ms, local_ms, local_ok,
                                                  server_ok);
    if (step.set_device) {
        const struct timeval tv = {.tv_sec = (time_t)step.device_s};
        settimeofday(&tv, NULL);
    }
    const rd_clock_t c = s_clock;
    xSemaphoreGive(s_clock_lock);
    if (step.save) {
        rd_settings_save_clock(&c);
    }
    if (step.set_device) {
        t5_rtc_set(step.device_s);
        ESP_LOGI(TAG, "clock set from the server's Date header");
    }
}

/* ---- the open book ---- */

void rd_app_book_path(const char *item_id, const char *leaf, char *out, size_t len)
{
    snprintf(out, len, "%s/%s%s%s", RD_SD_BOOKS_DIR, item_id, leaf && *leaf ? "/" : "",
             leaf ? leaf : "");
}

void rd_app_cover_path(const char *item_id, rd_cover_kind_t kind, char *out, size_t len)
{
    switch (kind) {
    case RD_COVER_THUMB: snprintf(out, len, "%s/%s-t.rdc", RD_SD_COVERS_DIR, item_id); break;
    case RD_COVER_DETAIL: snprintf(out, len, "%s/%s-d.rdc", RD_SD_COVERS_DIR, item_id); break;
    default: rd_app_book_path(item_id, "sleep.rdc", out, len); break;
    }
}

void rd_app_book_open(const char *item_id, rd_progress_t *loaded)
{
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    const uint32_t gen = s_book.gen + 1; /* a pull from before a reopen mustn't match (merge_back) */
    memset(&s_book, 0, sizeof(s_book));
    s_book.gen = gen;
    s_book.open = true;
    snprintf(s_book.item_id, sizeof(s_book.item_id), "%s", item_id);
    rd_app_book_path(item_id, "progress.json", s_book.path, sizeof(s_book.path));
    xSemaphoreTake(s_files_lock, portMAX_DELAY);
    rd_progress_load(s_book.path, &s_book.p);
    xSemaphoreGive(s_files_lock);
    if (!s_book.p.exists) {
        snprintf(s_book.p.item_id, sizeof(s_book.p.item_id), "%s", item_id);
    }
    s_book.saved_at_ms = esp_timer_get_time() / 1000;
    if (loaded) {
        *loaded = s_book.p;
    }
    xSemaphoreGive(s_book_lock);
}

void rd_app_book_close(void)
{
    rd_app_book_save(true);
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    s_book.open = false;
    xSemaphoreGive(s_book_lock);
}

bool rd_app_book_snapshot(const char *item_id, rd_progress_t *out, uint32_t *gen)
{
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    const bool ok = s_book.open && (!item_id || strcmp(item_id, s_book.item_id) == 0);
    if (ok) {
        *out = s_book.p;
        if (gen) {
            *gen = s_book.gen;
        }
    }
    xSemaphoreGive(s_book_lock);
    return ok;
}

void rd_app_book_local_change(const char *locator, const char *cfi, double progress, bool finished)
{
    rd_clock_t clock;
    rd_app_clock_get(&clock);
    rd_sync_t s = {
        .client = NULL,
        .clock = &clock,
        .now_ms = rd_app_now_ms,
        .books_dir = RD_SD_BOOKS_DIR,
    };
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    if (s_book.open) {
        rd_sync_local_change(&s, &s_book.p, locator, cfi, progress, finished);
        s_book.gen++;
        s_book.needs_save = true;
    }
    xSemaphoreGive(s_book_lock);
}

void rd_app_book_replace(const rd_progress_t *p, bool save_now)
{
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    if (s_book.open) {
        s_book.p = *p;
        s_book.gen++;
        s_book.needs_save = true;
    }
    xSemaphoreGive(s_book_lock);
    if (save_now) {
        rd_app_book_save(true);
    }
}

void rd_app_book_merge_back(const rd_progress_t *copy, uint32_t gen)
{
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    if (s_book.open && strcmp(copy->item_id, s_book.item_id) == 0) {
        if (gen == s_book.gen) {
            s_book.p = *copy;
        } else {
            /* Pages were turned while the copy was on the network: the local position is
             * newer and stays dirty; keep what the server confirmed. */
            s_book.p.remote_updated_at = copy->remote_updated_at;
            if (copy->has_base) {
                rd_progress_set_base(&s_book.p, copy->base_location, copy->base_progress, copy->base_finished);
            }
            if (!copy->discard_pending) {
                s_book.p.discard_pending = false;
            }
        }
        s_book.needs_save = true;
    }
    xSemaphoreGive(s_book_lock);
}

void rd_app_book_save(bool force)
{
    const int64_t now = esp_timer_get_time() / 1000;
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    if (!s_book.open || !s_book.needs_save || (!force && now - s_book.saved_at_ms < SAVE_EVERY_MS)) {
        xSemaphoreGive(s_book_lock);
        return;
    }
    const rd_progress_t p = s_book.p;
    char path[sizeof(s_book.path)];
    memcpy(path, s_book.path, sizeof(path));
    s_book.needs_save = false;
    s_book.saved_at_ms = now;
    xSemaphoreGive(s_book_lock);
    /* The network task may be writing this file (rd_sync_push saves it): don't wait for it,
     * try again on the next call. A forced save (close, sleep) waits a little. */
    if (xSemaphoreTake(s_files_lock, force ? pdMS_TO_TICKS(3000) : 0) != pdTRUE) {
        xSemaphoreTake(s_book_lock, portMAX_DELAY);
        s_book.needs_save = true;
        xSemaphoreGive(s_book_lock);
        return;
    }
    const bool saved = rd_progress_save(path, &p) == 0;
    xSemaphoreGive(s_files_lock);
    static bool warned;
    if (!saved) { /* card error or full: again on the next call */
        if (!warned) {
            ESP_LOGW(TAG, "progress.json not saved");
        }
        xSemaphoreTake(s_book_lock, portMAX_DELAY);
        if (s_book.open && strcmp(s_book.item_id, p.item_id) == 0) {
            s_book.needs_save = true;
        }
        xSemaphoreGive(s_book_lock);
    }
    warned = !saved;
}

bool rd_app_book_dirty(void)
{
    xSemaphoreTake(s_book_lock, portMAX_DELAY);
    const bool d = s_book.open && s_book.p.dirty;
    xSemaphoreGive(s_book_lock);
    return d;
}

void rd_app_files_lock(void)
{
    xSemaphoreTake(s_files_lock, portMAX_DELAY);
}

void rd_app_files_unlock(void)
{
    xSemaphoreGive(s_files_lock);
}

/* ---- activity and the front light (Athena pda_app.c) ---- */

int rd_app_light_idle_min(void)
{
    const int m = rd_settings_get_int("light_idle", RD_LIGHT_IDLE_MS / 60000);
    return m < 0 || m > 120 ? RD_LIGHT_IDLE_MS / 60000 : m;
}

void rd_app_set_light_idle_min(int minutes)
{
    rd_settings_set_int("light_idle", minutes);
    if (s_app.prefs.light > 0) {
        rd_app_activity(); /* the timer restarts with the new time */
    }
}

static void light_on_for_a_while(void)
{
    if (!s_light_timer) {
        return;
    }
    esp_timer_stop(s_light_timer);
    t5_backlight_set(s_app.prefs.light);
    s_lit = s_app.prefs.light > 0;
    const int idle_min = rd_app_light_idle_min();
    if (s_app.prefs.light > 0 && idle_min > 0) {
        esp_timer_start_once(s_light_timer, (uint64_t)idle_min * 60 * 1000 * 1000);
    }
}

static void on_light_idle(void *arg)
{
    (void)arg;
    t5_backlight_set(0);
    s_lit = false;
}

void rd_app_activity(void)
{
    s_last_input_ms = esp_timer_get_time() / 1000;
    if (!s_light_timer) {
        const esp_timer_create_args_t lt = {.callback = on_light_idle, .name = "light"};
        if (esp_timer_create(&lt, &s_light_timer) != ESP_OK) {
            s_light_timer = NULL;
            return;
        }
    }
    if (s_app.prefs.light > 0) {
        light_on_for_a_while();
    }
}

int64_t rd_app_idle_ms(void)
{
    return esp_timer_get_time() / 1000 - s_last_input_ms;
}

int rd_app_light(void)
{
    return s_app.prefs.light;
}

void rd_app_set_light(int percent)
{
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    if (percent != s_app.prefs.light) {
        s_app.prefs.light = (uint8_t)percent;
        if (percent > 0) {
            s_app.prefs.light_on = (uint8_t)percent;
        }
        rd_settings_save_prefs(&s_app.prefs);
        ESP_LOGI(TAG, "front light %d%%", percent);
    }
    if (!s_light_timer) {
        rd_app_activity();
    }
    light_on_for_a_while();
}

void rd_app_light_toggle(void)
{
    if (s_app.prefs.light > 0 && !s_lit) {
        light_on_for_a_while(); /* off for idleness: just back on */
    } else {
        rd_app_set_light(s_app.prefs.light > 0 ? 0 : s_app.prefs.light_on);
    }
}

int rd_app_light_next(int percent)
{
    return percent <= 0 ? 25 : percent < 50 ? 50 : percent < 100 ? 100 : 0;
}
