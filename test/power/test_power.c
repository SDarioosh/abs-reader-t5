/* Power policies: the button task's interrupt-or-poll wait, the touch task's safety net, the
 * battery percentage shown, and the Wi-Fi back-off for automatic work. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "batt_filter.h"
#include "button_idle.h"
#include "check.h"
#include "rd_wifi_backoff.h"
#include "touch_idle.h"
#include "ui_tick.h"

static void buttons_poll_until_int_proves_itself(void)
{
    btn_idle_t t;
    memset(&t, 0, sizeof(t));
    CHECK(!btn_idle_trusted(&t));
    CHECK_EQ_INT(btn_idle_wait_ms(&t, true), BUTTON_POLL_MS);
    CHECK_EQ_INT(btn_idle_wait_ms(&t, false), BUTTON_POLL_MS);
    /* a poll that finds a press before INT is trusted doesn't count against it */
    btn_idle_note_poll_found(&t);
    CHECK(!t.broken);
    /* the panel's power-good toggles during the first refresh wake it */
    btn_idle_note_int(&t, false, 1000);
    CHECK(!btn_idle_trusted(&t));
    btn_idle_note_int(&t, false, 1200);
    CHECK(btn_idle_trusted(&t));
    CHECK_EQ_INT(btn_idle_wait_ms(&t, true), BUTTON_SAFETY_MS);
    /* a line that couldn't be armed this time: poll */
    CHECK_EQ_INT(btn_idle_wait_ms(&t, false), BUTTON_POLL_MS);
    CHECK(strstr(btn_idle_state(&t), "INT") != NULL);
}

static void buttons_missed_press_means_polling(void)
{
    btn_idle_t t;
    memset(&t, 0, sizeof(t));
    btn_idle_note_int(&t, true, 0);
    btn_idle_note_int(&t, true, 10);
    CHECK(btn_idle_trusted(&t));
    btn_idle_note_poll_found(&t); /* the safety net found a press INT didn't report */
    CHECK(t.broken);
    CHECK(!btn_idle_trusted(&t));
    CHECK_EQ_INT(btn_idle_wait_ms(&t, true), BUTTON_POLL_MS);
    /* for good: more interrupts don't bring it back */
    for (int i = 0; i < 10; i++) {
        btn_idle_note_int(&t, true, 100 + i);
    }
    CHECK(!btn_idle_trusted(&t));
    CHECK(strstr(btn_idle_state(&t), "missed") != NULL);
}

static void buttons_storm_means_polling(void)
{
    btn_idle_t t;
    memset(&t, 0, sizeof(t));
    /* a busy page-turning session: a few wakes per refresh, three refreshes a second */
    int64_t now = 0;
    for (int i = 0; i < 200; i++, now += 70) {
        btn_idle_note_int(&t, false, now);
    }
    CHECK(btn_idle_trusted(&t));
    /* presses don't count as a storm */
    for (int i = 0; i < 100; i++) {
        btn_idle_note_int(&t, true, now + i);
    }
    CHECK(btn_idle_trusted(&t));
    /* a line chattering with nothing down: cheaper to poll */
    now += 5000;
    for (int i = 0; i <= BTN_STORM_MAX; i++) {
        btn_idle_note_int(&t, false, now + i * 10);
    }
    CHECK(t.broken);
    CHECK(strstr(btn_idle_state(&t), "storm") != NULL);
}

static void buttons_line_held_low(void)
{
    btn_idle_t t;
    memset(&t, 0, sizeof(t));
    btn_idle_note_unarmed(&t, 5);
    CHECK(!t.broken);
    btn_idle_note_unarmed(&t, 100);
    CHECK(t.broken);
    CHECK_EQ_INT(btn_idle_wait_ms(&t, true), BUTTON_POLL_MS);
}

static void touch_safety_net(void)
{
    touch_idle_t t = {0};
    CHECK_EQ_INT(touch_idle_wait_ms(&t, false), TOUCH_UNARMED_POLL_MS);
    CHECK_EQ_INT(touch_idle_wait_ms(&t, true), TOUCH_IDLE_POLL_MS);
    for (int i = 0; i < TOUCH_INT_TRUST_AFTER; i++) {
        touch_idle_note(&t, true);
    }
    CHECK(touch_idle_trusted(&t));
    CHECK_EQ_INT(touch_idle_wait_ms(&t, true), TOUCH_IDLE_TRUSTED_MS);
    touch_idle_note(&t, false);
    CHECK(!touch_idle_trusted(&t));
    CHECK_EQ_INT(touch_idle_wait_ms(&t, true), TOUCH_IDLE_POLL_MS);
    CHECK_EQ_INT(touch_trig_active_level(0x01), 0); /* falling edge: low means data */
    CHECK_EQ_INT(touch_trig_active_level(0x00), 1);
    CHECK_EQ_INT(touch_trig_active_level(0x03), 1);
    CHECK_EQ_STR(touch_trig_name(0x02), "low level");
}

static void ui_tick_rate(void)
{
    /* the reader or the library with nothing counting seconds: the slow tick */
    CHECK_EQ_INT(ui_tick_period_for(false, false), UI_TICK_SLOW_MS);
    /* a toast has to go away on time; Status and setup count seconds */
    CHECK_EQ_INT(ui_tick_period_for(true, false), UI_TICK_MS);
    CHECK_EQ_INT(ui_tick_period_for(false, true), UI_TICK_MS);
    /* slow enough to matter, fast enough that the 10 s position save and the one-minute
     * battery check still run on time */
    CHECK(UI_TICK_SLOW_MS > UI_TICK_MS);
    CHECK(UI_TICK_SLOW_MS <= 10000);
    /* a tap INT ever missed waits at most this long, once (touch_idle.h) */
    CHECK(TOUCH_IDLE_TRUSTED_MS <= 3000);
}

static void battery_shown_level(void)
{
    batt_filter_t f = BATT_FILTER_INIT;
    CHECK_EQ_INT(batt_filter_feed(&f, -1, false), -1);
    CHECK_EQ_INT(f.shown, -1);
    CHECK_EQ_INT(batt_filter_feed(&f, 61, false), 61);
    /* discharging: down at once, small rises ignored */
    CHECK_EQ_INT(batt_filter_feed(&f, 60, false), 60);
    CHECK_EQ_INT(batt_filter_feed(&f, 61, false), 60);
    CHECK_EQ_INT(batt_filter_feed(&f, 63, false), 60);
    CHECK_EQ_INT(batt_filter_feed(&f, 58, false), 58);
    /* an unreadable gauge says unknown and keeps the level */
    CHECK_EQ_INT(batt_filter_feed(&f, -1, false), -1);
    CHECK_EQ_INT(batt_filter_feed(&f, 101, false), -1);
    CHECK_EQ_INT(batt_filter_feed(&f, 59, false), 58);
    /* the gauge re-derived its level: a big jump is taken */
    CHECK_EQ_INT(batt_filter_feed(&f, 58 + BATT_JUMP, false), 58 + BATT_JUMP);
    /* charger plugged in: start from the gauge, then only up */
    CHECK_EQ_INT(batt_filter_feed(&f, 62, true), 62);
    CHECK_EQ_INT(batt_filter_feed(&f, 61, true), 62);
    CHECK_EQ_INT(batt_filter_feed(&f, 64, true), 64);
    CHECK_EQ_INT(batt_filter_feed(&f, 64 - BATT_JUMP, true), 64 - BATT_JUMP);
    /* charge done (not charging any more) at full */
    CHECK_EQ_INT(batt_filter_feed(&f, 100, false), 100);
    CHECK_EQ_INT(batt_filter_feed(&f, 99, false), 99);
    /* down to empty: every point shows, so the 5% sleep isn't held back */
    for (int p = 99; p >= 0; p--) {
        CHECK_EQ_INT(batt_filter_feed(&f, p, false), p);
        CHECK_EQ_INT(batt_filter_feed(&f, p + 1, false), p);
    }
}

static void wifi_backoff(void)
{
    rd_wifi_backoff_t b = {0};
    CHECK(!rd_wifi_backoff_skip(&b, 0));
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(0), 0);
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(1), BACKOFF_FIRST_MS);
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(2), 2 * BACKOFF_FIRST_MS);
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(3), 4 * BACKOFF_FIRST_MS);
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(4), 8 * BACKOFF_FIRST_MS);
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(5), BACKOFF_MAX_MS);
    CHECK_EQ_INT(rd_wifi_backoff_wait_ms(500), BACKOFF_MAX_MS);

    const int64_t t0 = 1000000;
    rd_wifi_backoff_failed(&b, t0);
    CHECK(rd_wifi_backoff_skip(&b, t0 + 1));
    CHECK(rd_wifi_backoff_skip(&b, t0 + BACKOFF_FIRST_MS - 1));
    CHECK(!rd_wifi_backoff_skip(&b, t0 + BACKOFF_FIRST_MS));
    /* the next automatic try fails too: twice as long */
    const int64_t t1 = t0 + BACKOFF_FIRST_MS;
    rd_wifi_backoff_failed(&b, t1);
    CHECK(rd_wifi_backoff_skip(&b, t1 + 2 * BACKOFF_FIRST_MS - 1));
    CHECK(!rd_wifi_backoff_skip(&b, t1 + 2 * BACKOFF_FIRST_MS));
    /* hours offline: never more than the cap between tries */
    int64_t t = t1;
    for (int i = 0; i < 2000; i++) {
        t += BACKOFF_MAX_MS;
        rd_wifi_backoff_failed(&b, t);
    }
    CHECK(rd_wifi_backoff_skip(&b, t + BACKOFF_MAX_MS - 1));
    CHECK(!rd_wifi_backoff_skip(&b, t + BACKOFF_MAX_MS));
    /* back home: a join clears it */
    rd_wifi_backoff_ok(&b);
    CHECK(!rd_wifi_backoff_skip(&b, t + 1));
    CHECK_EQ_INT(b.fails, 0);
}

int main(void)
{
    buttons_poll_until_int_proves_itself();
    buttons_missed_press_means_polling();
    buttons_storm_means_polling();
    buttons_line_held_low();
    touch_safety_net();
    ui_tick_rate();
    battery_shown_level();
    wifi_backoff();
    CHECK_DONE();
}
