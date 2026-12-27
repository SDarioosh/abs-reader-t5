/* abs-reader: an Audiobookshelf ebook reader for the LilyGO T5 E-Paper Pro (docs/DESIGN.md).
 *
 * Boot: NVS, the board (I2C, PCA9535, RTC, light sleep), the clock from the RTC, the e-paper
 * (epdiy), touch, buttons, Wi-Fi (off until a job needs it), the network task, the screens
 * and the USB console. The UI task owns the screen; the network task does all server work
 * and reports back through the event queue, so a page turn never waits on Wi-Fi.
 *
 * Buttons: BOOT short = back (in a book: to the library), BOOT held 1 s = deep sleep (a BOOT
 * press wakes it, back on the same page), the side button short = front light on/off, held
 * = clean refresh. */
#include <stdio.h>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "rd_app.h"
#include "rd_board.h"
#include "rd_console.h"
#include "gfx.h"
#include "rd_epd.h"
#include "rd_log.h"
#include "rd_net.h"
#include "rd_settings.h"
#include "rd_time.h"
#include "rd_touch.h"
#include "rd_wifi.h"
#include "ui.h"
#include "ui_sleep.h"

static const char *TAG = "app";

static void on_button(t5_button_t b, t5_press_t p, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "button %s %s", b == T5_BUTTON_BOOT ? "boot" : "side",
             p == T5_PRESS_SHORT ? "short" : "long");
    const rd_ev_t ev = {.type = RD_EV_BUTTON, .arg = ((int)b << 1) | (p == T5_PRESS_LONG)};
    rd_app_post(&ev);
}

static void on_touch(const gesture_t *g, void *ctx)
{
    (void)ctx;
    const rd_ev_t ev = {.type = RD_EV_GESTURE, .gesture = (uint8_t)g->kind, .x = g->x, .y = g->y};
    rd_app_post(&ev);
}

/* The system clock starts at 1970 after power-on and deep sleep; the RTC (kept by its own
 * cell) has the time SNTP or a server's Date header last set. Progress timestamps need it. */
static void clock_from_rtc(void)
{
    int64_t epoch = 0;
    bool valid = false;
    if (t5_rtc_get(&epoch, &valid) == ESP_OK && valid && rd_time_is_plausible(epoch)) {
        const struct timeval tv = {.tv_sec = (time_t)epoch, .tv_usec = 0};
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "clock from RTC: %lld", (long long)epoch);
    } else {
        ESP_LOGW(TAG, "RTC has no valid time: waiting for SNTP or the server's Date header");
    }
}

/* Start-up must not end in a reboot loop: with CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT a chip
 * that fails the same way every boot would restart forever, the screen frozen on its last
 * image and the battery draining. A marker in RTC memory (kept across a crash, not across
 * power-off) is set until the reader has run BOOT_SETTLED_S; a crash with the marker set counts,
 * and after BOOT_CRASHES_MAX of them in a row the reader sleeps until BOOT is pressed. The
 * e-paper driver (epdiy) aborts by itself when its chips don't answer, so this is the only
 * guard for it. */
#define BOOT_MARK 0x424f4f54u /* "BOOT" */
#define BOOT_CRASHES_MAX 3
#define BOOT_SETTLED_S 60 /* past the first panel refresh, page and sync, which can crash too */
static RTC_NOINIT_ATTR uint32_t s_boot_mark, s_boot_crashes;

static bool boot_keeps_crashing(void)
{
    const esp_reset_reason_t r = esp_reset_reason();
    const bool crashed = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
                         r == ESP_RST_WDT || r == ESP_RST_BROWNOUT; /* a weak cell and the radio */
    s_boot_crashes = crashed && s_boot_mark == BOOT_MARK ? s_boot_crashes + 1 : 0;
    s_boot_mark = BOOT_MARK;
    if (s_boot_crashes > 0) {
        ESP_LOGE(TAG, "the last start-up crashed (%u in a row)", (unsigned)s_boot_crashes);
    }
    return s_boot_crashes >= BOOT_CRASHES_MAX;
}

static void boot_settled(void *arg)
{
    (void)arg;
    s_boot_mark = 0;
}

/* The reader can't start: say so on the panel when it works, then deep sleep. A BOOT press
 * wakes it into a fresh start (the retry). Doesn't return. */
static void cannot_start(bool epd_ok, const char *detail)
{
    ESP_LOGE(TAG, "can't start: %s", detail);
    if (epd_ok) {
        gfx_begin(rd_epd_fb());
        rd_epd_clear_fb();
        ui_fault_draw("The reader couldn't start.", detail);
        rd_epd_update(RD_EPD_CLEAN);
    }
#if CONFIG_RD_TARGET_QEMU
    rd_settings_init(); /* for the console's `bootfault off` */
    rd_console_start(); /* the emulator's `reboot` stands in for the BOOT press */
#endif
    s_boot_mark = 0; /* a clean stop, not a crash */
    t5_board_deep_sleep(0);
}

void app_main(void)
{
    t5_board_quiet_pins();
    t5_board_sleep_if_button_stuck();
    if (boot_keeps_crashing()) {
        char d[96];
        snprintf(d, sizeof(d), "It stopped %u times in a row while starting.", (unsigned)s_boot_crashes);
        cannot_start(false, d);
    }
    rd_settings_init();
    const t5_wake_t wake = t5_board_wake_reason();
    const esp_err_t board_err = t5_board_init();
    if (board_err != ESP_OK) {
        /* The panel shares the bus: try it for the message (a crash in there is counted). */
#if CONFIG_RD_TARGET_QEMU
        const bool epd_ok = rd_epd_init(NULL) == ESP_OK; /* no I2C in the emulator */
#else
        const bool epd_ok = t5_board_i2c() && rd_epd_init(t5_board_i2c()) == ESP_OK;
#endif
        char d[96];
        snprintf(d, sizeof(d), "Board chips didn't answer (%s).", esp_err_to_name(board_err));
        cannot_start(epd_ok, d);
    }
    if (wake == T5_WAKE_BUTTON) {
        ESP_LOGI(TAG, "woke from deep sleep (BOOT)");
    }
    clock_from_rtc();
    rd_log_init(); /* the card's log (rd_log.h): why the chip started, warnings from here on */
    rd_app_init();
    const esp_err_t epd_err = rd_epd_init(t5_board_i2c());
    if (epd_err != ESP_OK) {
        char d[96];
        snprintf(d, sizeof(d), "The screen didn't start (%s).", esp_err_to_name(epd_err));
        cannot_start(false, d);
    }
    if (rd_touch_init(t5_board_i2c(), on_touch, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "touch unavailable: the buttons and the console's tap command still work");
    }
    t5_board_start_buttons(on_button, NULL);
    rd_app_activity(); /* the front light at its saved level */
    rd_wifi_init();
    rd_app_apply_wifi(); /* the networks added on the reader; config.json's join them once it is read */
    rd_net_prepare();
    ui_start();
    rd_net_start();
#if CONFIG_RD_TARGET_QEMU || CONFIG_RD_DEBUG_CONSOLE
    rd_console_start(); /* the emulator is driven through it; on the reader, config.json "console": true */
#endif
    /* An update is kept (rd_ota_confirm) only once the UI has drawn its first screen and the
     * card is mounted, or after a minute of running (ui_main.c): getting this far isn't enough. */
    const esp_timer_create_args_t t = {.callback = boot_settled, .name = "boot_ok"};
    esp_timer_handle_t settled;
    if (esp_timer_create(&t, &settled) != ESP_OK ||
        esp_timer_start_once(settled, BOOT_SETTLED_S * 1000000ULL) != ESP_OK) {
        s_boot_mark = 0;
    }
}
