#include "rd_board.h"

#include <inttypes.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rd_pins.h"
#include "rd_time.h"

static const char *TAG = "board";

#define I2C_HZ 400000
#define I2C_TIMEOUT_MS 50
/* Both buttons are polled: the side button sits on the PCA9535, whose INT line epdiy owns
 * (GPIO38), and BOOT costs nothing extra in the same loop (no I2C). Every poll is a wake from
 * light sleep and, for the side button, an I2C read, so this is the T5's main idle cost:
 * 100 ms is 10 wakes a second (it was 50 at 20 ms, then 20 at 50 ms). A quick human press
 * lasts 80-100 ms or more, so it still spans a poll (any down sample counts as a press); the
 * 1 s long press is timed to within 100 ms. */
#define BUTTON_POLL_MS 100
/* USB power (BQ25896 power good) is checked this often; while it is there the T5 stays out
 * of light sleep so the USB Serial/JTAG console keeps working. */
#define USB_CHECK_MS 1000
#define BUTTON_LONG_MS 1000
#define BUTTON_TASK_STACK 3072
/* Front light PWM. The XTAL clock keeps the frequency fixed while DFS changes the APB
 * clock. 1 kHz, 10 bits; the LED driver's EN pin takes it directly. */
#define BL_TIMER LEDC_TIMER_0
#define BL_CHANNEL LEDC_CHANNEL_0
#define BL_HZ 1000
#define BL_BITS LEDC_TIMER_10_BIT
#define BL_MAX ((1 << 10) - 1)

/* PCA9535 registers */
#define PCA_IN0 0x00
#define PCA_IN1 0x01
#define PCA_OUT0 0x02
#define PCA_CFG0 0x06
#define PCA_CFG1 0x07

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_pca, s_rtc, s_gauge, s_charger;
static t5_button_cb_t s_cb;
static void *s_cb_ctx;
static bool s_bl_ready;
/* ESP_PM_NO_LIGHT_SLEEP while the front light is lit (LEDC stops in light sleep) and while
 * USB power is in (the USB Serial/JTAG console dies in light sleep). */
static esp_pm_lock_handle_t s_light_lock, s_usb_lock;
static bool s_light_held, s_usb_held;
static portMUX_TYPE s_pm_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_bl_held; /* timer wake: the pin is still held low from the sleep */

static esp_err_t add_dev(uint8_t addr, i2c_master_dev_handle_t *out)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = I2C_HZ,
    };
    return i2c_master_bus_add_device(s_bus, &cfg, out);
}

static esp_err_t reg_read(i2c_master_dev_handle_t d, uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(d, &reg, 1, buf, len, I2C_TIMEOUT_MS);
}

static esp_err_t reg_write8(i2c_master_dev_handle_t d, uint8_t reg, uint8_t val)
{
    const uint8_t b[2] = {reg, val};
    return i2c_master_transmit(d, b, sizeof(b), I2C_TIMEOUT_MS);
}

/* ---- power management ---- */

static void pm_hold(esp_pm_lock_handle_t lock, bool *held, bool want)
{
    if (!lock) {
        return;
    }
    taskENTER_CRITICAL(&s_pm_mux);
    if (*held != want) {
        *held = want;
        if (want) {
            esp_pm_lock_acquire(lock);
        } else {
            esp_pm_lock_release(lock);
        }
    }
    taskEXIT_CRITICAL(&s_pm_mux);
}

/* DFS 240/40 MHz as CONFIG_PM_DFS_INIT_AUTO set it, now with automatic light sleep. 40 MHz is
 * safe: the LEDC and I2C run off the XTAL, an e-paper refresh holds CPU_FREQ_MAX (rd_epd.c,
 * which also keeps light sleep out of the refresh), and Wi-Fi and the SPI master hold their own
 * locks while they work (rd_wifi.c also holds the CPU up during server work). */
static esp_err_t light_sleep_config(bool on)
{
    const esp_pm_config_t pm = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = 40,
        .light_sleep_enable = on,
    };
    return esp_pm_configure(&pm);
}

static bool usb_power(bool *vbus)
{
    uint8_t st = 0; /* BQ25896 REG0B: PG_STAT is bit 2 */
    if (reg_read(s_charger, 0x0B, &st, 1) != ESP_OK) {
        return false;
    }
    *vbus = (st & 0x04) != 0;
    return true;
}

static void usb_power_update(void)
{
    bool vbus = false;
    if (usb_power(&vbus) && vbus != s_usb_held) {
        pm_hold(s_usb_lock, &s_usb_held, vbus);
        ESP_LOGI(TAG, "USB power %s: light sleep %s", vbus ? "in" : "out",
                 vbus ? "off (console stays up)" : "on");
    }
}

static void power_init(void)
{
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "light", &s_light_lock) != ESP_OK ||
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "usb", &s_usb_lock) != ESP_OK) {
        ESP_LOGW(TAG, "PM locks unavailable: no light sleep");
        return;
    }
    /* Without the power-good read the console's state is unknown: keep it up. */
    bool vbus = true;
    usb_power(&vbus);
    pm_hold(s_usb_lock, &s_usb_held, vbus);
    const esp_err_t err = light_sleep_config(true);
    ESP_LOGI(TAG, "automatic light sleep %s; USB power %s",
             err == ESP_OK ? "on" : esp_err_to_name(err),
             vbus ? "in (no light sleep while it is)" : "out");
}

/* Before deep sleep: automatic light sleep leaves its timer wake-up armed (with the last
 * light sleep's few ms) and the touch INT's GPIO wake-up on; either would end deep sleep at
 * once. A timed deep-sleep wake must be armed after this. */
static void light_sleep_off(void)
{
    light_sleep_config(false); /* also disables the timer wake-up source */
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
}

void t5_board_print_power(void)
{
    esp_pm_config_t pm = {0};
    esp_pm_get_configuration(&pm);
    printf("power: CPU %d-%d MHz, automatic light sleep %s; kept awake by front light %s, USB %s\n",
           pm.min_freq_mhz, pm.max_freq_mhz, pm.light_sleep_enable ? "on" : "off",
           s_light_held ? "yes" : "no", s_usb_held ? "yes" : "no");
    esp_pm_dump_locks(stdout);
}

/* Front light off until the app sets its level (the LED driver costs tens of mA). */
static void backlight_init(void)
{
    const ledc_timer_config_t bt = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = BL_BITS,
        .timer_num = BL_TIMER,
        .freq_hz = BL_HZ,
        .clk_cfg = LEDC_USE_XTAL_CLK,
    };
    const ledc_channel_config_t bc = {
        .gpio_num = T5_BACKLIGHT,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_CHANNEL,
        .timer_sel = BL_TIMER,
        .duty = 0,
    };
    if (ledc_timer_config(&bt) == ESP_OK && ledc_channel_config(&bc) == ESP_OK) {
        s_bl_ready = true;
    } else {
        ESP_LOGW(TAG, "front light PWM unavailable: kept off");
        gpio_config_t bl = {.pin_bit_mask = 1ULL << T5_BACKLIGHT, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&bl);
        gpio_set_level(T5_BACKLIGHT, 0);
    }
}

/* t5_board_restart_awake() leaves this for the next boot (survives a software reset). */
#define RESTART_AWAKE_MAGIC 0x57414b45u /* "WAKE" */
static RTC_NOINIT_ATTR uint32_t s_restart_awake;
static t5_wake_t s_wake;
static bool s_wake_known;

t5_wake_t t5_board_wake_reason(void)
{
    if (!s_wake_known) {
        s_wake_known = true;
        const esp_sleep_wakeup_cause_t c = esp_sleep_get_wakeup_cause();
        if (c == ESP_SLEEP_WAKEUP_TIMER) {
            s_wake = T5_WAKE_TIMER;
        } else if (c == ESP_SLEEP_WAKEUP_EXT0) {
            s_wake = T5_WAKE_BUTTON;
        } else if (esp_reset_reason() == ESP_RST_SW && s_restart_awake == RESTART_AWAKE_MAGIC) {
            s_wake = T5_WAKE_BUTTON;
        } else {
            s_wake = T5_WAKE_RESET;
        }
        s_restart_awake = 0;
    }
    return s_wake;
}

static void gauge_heal(void);
static bool gauge_provision(bool verbose);
static void quiet_chips(void);

esp_err_t t5_board_init(void)
{
    const bool timer_wake = t5_board_wake_reason() == T5_WAKE_TIMER;
    /* After a wake from deep sleep the BOOT pad is still an RTC pin: back to the digital
     * GPIO matrix (EXT0 is set up again before the next sleep). */
    rtc_gpio_deinit(T5_BOOT_BTN);
    gpio_config_t boot = {
        .pin_bit_mask = 1ULL << T5_BOOT_BTN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&boot);

    /* The SD card and the LoRa radio share one SPI bus: both chip selects high (deselected)
     * before anything starts the bus, as LilyGO's sd_card example does. The radio's rail is
     * switched off below; its CS is still held high so it can never drive MISO. */
    gpio_hold_dis(T5_SD_CS); /* held high through deep sleep (park_pins_for_sleep) */
    const gpio_config_t cs = {
        .pin_bit_mask = (1ULL << T5_LORA_CS) | (1ULL << T5_SD_CS),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_set_level(T5_LORA_CS, 1);
    gpio_set_level(T5_SD_CS, 1);
    gpio_config(&cs);
    gpio_set_level(T5_LORA_CS, 1);
    gpio_set_level(T5_SD_CS, 1);

    if (timer_wake) {
        /* A sync wake: the backlight pin stays held low as t5_board_deep_sleep() left it
         * (releasing it would let EN float, and the LEDs flash on). No PWM. */
        s_bl_held = true;
    } else {
        gpio_hold_dis(T5_BACKLIGHT);
        gpio_deep_sleep_hold_dis();
        backlight_init();
    }

    const i2c_master_bus_config_t bus = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = T5_I2C_SDA,
        .scl_io_num = T5_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = s_bus ? ESP_OK : i2c_new_master_bus(&bus, &s_bus);
    if (err != ESP_OK) {
        s_bus = NULL;
        ESP_LOGE(TAG, "I2C bus: %s", esp_err_to_name(err));
        return err;
    }
    const struct {
        uint8_t addr;
        i2c_master_dev_handle_t *h;
    } devs[] = {
        {T5_ADDR_PCA9535, &s_pca},
        {T5_ADDR_RTC, &s_rtc},
        {T5_ADDR_GAUGE, &s_gauge},
        {T5_ADDR_CHARGER, &s_charger},
    };
    for (size_t i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
        if (*devs[i].h) {
            continue; /* added by an earlier call */
        }
        err = add_dev(devs[i].addr, devs[i].h);
        if (err != ESP_OK) {
            return err;
        }
    }

    /* LoRa/GPS rail off: output register first, then make the pin an output. The PCA9535 is
     * the first chip asked anything: a bus glitch at power-on gets three tries, 200 ms apart,
     * before the boot gives up (app_main then shows an error and sleeps, no reboot loop). */
    for (int attempt = 1; attempt <= T5_BOARD_INIT_TRIES; attempt++) {
        uint8_t v = 0;
        if (reg_read(s_pca, PCA_OUT0, &v, 1) == ESP_OK) {
            reg_write8(s_pca, PCA_OUT0, (uint8_t)(v & ~T5_PCA_P0_LORA_EN));
        }
        if (reg_read(s_pca, PCA_CFG0, &v, 1) == ESP_OK) {
            err = reg_write8(s_pca, PCA_CFG0, (uint8_t)(v & ~T5_PCA_P0_LORA_EN));
        } else {
            err = ESP_ERR_NOT_FOUND;
        }
        if (err == ESP_OK) {
            break;
        }
        ESP_LOGE(TAG, "PCA9535 not answering (try %d of %d): %s", attempt, T5_BOARD_INIT_TRIES,
                 esp_err_to_name(err));
        if (attempt < T5_BOARD_INIT_TRIES) {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
    if (err != ESP_OK) {
        return err;
    }
    t5_board_log_i2c();
    quiet_chips();
    gauge_provision(false);
    gauge_heal();
    power_init();
    return ESP_OK;
}

i2c_master_bus_handle_t t5_board_i2c(void)
{
    return s_bus;
}

void t5_board_log_i2c(void)
{
    static const struct {
        uint8_t addr;
        const char *name;
    } chips[] = {
        {T5_ADDR_PCA9535, "PCA9535"}, {T5_ADDR_RTC, "PCF8563"},   {T5_ADDR_GAUGE, "BQ27220"},
        {T5_ADDR_TOUCH, "GT911"},     {T5_ADDR_TOUCH_ALT, "GT911 (alt)"},
        {T5_ADDR_TPS, "TPS65185"},    {T5_ADDR_CHARGER, "BQ25896"},
    };
    for (size_t i = 0; i < sizeof(chips) / sizeof(chips[0]); i++) {
        const esp_err_t err = i2c_master_probe(s_bus, chips[i].addr, I2C_TIMEOUT_MS);
        ESP_LOGI(TAG, "i2c 0x%02x %-11s %s", chips[i].addr, chips[i].name,
                 err == ESP_OK ? "ok" : "absent");
    }
    uint8_t in[2] = {0}, cfg1 = 0;
    reg_read(s_pca, PCA_IN0, in, 2);
    reg_read(s_pca, PCA_CFG1, &cfg1, 1);
    ESP_LOGI(TAG, "PCA9535 in0 0x%02x in1 0x%02x cfg1 0x%02x; BOOT %s, side %s", in[0], in[1], cfg1,
             t5_button_is_down(T5_BUTTON_BOOT) ? "down" : "up",
             t5_button_is_down(T5_BUTTON_SIDE) ? "down" : "up");
}

/* ---- battery ---- */

static esp_err_t gauge_read16(uint8_t cmd, uint16_t *out)
{
    uint8_t b[2];
    const esp_err_t err = reg_read(s_gauge, cmd, b, 2);
    if (err == ESP_OK) {
        *out = (uint16_t)(b[0] | (b[1] << 8));
    }
    return err;
}

esp_err_t t5_battery_read(t5_battery_t *out)
{
    *out = (t5_battery_t){.percent = -1};
    uint16_t mv = 0, ma = 0, soc = 0;
    esp_err_t err = gauge_read16(0x08, &mv); /* Voltage */
    if (err == ESP_OK) {
        gauge_read16(0x0C, &ma);  /* Current, signed */
        gauge_read16(0x2C, &soc); /* StateOfCharge */
        out->millivolts = mv;
        out->milliamps = (int16_t)ma;
        out->present = mv > 2500 && mv < 4600;
        out->percent = out->present && soc <= 100 ? soc : -1;
    }
    uint8_t st = 0; /* BQ25896 REG0B: VBUS_STAT[7:5], CHRG_STAT[4:3], PG_STAT[2] */
    const esp_err_t cerr = reg_read(s_charger, 0x0B, &st, 1);
    if (cerr == ESP_OK) {
        const int chrg = (st >> 3) & 3;
        out->charging = chrg == 1 || chrg == 2;
        out->vbus = (st & 0x04) != 0;
    }
    return err == ESP_OK ? cerr : err;
}

/* Read-only diagnostics for "not charging": the BQ25896 registers decoded, the BQ27220 capacity. */
void t5_charger_dump(void)
{
    uint8_t r[0x15] = {0};
    if (reg_read(s_charger, 0x00, r, sizeof(r)) != ESP_OK) {
        printf("BQ25896: read failed\n");
        return;
    }
    printf("BQ25896 regs:");
    for (size_t i = 0; i < sizeof(r); i++) {
        printf(" %02x=%02x", (unsigned)i, r[i]);
    }
    static const char *const vbus[] = {"none", "USB SDP", "USB CDP", "USB DCP",
                                       "adjustable", "unknown adapter", "non-standard", "OTG"};
    static const char *const chrg[] = {"not charging", "pre-charge", "fast charge", "done"};
    static const char *const cfault[] = {"ok", "input fault", "thermal shutdown", "TIMER EXPIRED"};
    /* REG0C latches faults: the first read returns the latched value, the second the live one. */
    uint8_t st = 0, flt = 0;
    reg_read(s_charger, 0x0C, &flt, 1);
    reg_read(s_charger, 0x0C, &flt, 1);
    reg_read(s_charger, 0x0B, &st, 1);
    printf("\n  status: VBUS %s, %s, power %s, VSYS %s\n", vbus[(st >> 5) & 7], chrg[(st >> 3) & 3],
           (st & 4) ? "good" : "NOT good", (st & 1) ? "in regulation (battery low or disabled)" : "ok");
    printf("  CHG_CONFIG (REG03 b4) %s, OTG b5 %s, HIZ (REG00 b7) %s\n", (r[3] & 0x10) ? "on" : "OFF",
           (r[3] & 0x20) ? "on" : "off", (r[0] & 0x80) ? "ON (input off)" : "off");
    printf("  input limit %d mA (ILIM pin %s)\n", 100 + (r[0] & 0x3f) * 50,
           (r[0] & 0x40) ? "used" : "ignored");
    printf("  fast charge %d mA, precharge %d mA, term %d mA\n", (r[4] & 0x7f) * 64,
           ((r[5] >> 4) & 15) * 64 + 64, (r[5] & 15) * 64 + 64);
    printf("  charge target %d mV, recharge %d mV, charge timer %s\n",
           3840 + ((r[6] >> 2) & 0x3f) * 16, (r[6] & 1) ? 200 : 100, (r[7] & 0x08) ? "on" : "off");
    printf("  fault: watchdog %d, boost %d, charge %s, battery %s, NTC %d (REG0C 0x%02x)\n",
           (flt >> 7) & 1, (flt >> 6) & 1, cfault[(flt >> 4) & 3], (flt & 8) ? "OVERVOLTAGE" : "ok",
           flt & 7, flt);
    printf("  ADC: battery %d mV, system %d mV, VBUS %d mV, charge current %d mA\n",
           2304 + (r[0x0e] & 0x7f) * 20, 2304 + (r[0x0f] & 0x7f) * 20, 2600 + (r[0x11] & 0x7f) * 100,
           (r[0x12] & 0x7f) * 50);
    uint16_t temp = 0, flags = 0, rem = 0, full = 0, design = 0;
    gauge_read16(0x06, &temp);
    gauge_read16(0x0A, &flags);
    gauge_read16(0x10, &rem);
    gauge_read16(0x12, &full);
    gauge_read16(0x3C, &design);
    printf("BQ27220: temp %d.%d C, status 0x%04x, remaining %u mAh, full %u mAh, design %u mAh\n",
           (temp - 2731) / 10, abs((int)temp - 2731) % 10, flags, rem, full, design);
}

/* BQ27220 control sub-command (little-endian write to 0x00), as TI documents them. */
static esp_err_t gauge_ctl(uint16_t sub)
{
    const uint8_t b[3] = {0x00, (uint8_t)(sub & 0xff), (uint8_t)(sub >> 8)};
    return i2c_master_transmit(s_gauge, b, sizeof(b), I2C_TIMEOUT_MS);
}

/* Control sub-command whose answer comes back in the MAC data area (0x40). */
static esp_err_t gauge_mac16(uint16_t sub, uint16_t *out)
{
    esp_err_t err = gauge_ctl(sub);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (err == ESP_OK) {
        err = gauge_read16(0x40, out);
    }
    return err;
}

/* Security level: 1 full access, 2 unsealed, 3 sealed (OperationStatus SEC bits 2:1). */
static int gauge_sec(void)
{
    uint16_t op = 0;
    return gauge_read16(0x3A, &op) == ESP_OK ? (op >> 1) & 3 : -1;
}

static void gauge_print_state(const char *label)
{
    uint16_t op = 0, bs = 0, gs = 0, rem = 0, full = 0, soc = 0, mv = 0;
    gauge_read16(0x3A, &op);
    gauge_read16(0x0A, &bs);
    gauge_mac16(0x0056, &gs);
    gauge_read16(0x10, &rem);
    gauge_read16(0x12, &full);
    gauge_read16(0x2C, &soc);
    gauge_read16(0x08, &mv);
    printf("gauge %s: op 0x%04x (sec %d), batt 0x%04x, gauging 0x%04x, %u mV, remaining %u / full %u mAh, %u%%\n",
           label, op, (op >> 1) & 3, bs, gs, mv, rem, full, soc);
}

/* Ask the gauge for an open-circuit-voltage reading and wait (up to 3 s) for it to re-derive the
 * charge level. The battery must be resting (~0 mA). Seals the chip again if it was sealed. */
static void gauge_ocv(bool verbose)
{
    const int sec = gauge_sec();
    if (sec == 3) {
        gauge_ctl(0x0414); /* unseal keys, from TI's BQ27220 technical reference */
        vTaskDelay(pdMS_TO_TICKS(20));
        gauge_ctl(0x3672);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    const esp_err_t err = gauge_ctl(0x000C); /* OCV_CMD */
    uint16_t before = 0, after = 0;
    gauge_read16(0x10, &before);
    for (int i = 0; i < 30 && err == ESP_OK; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        gauge_read16(0x10, &after);
        if (after != before) {
            break;
        }
    }
    if (sec == 3) {
        gauge_ctl(0x0030); /* SEALED */
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (verbose) {
        printf("gauge: OCV_CMD %s, remaining %u -> %u mAh (security %d, now %d)\n", esp_err_to_name(err),
               before, after, sec, gauge_sec());
    }
}

/* BQ27220 data memory (TRM SLUUBD4A ch. 3): select an address through 0x3E, read the value
 * (big-endian) from 0x40. Needs the chip unsealed. */
static esp_err_t gauge_dm_read(uint16_t addr, uint8_t *buf, size_t len)
{
    const uint8_t sel[3] = {0x3E, (uint8_t)(addr & 0xff), (uint8_t)(addr >> 8)};
    esp_err_t err = i2c_master_transmit(s_gauge, sel, sizeof(sel), I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(15));
    return reg_read(s_gauge, 0x40, buf, len);
}

/* Print `n` data memory bytes from `addr` (console `gauge dm <addr> [n]`). */
void t5_gauge_dm_dump(uint16_t addr, int n)
{
    const int sec = gauge_sec();
    if (sec == 3) {
        gauge_ctl(0x0414);
        vTaskDelay(pdMS_TO_TICKS(20));
        gauge_ctl(0x3672);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    uint8_t b[16] = {0};
    n = n < 1 ? 1 : n > (int)sizeof(b) ? (int)sizeof(b) : n;
    const esp_err_t err = gauge_dm_read(addr, b, (size_t)n);
    printf("gauge dm 0x%04x (%s, security %d):", addr, esp_err_to_name(err), sec);
    for (int i = 0; i < n; i++) {
        printf(" %02x", b[i]);
    }
    printf("\n");
    if (sec == 3) {
        gauge_ctl(0x0030);
    }
}

/* Settings the BQ27220 needs to learn on this board. Found on the owner's T5: Taper Current
 * 100 mA, but the BQ25896 ends the charge below 256 mA (REG05 ITERM), so the gauge never saw a
 * charge termination, never set the full-charge flag and stayed at 49% on a full cell; and
 * 3000 mAh design/full capacity for the 1500 mAh pack LilyGo ships. The gauge ends a charge
 * when AverageCurrent stays under Taper Current for two 40 s windows while charging, so the
 * value has to sit well above the charger's termination current. Addresses and the write
 * procedure: TI SLUUBD4A ch. 3 and LilyGo's BQ27220 driver. */
static const struct {
    uint16_t addr;
    uint16_t value;
    const char *name;
} s_gauge_dm[] = {
    {0x9201, 400, "Taper Current mA"},
    {0x929D, 1500, "Full Charge Capacity mAh"},
    {0x929F, 1500, "Design Capacity mAh"},
};

static bool gauge_dm_matches(void)
{
    for (size_t i = 0; i < sizeof(s_gauge_dm) / sizeof(s_gauge_dm[0]); i++) {
        uint8_t b[2] = {0};
        if (gauge_dm_read(s_gauge_dm[i].addr, b, 2) != ESP_OK ||
            (uint16_t)((b[0] << 8) | b[1]) != s_gauge_dm[i].value) {
            return false;
        }
    }
    return true;
}

static bool gauge_cfgupdate(bool want)
{
    for (int i = 0; i < 100; i++) {
        uint16_t op = 0;
        if (gauge_read16(0x3A, &op) == ESP_OK && (((op & 0x0400) != 0) == want)) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

/* Write the settings above if the gauge holds other values. Returns true when it wrote them. */
/* Failed settings writes since the last power-on (RTC memory survives deep sleep, not a power
 * cut): a gauge that won't take them costs ~2 s per try, so after GAUGE_TRIES_MAX the wakes
 * stop trying until the battery is next connected. */
#define GAUGE_TRIES_MAGIC 0x47410000u /* "GA" + count */
#define GAUGE_TRIES_MAX 3
static RTC_NOINIT_ATTR uint32_t s_gauge_tries;

static bool gauge_provision(bool verbose)
{
    if ((s_gauge_tries & 0xFFFF0000u) != GAUGE_TRIES_MAGIC || esp_reset_reason() == ESP_RST_POWERON) {
        s_gauge_tries = GAUGE_TRIES_MAGIC;
    }
    if (!verbose && (s_gauge_tries & 0xFFFFu) >= GAUGE_TRIES_MAX) {
        return false; /* gave up for now (logged when it did) */
    }
    const int sec = gauge_sec();
    if (sec < 0) {
        return false;
    }
    if (sec == 3) {
        gauge_ctl(0x0414);
        vTaskDelay(pdMS_TO_TICKS(20));
        gauge_ctl(0x3672);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    bool wrote = false;
    if (gauge_sec() == 3) {
        ESP_LOGW(TAG, "gauge: could not unseal, settings left as they are");
    } else if (!gauge_dm_matches()) {
        const uint8_t enter[4] = {0x3E, 0x90, 0x00, 0x00};
        bool ok = i2c_master_transmit(s_gauge, enter, 3, I2C_TIMEOUT_MS) == ESP_OK && gauge_cfgupdate(true);
        for (size_t i = 0; ok && i < sizeof(s_gauge_dm) / sizeof(s_gauge_dm[0]); i++) {
            uint8_t w[5] = {0x3E, (uint8_t)(s_gauge_dm[i].addr & 0xff), (uint8_t)(s_gauge_dm[i].addr >> 8),
                            (uint8_t)(s_gauge_dm[i].value >> 8), (uint8_t)(s_gauge_dm[i].value & 0xff)};
            ok = i2c_master_transmit(s_gauge, w, sizeof(w), I2C_TIMEOUT_MS) == ESP_OK;
            vTaskDelay(pdMS_TO_TICKS(2));
            const uint8_t sum = (uint8_t)(0xFF - (uint8_t)(w[1] + w[2] + w[3] + w[4]));
            const uint8_t cs[3] = {0x60, sum, 2 + 2 + 1 + 1}; /* checksum, then length */
            ok = ok && i2c_master_transmit(s_gauge, cs, sizeof(cs), I2C_TIMEOUT_MS) == ESP_OK;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        /* Leave config update and re-initialise: the gauge re-derives its level from the voltage. */
        gauge_ctl(0x0091);
        vTaskDelay(pdMS_TO_TICKS(2000));
        ok = gauge_cfgupdate(false) && ok;
        wrote = ok && gauge_dm_matches();
        if (verbose || !wrote) {
            printf("gauge: settings %s\n", wrote ? "written and read back" : "WRITE FAILED");
        }
        ESP_LOGW(TAG, "gauge: learning settings %s", wrote ? "written" : "write failed");
        s_gauge_tries = wrote ? GAUGE_TRIES_MAGIC : s_gauge_tries + 1;
        if ((s_gauge_tries & 0xFFFFu) >= GAUGE_TRIES_MAX) {
            ESP_LOGW(TAG, "gauge: %d failed writes, not trying again until the next power-on", GAUGE_TRIES_MAX);
        }
    }
    if (sec == 3) {
        gauge_ctl(0x0030);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return wrote;
}

/* console `gauge [ocv]`: print the gauge state; `ocv` re-derives the charge level from the
 * resting cell voltage (fixes a gauge that never saw the cell full). */
void t5_gauge_cmd(bool ocv)
{
    gauge_print_state("now");
    if (ocv) {
        gauge_ocv(true);
        gauge_print_state("after OCV");
    }
}

/* The BQ27220 has been seen at 49% on a cell the charger had finished at 4.14 V: it never
 * detected the full charge. At boot, if the charger says "done", the cell rests (< 10 mA) at
 * >= 4.1 V and the gauge disagrees by a lot, let it re-derive the level from the voltage. */
static void gauge_heal(void)
{
    uint8_t st = 0;
    uint16_t mv = 0, ma = 0, soc = 0;
    if (reg_read(s_charger, 0x0B, &st, 1) != ESP_OK || ((st >> 3) & 3) != 3 ||
        gauge_read16(0x08, &mv) != ESP_OK || gauge_read16(0x0C, &ma) != ESP_OK ||
        gauge_read16(0x2C, &soc) != ESP_OK) {
        return;
    }
    const int cur = (int16_t)ma;
    if (mv >= 4100 && cur > -10 && cur < 10 && soc < 85) {
        ESP_LOGW(TAG, "gauge says %u%% at %u mV with the charger done: re-reading from the voltage", soc, mv);
        gauge_ocv(false);
        gauge_read16(0x2C, &soc);
        ESP_LOGI(TAG, "gauge now %u%%", soc);
    }
}

/* ---- chips that keep their settings across our resets ---- */

/* The PCF8563 (on its own backup cell) and the BQ25896 (on the battery) keep their registers
 * through a reflash, so settings another firmware left on stay on. Each of these costs current
 * in deep sleep:
 * - PCF8563 alarm or timer interrupt: its INT line has a 10K pull-up (schematic, RTC_INT), so
 *   a raised flag sinks 0.33 mA until cleared. This firmware uses neither.
 * - BQ25896 continuous ADC (REG02 CONV_RATE, LilyGo's factory firmware turns it on) keeps the
 *   charger's REGN supply up; OTG (REG03 OTG_CONFIG) with the OTG pin tied high (it is, to
 *   VSYS) runs the 5 V boost on battery, about 5 mA (datasheet I_BOOST). Both are off by
 *   default; clear them only if set (a write starts the charger's I2C watchdog, and when that
 *   runs out the chip goes back to these same defaults). */
static void quiet_chips(void)
{
    uint8_t v = 0;
    if (reg_read(s_rtc, 0x01, &v, 1) == ESP_OK && (v & 0x1F) != 0) { /* TI_TP AF TF AIE TIE */
        reg_write8(s_rtc, 0x01, 0x00);
        ESP_LOGW(TAG, "RTC: alarm/timer interrupt was set (0x%02x): cleared", v);
    }
    if (reg_read(s_charger, 0x02, &v, 1) == ESP_OK && (v & 0x40)) {
        reg_write8(s_charger, 0x02, (uint8_t)(v & ~0xC0)); /* CONV_RATE off, no conversion */
        ESP_LOGW(TAG, "charger: continuous ADC was on: off");
    }
    if (reg_read(s_charger, 0x03, &v, 1) == ESP_OK && (v & 0x20)) {
        reg_write8(s_charger, 0x03, (uint8_t)(v & ~0x20));
        ESP_LOGW(TAG, "charger: OTG boost was enabled: off");
    }
}

/* ---- RTC (PCF8563) ---- */

static int bcd(uint8_t v)
{
    return (v >> 4) * 10 + (v & 0x0f);
}

static uint8_t to_bcd(int v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

esp_err_t t5_rtc_get(int64_t *epoch, bool *valid)
{
    uint8_t r[7]; /* 0x02 seconds .. 0x08 years */
    const esp_err_t err = reg_read(s_rtc, 0x02, r, sizeof(r));
    if (err != ESP_OK) {
        return err;
    }
    const rd_time_fields_t f = {
        .second = bcd(r[0] & 0x7f),
        .minute = bcd(r[1] & 0x7f),
        .hour = bcd(r[2] & 0x3f),
        .day = bcd(r[3] & 0x3f),
        .month = bcd(r[5] & 0x1f),
        /* The century bit flips when years roll 99 -> 00; we write it as 0 for 20xx. */
        .year = 2000 + bcd(r[6]) + ((r[5] & 0x80) ? 100 : 0),
    };
    const bool ok = rd_time_from_fields(&f, epoch);
    *valid = ok && !(r[0] & 0x80) && rd_time_is_plausible(*epoch);
    if (!ok) {
        *epoch = 0;
    }
    return ESP_OK;
}

esp_err_t t5_rtc_set(int64_t epoch)
{
    rd_time_fields_t f;
    rd_time_to_fields(epoch, &f);
    if (f.year < 2000 || f.year > 2099) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Weekday: 1970-01-01 was a Thursday (4). Not used by us, kept correct anyway. */
    const int wday = (int)(((epoch / 86400) % 7 + 4) % 7);
    const uint8_t b[8] = {
        0x02, to_bcd(f.second), to_bcd(f.minute), to_bcd(f.hour), to_bcd(f.day),
        (uint8_t)wday, to_bcd(f.month), to_bcd(f.year - 2000), /* writing seconds clears VL */
    };
    return i2c_master_transmit(s_rtc, b, sizeof(b), I2C_TIMEOUT_MS);
}

/* ---- button inputs ---- */

static bool side_down(void)
{
    uint8_t v = 0xff;
    if (reg_read(s_pca, PCA_IN1, &v, 1) != ESP_OK) {
        return false;
    }
    return (v & T5_PCA_P1_BUTTON) == 0;
}

bool t5_button_is_down(t5_button_t button)
{
    return button == T5_BUTTON_BOOT ? gpio_get_level(T5_BOOT_BTN) == 0 : side_down();
}

/* ---- front light ---- */

void t5_backlight_set(int percent)
{
    if (!s_bl_ready) {
        return;
    }
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    if (percent > 0) {
        pm_hold(s_light_lock, &s_light_held, true); /* the PWM stops in light sleep */
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL, (uint32_t)(BL_MAX * percent / 100));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL);
    if (percent == 0) {
        pm_hold(s_light_lock, &s_light_held, false); /* duty 0: the pin stays low */
    }
}

/* ---- deep sleep ---- */

static void wait_boot_released(int max_ms)
{
    for (int ms = 0; gpio_get_level(T5_BOOT_BTN) == 0 && (max_ms < 0 || ms < max_ms);
         ms += BUTTON_POLL_MS) {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
    }
    vTaskDelay(pdMS_TO_TICKS(50)); /* debounce the release */
}

/* BOOT still down when the reader goes to sleep (held, or pressed by something in a bag): an
 * EXT0 wake on a low level would wake it at once, and waiting for the release would keep it
 * awake. So after BOOT_STUCK_WAIT_MS it sleeps on a timer instead and looks again each wake. */
#define BOOT_STUCK_WAIT_MS 10000
#define BOOT_STUCK_RECHECK_US (60ULL * 1000000ULL)
#define BOOT_STUCK_MAGIC 0x53545543u /* "STUC" */
static RTC_NOINIT_ATTR uint32_t s_boot_stuck;

static void __attribute__((noreturn)) sleep_until_released(void)
{
    s_boot_stuck = BOOT_STUCK_MAGIC;
    ESP_LOGW(TAG, "BOOT is still down: sleeping, looking again in %llu s",
             (unsigned long long)(BOOT_STUCK_RECHECK_US / 1000000ULL));
    esp_sleep_enable_timer_wakeup(BOOT_STUCK_RECHECK_US);
    esp_deep_sleep_start();
}

void t5_board_sleep_if_button_stuck(void)
{
    const bool ours = s_boot_stuck == BOOT_STUCK_MAGIC;
    s_boot_stuck = 0;
    if (!ours || esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER) {
        return;
    }
    /* Nothing else has started: the backlight pin is still held low from the last sleep. */
    rtc_gpio_deinit(T5_BOOT_BTN);
    const gpio_config_t boot = {
        .pin_bit_mask = 1ULL << T5_BOOT_BTN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&boot);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (gpio_get_level(T5_BOOT_BTN) == 0) {
        sleep_until_released();
    }
    /* released: asleep as usual, until BOOT is pressed */
    ESP_LOGI(TAG, "BOOT released: back to sleep until it is pressed");
    rtc_gpio_pullup_en(T5_BOOT_BTN);
    rtc_gpio_pulldown_dis(T5_BOOT_BTN);
    esp_sleep_enable_ext0_wakeup(T5_BOOT_BTN, 0);
    esp_deep_sleep_start();
}

/* Pin states for deep sleep, as LilyGo's factory firmware sleeps (their bench: 0.87 mA).
 * RTC pads (GPIO 0-21) keep a level only with gpio_hold_en; digital pads (22-48) keep their
 * current state under gpio_deep_sleep_hold_en(), set by the caller.
 * - GT911 INT (3) and RST (9) low: without this both float, and the touch chip can sit in
 *   normal mode (8 mA typical) all night. rd_touch_init()'s reset frees them.
 * - SD card CS (12) high: a floating CS can select the card on noise.
 * - LoRa CS (46) and UART0 TX (43, wired to the GPS RX) as inputs: driven high they feed the
 *   switched-off LoRa/GPS rail through the modules' input diodes. t5_board_init() and the
 *   wake-up reset set them up again. */
static void park_pins_for_sleep(void)
{
    const gpio_config_t low = {
        .pin_bit_mask = (1ULL << T5_TOUCH_INT) | (1ULL << T5_TOUCH_RST),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_hold_dis(T5_TOUCH_INT);
    gpio_hold_dis(T5_TOUCH_RST);
    gpio_set_level(T5_TOUCH_INT, 0);
    gpio_set_level(T5_TOUCH_RST, 0);
    gpio_config(&low);
    gpio_set_level(T5_TOUCH_INT, 0);
    gpio_set_level(T5_TOUCH_RST, 0);
    gpio_hold_en(T5_TOUCH_INT);
    gpio_hold_en(T5_TOUCH_RST);

    gpio_set_level(T5_SD_CS, 1);
    gpio_hold_en(T5_SD_CS);

    const gpio_config_t hiz = {
        .pin_bit_mask = (1ULL << T5_LORA_CS) | (1ULL << T5_UART0_TX),
        .mode = GPIO_MODE_INPUT,
    };
    gpio_config(&hiz);
}

/* The PCA9535 pulls its INT line (10K pull-up, GPIO38) low after any input change until a
 * port is read; the TPS65185 raises one some time after the panel's power-off (epdiy's own
 * deinit waits for it). Read both ports last, so the sleep starts with INT released. */
static void pca_int_clear(void)
{
    uint8_t in[2];
    reg_read(s_pca, PCA_IN0, in, 2);
}

void t5_board_deep_sleep(uint64_t timer_us)
{
    light_sleep_off();
    park_pins_for_sleep();
    /* Light off, and the pin held low through sleep: a floating EN would light the LEDs.
     * In a timer wake it is still held from the last sleep; holding it again is a no-op. */
    if (!s_bl_held) {
        if (s_bl_ready) {
            ledc_stop(LEDC_LOW_SPEED_MODE, BL_CHANNEL, 0);
        }
        const gpio_config_t bl = {.pin_bit_mask = 1ULL << T5_BACKLIGHT, .mode = GPIO_MODE_OUTPUT};
        gpio_set_level(T5_BACKLIGHT, 0);
        gpio_config(&bl); /* back from the LEDC signal to a plain GPIO */
        gpio_set_level(T5_BACKLIGHT, 0);
    }
    gpio_hold_en(T5_BACKLIGHT);
    gpio_deep_sleep_hold_en();

    /* The hold that sent us here: sleeping with BOOT down would wake at once. */
    wait_boot_released(BOOT_STUCK_WAIT_MS);
    if (gpio_get_level(T5_BOOT_BTN) == 0) {
        sleep_until_released();
    }

    pca_int_clear();
    rtc_gpio_pullup_en(T5_BOOT_BTN);
    rtc_gpio_pulldown_dis(T5_BOOT_BTN);
    esp_sleep_enable_ext0_wakeup(T5_BOOT_BTN, 0);
    if (timer_us > 0) {
        esp_sleep_enable_timer_wakeup(timer_us);
        ESP_LOGI(TAG, "deep sleep: press BOOT to wake; sync wake in %" PRIu64 " s",
                 timer_us / 1000000);
    } else {
        ESP_LOGI(TAG, "deep sleep: press BOOT to wake");
    }
    esp_deep_sleep_start();
}

bool t5_board_woke_from_sleep(void)
{
    return t5_board_wake_reason() != T5_WAKE_RESET;
}

void t5_board_side_button_input(void)
{
    uint8_t cfg = 0;
    if (reg_read(s_pca, PCA_CFG1, &cfg, 1) == ESP_OK) {
        reg_write8(s_pca, PCA_CFG1, (uint8_t)(cfg | T5_PCA_P1_BUTTON));
    }
}

void t5_board_restart_awake(void)
{
    /* BOOT is a strapping pin: don't reset while it's down. */
    wait_boot_released(5000);
    s_restart_awake = RESTART_AWAKE_MAGIC;
    ESP_LOGI(TAG, "BOOT pressed during a sync wake: restarting into the UI");
    esp_restart();
}

/* ---- buttons ---- */

static void button_task(void *arg)
{
    (void)arg;
    struct {
        bool down, long_sent;
        int64_t since;
    } st[2] = {0};
    /* A button already down when the task starts (BOOT still held from the press that woke
     * the T5) reports nothing: neither a long press nor, on release, a short one. */
    for (int b = 0; b < 2; b++) {
        st[b].down = t5_button_is_down((t5_button_t)b);
        st[b].long_sent = st[b].down;
    }
    int64_t usb_checked = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
        const int64_t now = esp_timer_get_time() / 1000;
        if (now - usb_checked >= USB_CHECK_MS) {
            usb_checked = now;
            usb_power_update();
        }
        for (int b = 0; b < 2; b++) {
            const bool down = t5_button_is_down((t5_button_t)b);
            if (down && !st[b].down) {
                st[b].since = now;
                st[b].long_sent = false;
            } else if (down && !st[b].long_sent && now - st[b].since >= BUTTON_LONG_MS) {
                st[b].long_sent = true;
                if (s_cb) {
                    s_cb((t5_button_t)b, T5_PRESS_LONG, s_cb_ctx);
                }
            } else if (!down && st[b].down && !st[b].long_sent && now - st[b].since >= 30) {
                if (s_cb) {
                    s_cb((t5_button_t)b, T5_PRESS_SHORT, s_cb_ctx);
                }
            }
            st[b].down = down;
        }
    }
}

esp_err_t t5_board_start_buttons(t5_button_cb_t cb, void *ctx)
{
    s_cb = cb;
    s_cb_ctx = ctx;
    /* epdiy made every port-1 pin but PWRGOOD and INT an output; IO1_2 is the button. */
    uint8_t cfg = 0;
    esp_err_t err = reg_read(s_pca, PCA_CFG1, &cfg, 1);
    if (err == ESP_OK) {
        err = reg_write8(s_pca, PCA_CFG1, (uint8_t)(cfg | T5_PCA_P1_BUTTON));
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "side button config: %s", esp_err_to_name(err));
    }
    if (xTaskCreate(button_task, "buttons", BUTTON_TASK_STACK, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
