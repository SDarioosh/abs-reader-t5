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
#include <sys/time.h>

#include "esp_log.h"
#include "rd_app.h"
#include "rd_board.h"
#include "rd_console.h"
#include "rd_epd.h"
#include "rd_net.h"
#include "rd_settings.h"
#include "rd_time.h"
#include "rd_touch.h"
#include "rd_wifi.h"
#include "ui.h"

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

void app_main(void)
{
    rd_settings_init();
    const t5_wake_t wake = t5_board_wake_reason();
    ESP_ERROR_CHECK(t5_board_init());
    if (wake == T5_WAKE_BUTTON) {
        ESP_LOGI(TAG, "woke from deep sleep (BOOT)");
    }
    clock_from_rtc();
    rd_app_init();
    ESP_ERROR_CHECK(rd_epd_init(t5_board_i2c()));
    if (rd_touch_init(t5_board_i2c(), on_touch, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "touch unavailable: the buttons and the console's tap command still work");
    }
    t5_board_start_buttons(on_button, NULL);
    rd_app_activity(); /* the front light at its saved level */
    rd_wifi_init();
    rd_net_start();
    ui_start();
    rd_console_start();
}
