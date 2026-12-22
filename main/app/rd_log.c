/* The card's log: rd_log.h. */
#include "rd_log.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "rd_app.h"
#include "rd_log_util.h"
#include "rd_ota.h"
#include "rd_sd.h"
#include "rd_settings.h"
#include "rd_time.h"

static const char *TAG = "event";

#define RING 2048
#define RING_MAGIC 0x4c4f4731u /* "LOG1" */
/* One kept line, wall time included. Logging tasks can have small stacks (the event loop's
 * is 2.3 KB), so this stays small: longer lines are cut on the card, not on the console. */
#define LOG_LINE_MAX 160
#define FLUSH_AFTER_MS 120000
#define FLUSH_FILL (RING * 3 / 4)
#define LOG_MAX (128 * 1024)

typedef struct {
    uint32_t magic;
    uint32_t len;
    char buf[RING];
} ring_t;

/* Kept across a crash, a watchdog reset and deep sleep (not across power-off). */
static RTC_NOINIT_ATTR ring_t s_ring;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig;
static volatile int64_t s_first_ms; /* when the oldest line not on the card yet came, 0 = none */
static esp_reset_reason_t s_reason;
static bool s_problem, s_note_taken;

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* "12-22 14:03:05Z " (UTC: no time zone lock in a log call), or "" before the clock is set. */
static size_t wall_prefix(char *out, size_t len)
{
    const time_t t = time(NULL);
    struct tm tm;
    if (!rd_time_is_plausible((int64_t)t) || !gmtime_r(&t, &tm)) {
        out[0] = '\0';
        return 0;
    }
    const size_t n = strftime(out, len, "%m-%d %H:%M:%SZ ", &tm);
    return n;
}

static void keep(char *line, size_t n)
{
    if (n == 0) {
        return;
    }
    if (line[n - 1] != '\n') {
        if (n + 1 >= LOG_LINE_MAX) {
            n = LOG_LINE_MAX - 2;
        }
        line[n++] = '\n';
        line[n] = '\0';
    }
    rd_log_scrub(line);
    n = strlen(line);
    portENTER_CRITICAL(&s_mux);
    s_ring.len = (uint32_t)rd_log_ring_append(s_ring.buf, RING, s_ring.len, line, n);
    if (!s_first_ms) {
        s_first_ms = mono_ms();
    }
    portEXIT_CRITICAL(&s_mux);
}

/* ESP-IDF's log output: warnings and errors are kept, then everything goes on as before. */
static int log_hook(const char *fmt, va_list ap)
{
    const char lvl = rd_log_level_of(fmt);
    if (lvl == 'E' || lvl == 'W') {
        char line[LOG_LINE_MAX];
        const size_t pre = wall_prefix(line, sizeof(line));
        va_list cp;
        va_copy(cp, ap);
        const int n = vsnprintf(line + pre, sizeof(line) - pre, fmt, cp);
        va_end(cp);
        if (n > 0) {
            const size_t len = pre + ((size_t)n < sizeof(line) - pre ? (size_t)n : sizeof(line) - pre - 1);
            keep(line, len);
        }
    }
    return s_orig ? s_orig(fmt, ap) : vprintf(fmt, ap);
}

void rd_log_event(const char *fmt, ...)
{
    char msg[LOG_LINE_MAX - 40];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", msg);
    char line[LOG_LINE_MAX];
    const size_t pre = wall_prefix(line, sizeof(line));
    const int n = snprintf(line + pre, sizeof(line) - pre, "I (%lu) event: %s\n",
                           (unsigned long)esp_log_timestamp(), msg);
    if (n > 0) {
        keep(line, strlen(line));
    }
}

/* ---- the card ---- */

void rd_log_flush(void)
{
    if (rd_sd_state() != RD_SD_OK || s_ring.len == 0) {
        return;
    }
    char *copy = malloc(RING);
    if (!copy) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    const size_t n = s_ring.len <= RING ? s_ring.len : RING;
    memcpy(copy, s_ring.buf, n);
    s_ring.len = 0;
    s_first_ms = 0;
    portEXIT_CRITICAL(&s_mux);
    /* the card can be checked (and mounted again) from the UI task meanwhile */
    rd_app_files_lock();
    struct stat st;
    if (rd_log_should_rotate(stat(RD_LOG_FILE, &st) == 0 ? (long)st.st_size : 0, n, LOG_MAX)) {
        unlink(RD_LOG_OLD_FILE);
        rename(RD_LOG_FILE, RD_LOG_OLD_FILE);
    }
    FILE *f = fopen(RD_LOG_FILE, "a");
    if (f) {
        fwrite(copy, 1, n, f);
        fclose(f);
    }
    rd_app_files_unlock();
    /* A failed write loses this batch only: the log must never get in the way. No ESP_LOG
     * here, it would land in the buffer just emptied. */
    free(copy);
}

void rd_log_poll(void)
{
    const int64_t first = s_first_ms;
    if (!first || rd_sd_state() != RD_SD_OK) {
        return;
    }
    if (s_ring.len >= FLUSH_FILL || mono_ms() - first >= FLUSH_AFTER_MS) {
        rd_log_flush();
    }
}

/* ---- why the chip started ---- */

static bool is_problem(esp_reset_reason_t r)
{
    return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
           r == ESP_RST_BROWNOUT || r == ESP_RST_CPU_LOCKUP || r == ESP_RST_PWR_GLITCH;
}

/* What happened, for a sentence: "a crash", "it froze". */
static const char *problem_words(int r)
{
    switch (r) {
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP: return "A crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "It froze";
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH: return "The power dipped (battery low?)";
    default: return "A problem";
    }
}

const char *rd_log_start_reason(void)
{
    switch (s_reason) {
    case ESP_RST_POWERON: return "Switched on";
    case ESP_RST_DEEPSLEEP: return "Woke from sleep";
    case ESP_RST_SW: return "Restarted by the reader";
    case ESP_RST_EXT: return "Reset button";
    case ESP_RST_USB:
    case ESP_RST_JTAG: return "Restarted over USB";
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP: return "After a crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "After it froze";
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH: return "After a power dip";
    default: return "Unknown";
    }
}

void rd_log_last_problem(char *out, size_t len)
{
    const int r = rd_settings_get_int("rst_prob", 0);
    if (!r) {
        snprintf(out, len, "%s", "");
        return;
    }
    const time_t at = (time_t)rd_settings_get_int("rst_at", 0) * 60;
    struct tm tm;
    char when[24] = "";
    if (at > 0 && localtime_r(&at, &tm)) {
        strftime(when, sizeof(when), ", %b %d %H:%M", &tm);
    }
    snprintf(out, len, "%s%s", problem_words(r), when);
}

bool rd_log_take_restart_note(void)
{
    if (!s_problem || s_note_taken) {
        return false;
    }
    s_note_taken = true;
    return true;
}

void rd_log_init(void)
{
    s_reason = esp_reset_reason();
    s_problem = is_problem(s_reason);
    /* Power-on leaves RTC memory random; anything else keeps it, checked before use. */
    if (s_reason == ESP_RST_POWERON || s_ring.magic != RING_MAGIC || s_ring.len > RING) {
        s_ring.magic = RING_MAGIC;
        s_ring.len = 0;
    }
    for (uint32_t i = 0; i < s_ring.len; i++) {
        const unsigned char c = (unsigned char)s_ring.buf[i];
        if (c < 0x20 && c != '\n') {
            s_ring.buf[i] = '?'; /* a brownout can flip bits: keep the file readable */
        }
    }
    /* Lines from before the restart: after a problem they are due at the first poll with a
     * card; after deep sleep they wait for the usual batch (one write per wake would add up). */
    s_first_ms = !s_ring.len ? 0 : s_problem ? -FLUSH_AFTER_MS : mono_ms() + 1;
    s_orig = esp_log_set_vprintf(log_hook);
    if (s_problem) {
        const time_t now = time(NULL);
        rd_settings_set_int("rst_prob", (int)s_reason);
        rd_settings_set_int("rst_at", rd_time_is_plausible((int64_t)now) ? (int)(now / 60) : 0);
        ESP_LOGW(TAG, "restarted after a problem: %s (reset reason %d)", problem_words(s_reason), (int)s_reason);
    }
    rd_log_event("start: abs-reader %s, %s", rd_ota_version(), rd_log_start_reason());
}
