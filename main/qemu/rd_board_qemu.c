/* The board layer (rd_board.h) and the touch panel (rd_touch.h) for the emulator build
 * (CONFIG_RD_TARGET_QEMU, docs/TESTING.md "Emulator run"). Espressif's QEMU has no I2C
 * peripheral and none of the T5's chips, so this stands in for board/rd_board.c and
 * board/rd_touch.c: the RTC keeps its time in RAM, the battery reads as a fixed healthy
 * value, the front light only remembers its level, the buttons and the touch panel report
 * nothing (input comes from the console's tap, swipe and button commands, which post the
 * same events), and deep sleep stops the UI instead of sleeping. */
#include <inttypes.h>
#include <stdio.h>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rd_board.h"
#include "rd_epd.h"
#include "rd_qemu.h"
#include "rd_settings.h"
#include "rd_time.h"
#include "rd_touch.h"

static const char *TAG = "board-qemu";

#define RESTART_AWAKE_MAGIC 0x57414b45u /* "WAKE", as rd_board.c */
static RTC_NOINIT_ATTR uint32_t s_restart_awake;
static t5_wake_t s_wake;
static bool s_wake_known;
static int64_t s_rtc_epoch;      /* what t5_rtc_set wrote, 0 = never (the VL flag) */
static int64_t s_rtc_set_at_us;  /* esp_timer time of that write */
static int s_light;

t5_wake_t t5_board_wake_reason(void)
{
    if (!s_wake_known) {
        s_wake_known = true;
        s_wake = esp_reset_reason() == ESP_RST_SW && s_restart_awake == RESTART_AWAKE_MAGIC
                     ? T5_WAKE_BUTTON
                     : T5_WAKE_RESET;
        s_restart_awake = 0;
    }
    return s_wake;
}

bool t5_board_woke_from_sleep(void)
{
    return t5_board_wake_reason() != T5_WAKE_RESET;
}

/* Start-up faults for the scenarios (the console's `bootfault`, kept in NVS): "board" makes
 * the next t5_board_init() fail once, "crash" makes every start-up abort until `bootfault
 * off` (the reboot-loop guard in app_main stops it after three). */
esp_err_t t5_board_init(void)
{
    const int fault = rd_settings_get_int("qfault", 0);
    if (fault == RD_QEMU_FAULT_BOARD) {
        rd_settings_set_int("qfault", 0);
        ESP_LOGE(TAG, "emulator fault: the board chips don't answer");
        return ESP_ERR_TIMEOUT;
    }
    if (fault == RD_QEMU_FAULT_CRASH) {
        ESP_LOGE(TAG, "emulator fault: crash during start-up");
        abort();
    }
    ESP_LOGI(TAG, "emulator build: I2C chips, buttons, touch and front light are stubs");
    esp_log_level_set("jpeg", ESP_LOG_DEBUG); /* which decoder each cover took */
    return ESP_OK;
}

i2c_master_bus_handle_t t5_board_i2c(void)
{
    return NULL;
}

void t5_board_log_i2c(void)
{
    printf("i2c: none (emulator)\n");
}

void t5_charger_dump(void)
{
    printf("charger: none (emulator)\n");
}

void t5_gauge_cmd(bool ocv)
{
    (void)ocv;
    printf("gauge: none (emulator)\n");
}

void t5_gauge_dm_dump(uint16_t addr, int n)
{
    (void)addr;
    (void)n;
    printf("gauge: none (emulator)\n");
}

void t5_board_print_power(void)
{
    printf("power: no power management in the emulator build\n");
}

static int s_batt_pct = 80;
static bool s_batt_charging;

void rd_qemu_set_battery(int percent, bool charging)
{
    s_batt_pct = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    s_batt_charging = charging;
}

esp_err_t t5_battery_read(t5_battery_t *out)
{
    *out = (t5_battery_t){
        .present = true, .millivolts = 3950, .milliamps = s_batt_charging ? 400 : -40,
        .percent = s_batt_pct, .percent_raw = s_batt_pct, .charging = s_batt_charging, .vbus = true,
    };
    return ESP_OK;
}

esp_err_t t5_rtc_get(int64_t *epoch, bool *valid)
{
    if (s_rtc_epoch == 0) {
        *epoch = 0;
        *valid = false;
        return ESP_OK;
    }
    *epoch = s_rtc_epoch + (esp_timer_get_time() - s_rtc_set_at_us) / 1000000;
    *valid = rd_time_is_plausible(*epoch);
    return ESP_OK;
}

esp_err_t t5_rtc_set(int64_t epoch)
{
    s_rtc_epoch = epoch;
    s_rtc_set_at_us = esp_timer_get_time();
    return ESP_OK;
}

bool t5_button_is_down(t5_button_t button)
{
    (void)button;
    return false;
}

void t5_backlight_set(int percent)
{
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    if (percent != s_light) {
        ESP_LOGI(TAG, "front light %d%%", percent);
    }
    s_light = percent;
}

esp_err_t t5_board_start_buttons(t5_button_cb_t cb, void *ctx)
{
    (void)cb;
    (void)ctx;
    return ESP_OK; /* the console's button command posts RD_EV_BUTTON directly */
}

void t5_board_side_button_input(void)
{
}

/* The Asleep screen was drawn and dumped by the caller's clean update. Dump it once more
 * (marked as the sleep frame), leave the wake marker so a console `reboot` comes back as a
 * BOOT wake (the resume path), and stop the calling task: the console stays up. */
void t5_board_quiet_pins(void)
{
}

void t5_board_sleep_if_button_stuck(void)
{
}

void t5_board_deep_sleep(uint64_t timer_us)
{
    (void)timer_us;
    rd_qemu_dump_fb("sleep");
    s_restart_awake = RESTART_AWAKE_MAGIC;
    printf("QEMU-DEEP-SLEEP: the T5 would sleep now (BOOT wakes it); `reboot` simulates the wake\n");
    fflush(stdout);
    for (;;) {
        vTaskSuspend(NULL);
    }
}

void t5_board_restart_awake(void)
{
    s_restart_awake = RESTART_AWAKE_MAGIC;
    esp_restart();
}

/* ---- touch: there is no panel; taps come from the console ---- */

esp_err_t rd_touch_init(i2c_master_bus_handle_t bus, rd_touch_cb_t cb, void *ctx)
{
    (void)bus;
    (void)cb;
    (void)ctx;
    ESP_LOGI(TAG, "no touch panel in the emulator: use the console's tap and swipe commands");
    return ESP_OK;
}

void rd_touch_sleep(void)
{
}

void rd_touch_trace(int ms)
{
    (void)ms;
    printf("touch: none (emulator)\n");
}

void rd_touch_print(void)
{
    printf("touch: none (emulator)\n");
}
