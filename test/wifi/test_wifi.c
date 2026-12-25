/* rd_wifi.c against the fake driver (fake/fake_wifi.h says what it models). */
#include "wifi_test.h"

static const char *const HOME_OFFICE[] = {"Home", "Office"};

/* The report: the first saved network is out of range, the second is in range. */
static void first_saved_absent_second_in_range(void)
{
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(2, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    rd_wifi_release();
}

/* The first saved network is still heard, faintly, but never lets the reader join (too far
 * to finish the handshake): the second, in range, must still be joined. */
static void first_saved_faint_second_in_range(void)
{
    fake_ap("Home", PW("Home"), -92, 1);
    fake_ap_silent("Home", true);
    fake_ap("Office", PW("Office"), -50, 6);
    wifi_setup(2, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    rd_wifi_release();
}

/* Both in range: the stronger one, whatever the order. */
static void both_in_range_strongest_wins(void)
{
    fake_ap("Home", PW("Home"), -85, 1);
    fake_ap("Office", PW("Office"), -45, 6);
    wifi_setup(2, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    rd_wifi_release();
}

/* A driver that reports esp_wifi_disconnect() even while idle: the late event must not be
 * taken for the next network's failure. */
static void stale_disconnect_event_after_failed_try(void)
{
    fake.idle_disconnect_event = true;
    fake_ap("Office", PW("Office"), -55, 6);
    wifi_setup(2, HOME_OFFICE);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    rd_wifi_release();
}

int main(void)
{
    int fails = 0;
    fails += wifi_run("first saved absent, second in range", first_saved_absent_second_in_range);
    fails += wifi_run("first saved faint, second in range", first_saved_faint_second_in_range);
    fails += wifi_run("both in range: strongest", both_in_range_strongest_wins);
    fails += wifi_run("stale disconnect event", stale_disconnect_event_after_failed_try);
    fprintf(stderr, "%d test(s) failed\n", fails);
    return fails ? 1 : 0;
}
