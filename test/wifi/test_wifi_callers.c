/* What the network task's jobs (app/rd_net.c) and the UI (ui/) ask of rd_wifi.c, against the
 * fake driver: the timeouts the callers pass, a link lost mid-job, the automatic back-off and
 * the Settings > Wi-Fi trial. Each test states the caller it stands for. */
#include "wifi_test.h"

static const char *const HOME_OFFICE[] = {"Home", "Office"};
static const char *const THREE[] = {"Home", "Cabin", "Office"};

/* ---- the timeouts the callers pass ---- */

/* ui_main.c sleep_now(): the push before deep sleep, wifi_ms = SLEEP_PUSH_WIFI_MS (5000).
 * ui_reader.c: the pull when a book opens, wifi_ms = 5000. First saved network out of range,
 * second in range. */
static void push_before_sleep_5s_second_network(void)
{
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(2, HOME_OFFICE);
    const int64_t t0 = fake_now_ms();
    const bool ok = rd_wifi_acquire(5000);
    fprintf(stderr, "  5 s acquire: %s after %lld ms (%s)\n", ok ? "up" : "failed",
            (long long)(fake_now_ms() - t0), ok ? fake_joined_ssid() : rd_wifi_last_error());
    CHECK(ok);
    if (ok) {
        rd_wifi_release();
    }
}

/* rd_net.c job_covers(): COVER_WIFI_MS (8000) through rd_wifi_acquire_auto; ui_detail.c's
 * RD_JOB_COVER: wifi_ms 8000. The first saved network is heard faintly but never lets the
 * reader finish joining (PER_NET_MS is 12 s), the second is in range. */
static void covers_8s_first_faint(void)
{
    fake.disconnect_settle_ms = 0; /* as above: only the time budget counts here */
    fake_ap("Home", PW("Home"), -92, 1);
    fake_ap_silent("Home", true);
    fake_ap("Office", PW("Office"), -50, 6);
    wifi_setup(2, HOME_OFFICE);
    const bool ok = rd_wifi_acquire_auto(8000);
    fprintf(stderr, "  8 s acquire: %s (%s); connects started: %d\n", ok ? "up" : "failed",
            ok ? fake_joined_ssid() : rd_wifi_last_error(), fake_connect_calls());
    CHECK(ok);
    if (ok) {
        rd_wifi_release();
    }
}

/* DEFAULT_WIFI_MS (20000), every job the reader is asked for (Sync, a download, the
 * dictionary): three saved networks, the first two heard but silent, the third in range. */
static void default_20s_third_network(void)
{
    fake.disconnect_settle_ms = 0; /* leave out the refused connect after a disconnect (rd_wifi.c's own issue) */
    fake_ap("Home", PW("Home"), -90, 1);
    fake_ap_silent("Home", true);
    fake_ap("Cabin", PW("Cabin"), -91, 11);
    fake_ap_silent("Cabin", true);
    fake_ap("Office", PW("Office"), -50, 6);
    wifi_setup(3, THREE);
    const bool ok = rd_wifi_acquire(20000);
    fprintf(stderr, "  20 s acquire: %s (%s); connects started: %d\n", ok ? "up" : "failed",
            ok ? fake_joined_ssid() : rd_wifi_last_error(), fake_connect_calls());
    CHECK(ok);
    if (ok) {
        rd_wifi_release();
    }
}

/* ---- the back-off ---- */

/* ui_reader.c: the pull when a book opens (RD_JOB_PULL, automatic, wifi_ms 5000) fails only
 * because 5 s is too short for two networks; the automatic work after it (the push every few
 * minutes, the library's covers) must still be able to reach the second network, which is in
 * range the whole time. */
static void short_auto_try_blocks_later_auto_work(void)
{
    fake.disconnect_settle_ms = 0;
    fake_ap("Home", PW("Home"), -92, 1);
    fake_ap_silent("Home", true); /* heard faintly, never lets the reader finish joining */
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(2, HOME_OFFICE);
    const bool pull = rd_wifi_acquire_auto(5000);
    if (pull) {
        rd_wifi_release();
    }
    fake_advance_ms(60 * 1000); /* a minute of reading */
    const int connects = fake_connect_calls();
    const bool push = rd_wifi_acquire_auto(20000); /* rd_net.c run(): RD_JOB_PUSH, wifi_ms 0 */
    fprintf(stderr, "  pull %s; push a minute later: %s (%s), radio tried: %s\n", pull ? "up" : "failed",
            push ? "up" : "failed", push ? fake_joined_ssid() : rd_wifi_last_error(),
            fake_connect_calls() > connects ? "yes" : "no");
    CHECK(push);
    if (push) {
        rd_wifi_release();
    }
}

/* ---- a link lost mid-job ---- */

/* rd_net.c job_download(): "a dropped connection: try twice more within this job, continuing
 * what arrived": 3 s apart, with the hold run() took still in place and no new acquire. The
 * reader walked out of range of the router and back (the network is still there): does the
 * station come back by itself for the retry? */
static void link_drop_mid_download_no_reconnect(void)
{
    fake_ap("Home", PW("Home"), -55, 1);
    wifi_setup(1, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000)); /* run(): held for the download */
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    fake_drop_link(); /* the first GET fails: ABS_ERR_NETWORK */
    fake_advance_ms(3000); /* job_download's 3 s wait (vTaskDelay) */
    fprintf(stderr, "  3 s after the drop: joined \"%s\", state %d (2 = up)\n", fake_joined_ssid(),
            (int)rd_wifi_state());
    CHECK_EQ_STR(fake_joined_ssid(), "Home"); /* the retry needs a connection */
    fake_advance_ms(3000);
    CHECK_EQ_STR(fake_joined_ssid(), "Home"); /* the last retry too */
    rd_wifi_release();
}

/* The fix the caller can make: a nested acquire before each retry (it counts, and joins again
 * when the link is down). */
static void link_drop_nested_acquire_reconnects(void)
{
    fake_ap("Home", PW("Home"), -55, 1);
    wifi_setup(1, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000));
    fake_drop_link();
    fake_advance_ms(3000);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
    rd_wifi_release();
    CHECK(fake_pm_held() == 0);
}

/* ---- Settings > Wi-Fi ---- */

/* ui_wifi.c start_test(): RD_JOB_WIFI_TEST joins a network that is not saved (yet). Its
 * result is used only while the Wi-Fi screen is still testing; a job right after (the
 * library's Refresh, a download) must go over a saved network, not the one on trial. */
static void trial_network_used_by_next_job(void)
{
    fake_ap("Home", PW("Home"), -60, 1);
    fake_ap("Cafe", PW("Cafe"), -50, 11);
    static const char *const HOME[] = {"Home"};
    wifi_setup(1, HOME);
    rd_wifi_net_t cafe = {0};
    snprintf(cafe.ssid, sizeof(cafe.ssid), "Cafe");
    snprintf(cafe.password, sizeof(cafe.password), "pwCafe");
    CHECK(rd_wifi_try(&cafe, 15000));
    /* not saved (the owner left the screen during the test, or the result was for an older tag) */
    fake_advance_ms(2000);
    CHECK(rd_wifi_acquire(20000));
    fprintf(stderr, "  the next job goes over \"%s\"\n", fake_joined_ssid());
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
}

/* ---- deep sleep while a job holds the radio ---- */

/* ui_main.c sleep_now(): wait_for_net_idle() gives up after SLEEP_NET_IDLE_MS and calls
 * rd_wifi_stop() while the network task may still hold the radio (a job blocked in a read,
 * the phone setup page's hold). rd_wifi_stop() must leave nothing held: the power locks keep
 * the CPU at full speed and out of light sleep. Deep sleep resets them, but the console's
 * "wifi off" and ui_restart_after_update reach rd_wifi_stop() too. */
static void stop_while_held_leaves_pm_locks(void)
{
    fake_ap("Home", PW("Home"), -55, 1);
    wifi_setup(1, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000)); /* job_setup_start(): s_setup_held */
    rd_wifi_stop();
    fprintf(stderr, "  after rd_wifi_stop with a holder: radio %s, pm locks held %d\n",
            fake_radio_started() ? "on" : "off", fake_pm_held());
    fake_advance_ms(200); /* esp_wifi_stop()'s DISCONNECTED passes (a separate rd_wifi.c issue) */
    /* The holder still thinks it has Wi-Fi; the next acquire must bring it back. */
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
    rd_wifi_release();
    CHECK(fake_pm_held() == 0);
}

/* rd_net.c run(): two jobs back to back, the first one's acquire failed (a silent network, its
 * try timed out and was disconnected), the second (Sync now, a moment later) finds the network
 * answering. The failed try's late DISCONNECTED must not end the second job's try. */
static void job_right_after_failed_job(void)
{
    fake_ap("Home", PW("Home"), -60, 1);
    fake_ap_silent("Home", true);
    static const char *const HOME[] = {"Home"};
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire_auto(5000)); /* the pull when a book opens */
    fake_ap_silent("Home", false);
    const bool ok = rd_wifi_acquire(20000); /* the next job, straight away */
    fprintf(stderr, "  next job: %s (%s)\n", ok ? "up" : "failed", ok ? fake_joined_ssid() : rd_wifi_last_error());
    CHECK(ok);
    if (ok) {
        rd_wifi_release();
    }
}

int main(void)
{
    int fails = 0;
    fails += wifi_run("push before sleep (5 s), second network", push_before_sleep_5s_second_network);
    fails += wifi_run("covers (8 s), first network faint", covers_8s_first_faint);
    fails += wifi_run("default 20 s, third network", default_20s_third_network);
    fails += wifi_run("short automatic try blocks later automatic work", short_auto_try_blocks_later_auto_work);
    fails += wifi_run("link drop mid-download: no reconnect for the retry", link_drop_mid_download_no_reconnect);
    fails += wifi_run("link drop: a nested acquire reconnects", link_drop_nested_acquire_reconnects);
    fails += wifi_run("trial network used by the next job", trial_network_used_by_next_job);
    fails += wifi_run("rd_wifi_stop while held", stop_while_held_leaves_pm_locks);
    fails += wifi_run("job right after a failed job", job_right_after_failed_job);
    fprintf(stderr, "%d test(s) failed\n", fails);
    return fails ? 1 : 0;
}
