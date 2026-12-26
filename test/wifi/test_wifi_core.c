/* rd_wifi.c's own lifecycle against the fake driver (fake/fake_wifi.h): holds, PM locks,
 * idle, stop, link drops, rd_wifi_try / rd_wifi_scan, back-off, error text.
 * Tests marked BUG failed before this change (rd_wifi.c joins by scan now); each passes now. */
#include "esp_wifi.h"
#include "wifi_test.h"

static const char *const HOME[] = {"Home"};
static const char *const HOME_OFFICE[] = {"Home", "Office"};

static bool contains(const char *s, const char *sub)
{
    return s && strstr(s, sub) != NULL;
}

static rd_wifi_net_t net_of(const char *ssid, const char *pw)
{
    rd_wifi_net_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.ssid, sizeof(n.ssid), "%s", ssid);
    snprintf(n.password, sizeof(n.password), "%s", pw);
    return n;
}

/* ---- holds, PM locks, idle, stop (pinning: these pass) ---- */

static void nested_holds_balance_pm(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    CHECK(fake_pm_held() == 2);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_INT(fake_connect_calls(), 1); /* the second hold reuses the link */
    rd_wifi_release();
    CHECK(fake_pm_held() == 2);
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
    rd_wifi_release(); /* one too many: ignored */
    CHECK_EQ_INT(fake_pm_held(), 0);
    CHECK(fake_radio_started()); /* lingers */
    fake_advance_ms(RD_WIFI_IDLE_MS - 10);
    rd_wifi_poll_idle();
    CHECK(fake_radio_started());
    fake_advance_ms(20);
    rd_wifi_poll_idle();
    CHECK(!fake_radio_started());
    CHECK_EQ_INT(rd_wifi_state(), RD_WIFI_OFF);
}

static void poll_idle_never_stops_while_held(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    fake_advance_ms(RD_WIFI_IDLE_MS * 4);
    rd_wifi_poll_idle();
    CHECK(fake_radio_started());
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
}

static void failed_acquire_no_pm_leak_radio_off(void)
{
    wifi_setup(2, HOME_OFFICE);
    CHECK(!rd_wifi_acquire(20000));
    CHECK_EQ_INT(fake_pm_held(), 0);
    CHECK(!fake_radio_started());
    CHECK_EQ_INT(rd_wifi_state(), RD_WIFI_OFF);
}

static void failed_nested_acquire_keeps_outer_hold(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    fake_ap_remove("Home");
    fake_drop_link();
    fake_advance_ms(10);
    CHECK(!rd_wifi_acquire(20000));
    CHECK(fake_radio_started()); /* the outer hold still has it */
    CHECK(fake_pm_held() == 2);
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
}

static void stop_while_held_then_release(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_stop();
    CHECK(!fake_radio_started());
    CHECK_EQ_INT(rd_wifi_state(), RD_WIFI_OFF);
    fake_advance_ms(100); /* stop's own DISCONNECTED passes (see stop_then_acquire_at_once) */
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
    CHECK(rd_wifi_acquire(20000)); /* comes back */
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
}

static void sntp_started_once(void)
{
    fake.disconnect_settle_ms = 20; /* the re-try while up is try_other_network_while_up's bug */
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    rd_wifi_stop();
    fake_advance_ms(100);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    fake_advance_ms(100);
    const rd_wifi_net_t n = net_of("Home", PW("Home"));
    CHECK(rd_wifi_try(&n, 15000));
    CHECK_EQ_INT(fake_sntp_inits(), 1);
}

/* ---- link drops ---- */

/* Pin: a drop clears "up", and a nested acquire reconnects. */
static void drop_then_nested_acquire_reconnects(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    fake_drop_link();
    fake_advance_ms(10);
    CHECK_EQ_INT(rd_wifi_state(), RD_WIFI_CONNECTING);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
}

/* BUG: the link drops mid-download (beacon timeout) while the download holds the radio and
 * the AP is still there. Nothing reconnects: the IDF station never rejoins by itself, and
 * rd_wifi.c only connects inside acquire. rd_net.c's download retries ("a dropped
 * connection: try twice more", 3 s apart) keep their hold and never call acquire again,
 * so every retry fails on a dead link. */
static void drop_mid_hold_reconnects_by_itself(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    fake_drop_link();
    fake_advance_ms(6000); /* the download's 3 s pause and more */
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    CHECK_EQ_INT(rd_wifi_state(), RD_WIFI_UP);
    rd_wifi_release();
}

/* BUG (cosmetic): after a drop while lingering, nothing is connecting, yet the status row
 * says "connecting to Home" until the radio goes off. */
static void describe_after_drop_not_connecting(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    fake_drop_link();
    fake_advance_ms(10);
    char d[160];
    rd_wifi_describe(d, sizeof(d));
    CHECK(!contains(d, "connecting"));
}

/* ---- rd_wifi_try ---- */

/* Was a bug (fake assumption: the driver stays busy disconnect_settle_ms = 100 ms after
 * esp_wifi_disconnect(), longer than the 30 ms until its DISCONNECTED event): testing
 * another network while joined to one. rd_wifi_try waited only for the event, so
 * set_config and connect were refused, and the error text was empty. Now a refusal while
 * the driver settles is retried until it takes. */
static void try_other_network_while_up(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    const rd_wifi_net_t n = net_of("Office", PW("Office"));
    CHECK(rd_wifi_try(&n, 15000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    char d[160];
    rd_wifi_describe(d, sizeof(d));
    CHECK(contains(d, "Office"));
}

/* The same with a driver that is idle again before its DISCONNECTED event: passes, so the
 * failure above is the settle-window assumption alone. */
static void try_other_network_while_up_no_settle(void)
{
    fake.disconnect_settle_ms = 20;
    fake_ap("Home", PW("Home"), -50, 1);
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    const rd_wifi_net_t n = net_of("Office", PW("Office"));
    CHECK(rd_wifi_try(&n, 15000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
}

/* Known (3), another path (fake assumption: events wait until rd_wifi.c waits): rd_wifi_stop
 * posts DISCONNECTED (from its esp_wifi_disconnect) after clearing the bits; an acquire before
 * it is delivered takes it for its own failure. */
static void stop_then_acquire_at_once(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    rd_wifi_stop();
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
}

/* BUG (any driver): when esp_wifi_connect() is refused, try_network returns false without
 * writing s_err (rd_wifi.c:160), so the reason shown is empty or a stale one about
 * another network. Reached here with the settle window (as above) and a stale error. */
static void refused_connect_leaves_error_text(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_release();
    const rd_wifi_net_t n = net_of("Office", PW("Office"));
    if (!rd_wifi_try(&n, 15000)) {
        const char *e = rd_wifi_last_error();
        CHECK(contains(e, "Office"));
        CHECK(strcmp(e, "no network") != 0);
    }
}

/* BUG (cosmetic/battery): a failed trial leaves the radio on and the status row saying
 * "connecting to Nope" for RD_WIFI_IDLE_MS though nothing is connecting; acquire switches
 * the radio off at once after a failed try. */
static void failed_try_radio_off_and_describe(void)
{
    wifi_setup(1, HOME);
    const rd_wifi_net_t n = net_of("Nope", "pwNope1234");
    CHECK(!rd_wifi_try(&n, 15000));
    CHECK(contains(rd_wifi_last_error(), "Nope"));
    CHECK_EQ_INT(fake_pm_held(), 0);
    char d[160];
    rd_wifi_describe(d, sizeof(d));
    CHECK(!contains(d, "connecting"));
    CHECK(!fake_radio_started());
}

/* Pin: a successful trial clears the back-off. */
static void try_success_clears_backoff(void)
{
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire(20000)); /* Home absent: back-off starts */
    CHECK(!rd_wifi_acquire_auto(20000));
    CHECK_EQ_INT(fake_scans(), 1); /* the second is skipped without the radio */
    CHECK_EQ_INT(fake_connect_calls(), 0); /* Home wasn't heard: never joined blind */
    fake_ap("Home", PW("Home"), -50, 1);
    const rd_wifi_net_t n = net_of("Home", PW("Home"));
    CHECK(rd_wifi_try(&n, 15000));
    CHECK(rd_wifi_acquire_auto(20000));
    rd_wifi_release();
}

/* Pin: a trial that fails mid-hold leaves the outer hold's PM locks alone. */
static void try_fail_while_held_pm(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    const rd_wifi_net_t n = net_of("Nope", "x");
    CHECK(!rd_wifi_try(&n, 15000));
    CHECK(fake_pm_held() == 2);
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
}

/* ---- rd_wifi_scan ---- */

static void scan_while_up(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    fake_ap("Office", PW("Office"), -60, 6);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    rd_wifi_ap_t aps[RD_WIFI_SCAN_MAX];
    CHECK_EQ_INT(rd_wifi_scan(aps, RD_WIFI_SCAN_MAX), 2);
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
    CHECK_EQ_INT(fake_pm_held(), 0);
}

/* BUG (fake assumption: settle window, as try_other_network_while_up): a scan straight after
 * a failed trial (Settings refreshes the list) is refused while the driver settles. */
static void scan_right_after_failed_try(void)
{
    fake_ap("Home", "other", -50, 1); /* wrong password: a join that fails late */
    wifi_setup(1, HOME);
    const rd_wifi_net_t n = net_of("Home", "wrongpass");
    fake_ap_silent("Home", true);
    CHECK(!rd_wifi_try(&n, 3000)); /* timeout: esp_wifi_disconnect() mid-join */
    rd_wifi_ap_t aps[RD_WIFI_SCAN_MAX];
    CHECK(rd_wifi_scan(aps, RD_WIFI_SCAN_MAX) >= 1);
}

/* ---- radio start, power save ---- */

/* BUG: esp_wifi_start() fails (e.g. ESP_ERR_NO_MEM after a big book): acquire ignores the
 * error (rd_wifi.c:237), tries each network with the radio off (connect refused, no text)
 * and the user reads "no network". */
static void start_failure_has_error_text(void)
{
    fake.start_fails = true;
    wifi_setup(2, HOME_OFFICE);
    CHECK(!rd_wifi_acquire(20000));
    CHECK(contains(rd_wifi_last_error(), "start"));
    CHECK_EQ_INT(fake_pm_held(), 0);
    CHECK_EQ_INT(rd_wifi_state(), RD_WIFI_OFF);
}

/* BUG: power save is WIFI_PS_MAX_MODEM from the radio's start, for the whole hold. The
 * comment says max modem sleep is for "associated and idle (the linger after a job)", and
 * the PM locks keep the CPU fast for downloads; but nothing lowers power save while a job
 * holds the radio, so downloads (books, the dictionary) run with the modem sleeping
 * listen_interval beacons at a time. */
static void no_max_modem_sleep_while_held(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(rd_wifi_acquire(20000));
    CHECK(fake_ps_mode() != WIFI_PS_MAX_MODEM);
    rd_wifi_release();
}

/* ---- disconnect reasons ---- */

static void reason_message(int reason, const char *why)
{
    fake_ap("Home", PW("Home"), -50, 1);
    fake_ap_fail_reason("Home", reason);
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire(20000));
    const char *e = rd_wifi_last_error();
    if (contains(e, ": disconnected")) {
        fprintf(stderr, "  reason %d (%s) reads \"%s\"\n", reason, why, e);
        CHECK(!contains(e, ": disconnected"));
    }
}
/* BUG: IDF 5.x reasons that end a join are shown as a bare "disconnected". */
static void reason_210_security(void) { reason_message(210, "NO_AP_FOUND_W_COMPATIBLE_SECURITY"); }
static void reason_211_threshold(void) { reason_message(211, "NO_AP_FOUND_IN_AUTHMODE_THRESHOLD"); }
static void reason_205_connection_fail(void) { reason_message(205, "CONNECTION_FAIL"); }
static void reason_200_beacon_timeout(void) { reason_message(200, "BEACON_TIMEOUT"); }
static void reason_2_auth_expire(void) { reason_message(2, "AUTH_EXPIRE"); }

/* Pin: wrong password. */
static void wrong_password_message(void)
{
    fake_ap("Home", "different", -50, 1);
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire(20000));
    CHECK(contains(rd_wifi_last_error(), "password"));
    CHECK(contains(rd_wifi_last_error(), "Home"));
}

/* BUG (minor): joined but no address (DHCP never answers): blamed on distance. */
static void no_dhcp_message(void)
{
    fake_ap("Home", PW("Home"), -40, 1);
    fake_ap_no_dhcp("Home", true);
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire(20000));
    CHECK(!contains(rd_wifi_last_error(), "too far"));
}

/* ---- timeouts ---- */

/* Pin: a timeout shorter than the 300 ms floor names the timeout. */
static void tiny_timeout(void)
{
    fake_ap("Home", PW("Home"), -50, 1);
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire(200));
    CHECK(contains(rd_wifi_last_error(), "timed out"));
    CHECK_EQ_INT(fake_pm_held(), 0);
}

/* BUG (minor): a timeout too short for the connect scan (the sleep push's 5 s is fine, a 1.5 s
 * one isn't) reads "no answer (too far from the router?)" about a strong AP. */
static void short_timeout_blames_distance(void)
{
    fake_ap("Home", PW("Home"), -40, 1);
    wifi_setup(1, HOME);
    CHECK(!rd_wifi_acquire(1500));
    CHECK(!contains(rd_wifi_last_error(), "too far"));
}

int main(void)
{
    int fails = 0;
#undef RUN
#define RUN(f) fails += wifi_run(#f, f)
    RUN(nested_holds_balance_pm);
    RUN(poll_idle_never_stops_while_held);
    RUN(failed_acquire_no_pm_leak_radio_off);
    RUN(failed_nested_acquire_keeps_outer_hold);
    RUN(stop_while_held_then_release);
    RUN(sntp_started_once);
    RUN(drop_then_nested_acquire_reconnects);
    RUN(drop_mid_hold_reconnects_by_itself);
    RUN(describe_after_drop_not_connecting);
    RUN(try_other_network_while_up);
    RUN(try_other_network_while_up_no_settle);
    RUN(stop_then_acquire_at_once);
    RUN(refused_connect_leaves_error_text);
    RUN(failed_try_radio_off_and_describe);
    RUN(try_success_clears_backoff);
    RUN(try_fail_while_held_pm);
    RUN(scan_while_up);
    RUN(scan_right_after_failed_try);
    RUN(start_failure_has_error_text);
    RUN(no_max_modem_sleep_while_held);
    RUN(reason_210_security);
    RUN(reason_211_threshold);
    RUN(reason_205_connection_fail);
    RUN(reason_200_beacon_timeout);
    RUN(reason_2_auth_expire);
    RUN(wrong_password_message);
    RUN(no_dhcp_message);
    RUN(tiny_timeout);
    RUN(short_timeout_blames_distance);
    fprintf(stderr, "%d test(s) failed\n", fails);
    return fails ? 1 : 0;
}
