#include "rd_epd.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "epd_highlevel.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#if CONFIG_RD_TARGET_QEMU
#include "rd_qemu.h" /* emulator build: no panel, the framebuffer is dumped instead */
#endif

static const char *TAG = "epd";

static EpdiyHighlevelState s_hl;
static SemaphoreHandle_t s_lock;
static esp_pm_lock_handle_t s_pm;
static rd_epd_stats_t s_stats;
static bool s_ready;
static bool s_panel_bad; /* the last refresh failed: the panel isn't what back_fb says */
static int s_rot_deg = RD_ROT_DEFAULT;
static int s_clean_every = RD_EPD_PARTIAL_LIMIT;

#if !CONFIG_RD_TARGET_QEMU
/* epdiy waits without a limit for the panel's power-good and its frame-done: a fault there
 * left the reader frozen at full clock, deaf to BOOT, until the battery was empty. Restart
 * instead; a fault that stays ends in the start-up guard's sleep (app_main.c). */
#define REFRESH_LIMIT_US (20 * 1000000)

static void on_refresh_stuck(void *arg)
{
    (void)arg;
    ESP_LOGE(TAG, "the panel didn't finish a refresh: restarting");
    abort();
}

static esp_timer_handle_t s_stuck;
#endif

esp_err_t rd_epd_init(i2c_master_bus_handle_t bus)
{
#if CONFIG_RD_TARGET_QEMU
    (void)bus;
    epd_init_with_config(&rd_qemu_epd_board, &ED047TC1, EPD_LUT_1K, NULL);
#else
    const EpdI2cConfig i2c = {.bus_handle = bus};
    const EpdInitConfig cfg = {.i2c = &i2c};
    /* The highlevel updates always take the S3's vector lookup, which uses 1 KB of the table
     * whatever its size: EPD_LUT_64K left 63 KB of internal RAM unused, and a sync got down
     * to 2 KB free. */
    epd_init_with_config(&epd_board_v7, &ED047TC1, EPD_LUT_1K, &cfg);
#endif
    epd_set_vcom(RD_EPD_VCOM_MV);
    nvs_handle_t h;
    if (nvs_open("rd", NVS_READONLY, &h) == ESP_OK) {
        int16_t r = 0;
        if (nvs_get_i16(h, "rot", &r) == ESP_OK && (r == 90 || r == 270)) {
            s_rot_deg = r;
        }
        nvs_close(h);
    }
    epd_set_rotation(s_rot_deg == 90 ? EPD_ROT_PORTRAIT : EPD_ROT_INVERTED_PORTRAIT);
    s_hl = epd_hl_init(EPD_BUILTIN_WAVEFORM);
    s_lock = xSemaphoreCreateMutex();
    /* The waveform lookup runs on the CPU while the LCD peripheral streams lines: keep the
     * clock up during a refresh (DFS would otherwise drop it). */
    esp_err_t err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "epd", &s_pm);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        return err;
    }
#if !CONFIG_RD_TARGET_QEMU
    const esp_timer_create_args_t stuck = {.callback = on_refresh_stuck, .name = "epd_stuck"};
    if (esp_timer_create(&stuck, &s_stuck) != ESP_OK) {
        s_stuck = NULL;
    }
#endif
    s_ready = true;
    /* No clear here (it was epd_fullclear: three black/white cycles, ~1.9 s, before the UI's
     * own GC16 redraw). The panel keeps its image, the Asleep screen after a wake, until
     * the caller's first update: RD_EPD_CLEAN, one cycle and every pixel drawn from white.
     * epd_hl_init left both framebuffers white, which is what that update assumes. A caller
     * that wants partial updates over the image on the panel redraws that image and calls
     * rd_epd_mark_shown() first (a timer wake's "synced" line). */
    ESP_LOGI(TAG, "ready: %dx%d, portrait %d, VCOM %d mV", epd_width(), epd_height(), s_rot_deg,
             RD_EPD_VCOM_MV);
    return ESP_OK;
}

void rd_epd_set_rotation(int degrees)
{
    if (degrees != 90 && degrees != 270) {
        return;
    }
    s_rot_deg = degrees;
    epd_set_rotation(degrees == 90 ? EPD_ROT_PORTRAIT : EPD_ROT_INVERTED_PORTRAIT);
    nvs_handle_t h;
    if (nvs_open("rd", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i16(h, "rot", (int16_t)degrees);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "rotation: portrait %d", degrees);
}

int rd_epd_rotation(void)
{
    return s_rot_deg;
}

/* The inverse of epdiy's _rotate() for the two portrait modes. */
void rd_epd_touch_to_screen(int px, int py, int *x, int *y)
{
    if (s_rot_deg == 90) { /* EPD_ROT_PORTRAIT: phys x = 959 - y, phys y = x */
        *x = py;
        *y = RD_EPD_W - 1 - px;
    } else { /* EPD_ROT_INVERTED_PORTRAIT: phys x = y, phys y = 539 - x */
        *x = RD_EPD_H - 1 - py;
        *y = px;
    }
}

bool rd_epd_ready(void)
{
    return s_ready;
}

uint8_t *rd_epd_fb(void)
{
    return epd_hl_get_framebuffer(&s_hl);
}

void rd_epd_clear_fb(void)
{
    epd_hl_set_all_white(&s_hl);
}

void rd_epd_mark_shown(void)
{
    if (!s_ready) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_hl.back_fb, s_hl.front_fb, RD_EPD_W / 2 * RD_EPD_H);
    xSemaphoreGive(s_lock);
}

#if !CONFIG_RD_TARGET_QEMU
/* The panel temperature picks the waveform's timing. Reading it starts a TPS65185 conversion
 * and polls the bus until it is done, on every page turn; the room changes far slower than
 * that, so a reading serves for TEMP_KEEP_MS (panel powered, as epdiy's own read needs). */
#define TEMP_KEEP_MS (5 * 60 * 1000)

static int panel_temperature(void)
{
    static int temp;
    static int64_t read_at = INT64_MIN;
    const int64_t now = esp_timer_get_time() / 1000;
    if (read_at == INT64_MIN || now - read_at >= TEMP_KEEP_MS) {
        temp = (int)epd_ambient_temperature();
        read_at = now;
    }
    return temp;
}
#endif

static rd_epd_kind_t run_update(rd_epd_kind_t kind, const EpdRect *area, bool count, bool fast)
{
    if (!s_ready) {
        return kind;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_panel_bad) {
        /* epdiy marks the lines of a failed refresh as shown, so only a clean one repairs them */
        kind = RD_EPD_CLEAN;
        area = NULL;
    }
    if (kind != RD_EPD_CLEAN && !area &&
        memcmp(s_hl.front_fb, s_hl.back_fb, RD_EPD_W / 2 * RD_EPD_H) == 0) {
        /* nothing changed (a sync that brought the same content): no refresh, and it
         * doesn't count towards the clean budget */
        s_stats.skipped++;
        xSemaphoreGive(s_lock);
        return kind;
    }
    if (count && kind != RD_EPD_CLEAN && s_stats.since_clean >= s_clean_every) {
        kind = RD_EPD_CLEAN; /* ghosting budget used up */
        area = NULL;
    }
    if (s_pm) {
        esp_pm_lock_acquire(s_pm);
    }
    const int64_t t0 = esp_timer_get_time();
#if CONFIG_RD_TARGET_QEMU
    /* No panel: the framebuffer is what a refresh would show. A full-screen update makes it
     * the panel's content (as epdiy's update does with its back buffer); after an area
     * update the back buffer stays, so the next full update is never skipped wrongly. */
    static const char *const kind_tag[] = {"partial", "full", "clean"};
    rd_qemu_dump_fb(area ? (fast ? "fast-area" : "area") : fast ? "page-fast" : kind_tag[kind]);
    if (!area) {
        memcpy(s_hl.back_fb, s_hl.front_fb, RD_EPD_W / 2 * RD_EPD_H);
    }
    const enum EpdDrawError e = EPD_DRAW_SUCCESS;
#else
    if (s_stuck) {
        esp_timer_start_once(s_stuck, REFRESH_LIMIT_US);
    }
    epd_poweron();
    const int temp = panel_temperature();
    enum EpdDrawError e;
    if (kind == RD_EPD_CLEAN) {
        /* epdiy's highlevel update only drives pixels that differ from the back buffer, so
         * unchanged (ghosted) areas are never touched otherwise. Flash the panel white (one
         * black/white cycle; epd_clear()'s default takes ~1.9 s), tell epdiy so, and draw
         * everything from white. */
        epd_clear_area_cycles(epd_full_screen(), 1, 50);
        memset(s_hl.back_fb, 0xFF, RD_EPD_W / 2 * RD_EPD_H);
        e = epd_hl_update_screen(&s_hl, MODE_GC16, temp);
    } else if (kind == RD_EPD_FULL) {
        e = epd_hl_update_screen(&s_hl, MODE_GC16, temp);
    } else if (area) {
        e = epd_hl_update_area(&s_hl, fast ? MODE_DU : MODE_GL16, temp, *area);
    } else {
        e = epd_hl_update_screen(&s_hl, fast ? MODE_DU : MODE_GL16, temp);
    }
    epd_poweroff();
    if (s_stuck) {
        esp_timer_stop(s_stuck);
    }
#endif
    const int ms = (int)((esp_timer_get_time() - t0) / 1000);
    if (s_pm) {
        esp_pm_lock_release(s_pm);
    }
    s_stats.count[kind]++;
    s_stats.last_ms[kind] = ms;
    if (kind == RD_EPD_CLEAN) {
        s_stats.since_clean = 0;
    } else if (count) {
        s_stats.since_clean++;
    }
    s_panel_bad = e != EPD_DRAW_SUCCESS;
    xSemaphoreGive(s_lock);
    if (e != EPD_DRAW_SUCCESS) {
        ESP_LOGW(TAG, "update error 0x%x", (unsigned)e);
    }
    ESP_LOGD(TAG, "update kind %d: %d ms", (int)kind, ms);
    return kind;
}

rd_epd_kind_t rd_epd_update(rd_epd_kind_t kind)
{
    return run_update(kind, NULL, true, false);
}

rd_epd_kind_t rd_epd_update_area(EpdRect area)
{
    return run_update(RD_EPD_PARTIAL, &area, true, false);
}

void rd_epd_update_light(EpdRect area)
{
    run_update(RD_EPD_PARTIAL, &area, false, false);
}

void rd_epd_update_fast(EpdRect area)
{
    run_update(RD_EPD_PARTIAL, &area, false, true);
}

rd_epd_kind_t rd_epd_update_page(bool fast)
{
    return run_update(RD_EPD_PARTIAL, NULL, true, fast);
}

void rd_epd_set_clean_every(int n)
{
    s_clean_every = n < 1 ? 1 : n > 100 ? 100 : n;
}

int rd_epd_clean_every(void)
{
    return s_clean_every;
}

void rd_epd_get_stats(rd_epd_stats_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_stats;
    xSemaphoreGive(s_lock);
}
