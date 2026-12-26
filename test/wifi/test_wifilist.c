/* The list of networks around the radio: config.json's "wifi" (rd_config_parse), the reader's
 * own list (rd_wifilist_add / rd_wifilist_remove, as ui_wifi.c uses them on the NVS copy) and
 * what the radio is handed (rd_wifilist_merge, as rd_app_wifi_networks does).
 *
 * Build on the host (no ESP-IDF):
 *   gcc -std=c11 -Wall -Wextra -fsanitize=address,undefined -I main/abs -I components/cjson \
 *       -I test/sync test/wifi/test_wifilist.c main/abs/rd_config.c components/cjson/cJSON.c \
 *       -o /tmp/wifilist/t -lm
 *
 * With -DWITH_FAKE_DRIVER the tests that need the radio (rd_wifi.c on the fake driver, as
 * test_wifi.c) run too:
 *   gcc -std=c11 -D_DEFAULT_SOURCE -DWITH_FAKE_DRIVER -Wall -Wextra -fsanitize=address,undefined \
 *       -I test/wifi/fake -I test/wifi -I main/net -I main/abs -I main/board -I components/cjson \
 *       -I test/sync test/wifi/test_wifilist.c main/abs/rd_config.c components/cjson/cJSON.c \
 *       main/net/rd_wifi.c main/net/rd_wifi_backoff.c test/wifi/fake/fake_idf.c -o /tmp/wifilist/tf -lm
 *
 * Tests named was_bug_* failed before the fix that came with them. */
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "rd_config.h"

static rd_wifi_net_t net(const char *ssid, const char *pw)
{
    rd_wifi_net_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.ssid, sizeof(n.ssid), "%s", ssid);
    snprintf(n.password, sizeof(n.password), "%s", pw);
    return n;
}

/* rd_app_wifi_networks: NVS list first, then config.json's. */
static int radio_list(rd_wifi_net_t *out, const rd_wifi_net_t *saved, int ns, const rd_config_t *cfg)
{
    return rd_wifilist_merge(out, RD_WIFI_MAX, saved, ns, cfg->wifi, cfg->nwifi);
}

static bool radio_tries(const rd_wifi_net_t *all, int n, const char *ssid, const char *pw)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(all[i].ssid, ssid) == 0 && strcmp(all[i].password, pw) == 0) return true;
    }
    return false;
}

static bool radio_has_ssid(const rd_wifi_net_t *all, int n, const char *ssid)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(all[i].ssid, ssid) == 0) return true;
    }
    return false;
}

static int parse(const char *json, rd_config_t *c, char *err, size_t len)
{
    return rd_config_parse(json, c, err, len);
}

/* The router's password changed. The owner puts the new one in config.json, as the README
 * says; the reader had "Home" in its own list from an earlier Settings > Wi-Fi add (old
 * password). The radio was handed only the old one, so it never joined. Now both go to the
 * radio, the reader's own first. */
static void was_bug_newer_config_password_reaches_radio(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"Home\", \"password\": \"new-router-pw\"}], \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX] = {net("Home", "old-router-pw")};
    rd_wifi_net_t all[RD_WIFI_MAX];
    const int n = radio_list(all, saved, 1, &c);
    CHECK(radio_tries(all, n, "Home", "new-router-pw")); /* was dropped as a duplicate */
    CHECK_EQ_INT(n, 2);
    CHECK_EQ_STR(all[0].password, "old-router-pw");
}

/* The reverse: the owner fixes the password on the reader (Settings > Wi-Fi, re-add); the
 * saved one is first. This one works (shown for contrast). */
static void reader_password_wins_over_file(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"Home\", \"password\": \"old\"}], \"server\": \"s\"}", &c, err,
                       sizeof(err)),
                 0);
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX] = {net("Home", "new")};
    rd_wifi_net_t all[RD_WIFI_MAX];
    const int n = radio_list(all, saved, 1, &c);
    CHECK_EQ_INT(n, 2); /* the file's old one is tried after it */
    CHECK_EQ_STR(all[0].password, "new");
}

/* Settings > Wi-Fi > tap "Home" > Forget, when config.json names it too: the radio is still
 * handed it right after (forget_chosen -> rd_wifilist_remove -> rd_app_apply_wifi -> merge),
 * with the file's password. The file is the owner's and stays in charge; the forget dialog
 * now says so (ui_wifi.c), where it used to say only "is removed from this reader". */
static void forgotten_network_in_config_json_still_tried(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"Home\", \"password\": \"f\"}], \"server\": \"s\"}", &c, err,
                       sizeof(err)),
                 0);
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX] = {net("Home", "r"), net("Cafe", "c")};
    int ns = rd_wifilist_remove(saved, 2, "Home");
    CHECK_EQ_INT(ns, 1);
    rd_wifi_net_t all[RD_WIFI_MAX];
    const int n = radio_list(all, saved, ns, &c);
    CHECK(radio_has_ssid(all, n, "Home")); /* from config.json, as the dialog says */
    CHECK(radio_tries(all, n, "Home", "f"));
}

/* null is "absent" for every other optional key (get_str, "headers"), but "wifi": null makes
 * the whole config.json invalid ("must be a list"), server included. Now it is absent too. */
static void was_bug_wifi_null_is_absent(void)
{
    rd_config_t c;
    char err[160] = "";
    const int rc = parse("{\"wifi\": null, \"server\": \"https://abs.lan\"}", &c, err, sizeof(err));
    if (rc != 0) fprintf(stderr, "  (err: %s)\n", err);
    CHECK_EQ_INT(rc, 0); /* was "must be a list" */
    CHECK_EQ_INT(c.nwifi, 0);
}

/* Edges of the file format that do work. */
static void ssid_and_password_edges(void)
{
    rd_config_t c;
    char err[200];
    char j[512];
    /* SSID of exactly 32 bytes, password of exactly 64 (a hex PSK) */
    const char *s32 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345";
    const char *k64 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    snprintf(j, sizeof(j), "{\"wifi\": [{\"ssid\": \"%s\", \"password\": \"%s\"}], \"server\": \"s\"}", s32, k64);
    CHECK_EQ_INT(parse(j, &c, err, sizeof(err)), 0);
    CHECK_EQ_INT((int)strlen(c.wifi[0].ssid), 32);
    CHECK_EQ_INT((int)strlen(c.wifi[0].password), 64);
    /* 65 characters: refused, not cut */
    snprintf(j, sizeof(j), "{\"wifi\": [{\"ssid\": \"a\", \"password\": \"%sX\"}], \"server\": \"s\"}", k64);
    CHECK(parse(j, &c, err, sizeof(err)) != 0);
    CHECK(strstr(err, "too long") != NULL);
    /* UTF-8 (3-byte chars) up to 32 bytes; spaces, quotes and backslash escapes */
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6"
                       "\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6 x\"},"
                       " {\"ssid\": \"Bob's \\\"Net\\\" \\\\ 5\", \"password\": \"pa ss word\"}], \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    CHECK_EQ_INT((int)strlen(c.wifi[0].ssid), 32);
    CHECK_EQ_STR(c.wifi[1].ssid, "Bob's \"Net\" \\ 5");
    CHECK_EQ_STR(c.wifi[1].password, "pa ss word");
    /* one more UTF-8 byte: refused (the message says "characters" but counts bytes) */
    CHECK(parse("{\"wifi\": [{\"ssid\": \"\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6"
                "\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\xe5\xae\xb6\"}], \"server\": \"s\"}",
                &c, err, sizeof(err)) != 0);
    /* empty ssid refused; open network (no password) fine; object form */
    CHECK(parse("{\"wifi\": [{\"ssid\": \"\"}], \"server\": \"s\"}", &c, err, sizeof(err)) != 0);
    CHECK_EQ_INT(parse("{\"wifi\": {\"ssid\": \"Open\"}, \"server\": \"s\"}", &c, err, sizeof(err)), 0);
    CHECK_EQ_STR(c.wifi[0].password, "");
    /* 4 fine, 5 refuse the whole file */
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\":\"1\"},{\"ssid\":\"2\"},{\"ssid\":\"3\"},{\"ssid\":\"4\"}],"
                       " \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    CHECK_EQ_INT(c.nwifi, RD_CFG_MAX_WIFI);
    /* a numeric password (unquoted) is an error, not silently empty */
    CHECK(parse("{\"wifi\": [{\"ssid\": \"a\", \"password\": 12345678}], \"server\": \"s\"}", &c, err,
                sizeof(err)) != 0);
}

/* Not WPA-valid, accepted without a word: a 1..7 character password, or 64 characters that
 * aren't hex. Whatever the driver then does, the owner learns of the typo only from "password
 * refused" at the next sync. (Characterisation: passes today.) */
static void weak_password_shapes_are_accepted(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"a\", \"password\": \"1234567\"}], \"server\": \"s\"}", &c, err,
                       sizeof(err)),
                 0);
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"a\", \"password\": "
                       "\"this-is-sixty-four-chars-long-but-not-hex-at-all-zzzzzzzzzzzzzzz\"}], \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    CHECK_EQ_INT((int)strlen(c.wifi[0].password), 64);
}

/* Both lists full: every network reaches the radio (RD_WIFI_MAX = 4 + 4); add puts the new
 * one first, so the newest saved network is tried before the file's. */
static void full_lists_fit_and_order(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\":\"F1\"},{\"ssid\":\"F2\"},{\"ssid\":\"F3\"},{\"ssid\":\"F4\"}],"
                       " \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX];
    memset(saved, 0, sizeof(saved));
    int ns = 0;
    const char *names[] = {"R1", "R2", "R3", "R4", "R5"};
    for (int i = 0; i < 5; i++) {
        rd_wifi_net_t x = net(names[i], "pw-pw-pw");
        ns = rd_wifilist_add(saved, ns, RD_WIFI_SAVED_MAX, &x);
    }
    CHECK_EQ_INT(ns, 4);
    rd_wifi_net_t all[RD_WIFI_MAX];
    const int n = radio_list(all, saved, ns, &c);
    CHECK_EQ_INT(n, 8);
    CHECK_EQ_STR(all[0].ssid, "R5");
    CHECK_EQ_STR(all[3].ssid, "R2");
    CHECK_EQ_STR(all[4].ssid, "F1");
}

#ifdef WITH_FAKE_DRIVER
#include "wifi_test.h"

static rd_wifi_net_t pwnet(const char *ssid)
{
    rd_wifi_net_t n = net(ssid, "");
    snprintf(n.password, sizeof(n.password), "pw%s", ssid);
    return n;
}

/* Settings > Wi-Fi > Forget "Office" while the radio is still on it (the 15 s linger after a
 * job, or a job that holds it): forget_chosen hands the radio a list without Office
 * (rd_app_apply_wifi -> rd_wifi_set_networks), yet the next job (a dictionary download, say)
 * goes over Office again: acquire() only checks that the link is up. */
static void was_bug_forgotten_network_left(void)
{
    static const char *const OH[] = {"Office", "Home"};
    fake_ap("Office", PW("Office"), -50, 6);
    fake_ap("Home", PW("Home"), -60, 1);
    wifi_setup(2, OH);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    rd_wifi_release();
    const rd_wifi_net_t h = pwnet("Home");
    rd_wifi_set_networks(&h, 1);
    fake_advance_ms(2000);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Home"); /* was still "Office" */
    rd_wifi_release();
}

/* Away from every saved network, automatic work backs off (5 min, doubling). The owner then
 * adds the café's network with "Save anyway" (or edits config.json and taps Retry, or
 * forgets a dead one): the list changed, but background pushes / pulls keep skipping the
 * radio until the old wait runs out. Only a successful rd_wifi_try or manual acquire clears
 * it. */
static void was_bug_new_network_list_clears_backoff(void)
{
    static const char *const H[] = {"Home"};
    wifi_setup(1, H);
    CHECK(!rd_wifi_acquire_auto(20000));
    fake_advance_ms(1000);
    fake_ap("Cafe", PW("Cafe"), -50, 6);
    const rd_wifi_net_t l[2] = {pwnet("Cafe"), pwnet("Home")};
    rd_wifi_set_networks(l, 2);
    const bool ok = rd_wifi_acquire_auto(20000);
    CHECK(ok); /* was "no saved Wi-Fi network answered; trying again in 5 min" */
    if (ok) rd_wifi_release();
}
#endif

int main(void)
{
    RUN(was_bug_newer_config_password_reaches_radio);
    RUN(reader_password_wins_over_file);
    RUN(forgotten_network_in_config_json_still_tried);
    RUN(was_bug_wifi_null_is_absent);
    RUN(ssid_and_password_edges);
    RUN(weak_password_shapes_are_accepted);
    RUN(full_lists_fit_and_order);
#ifdef WITH_FAKE_DRIVER
    int fails = check_failures ? 1 : 0;
    fails += wifi_run("was_bug_forgotten_network_left", was_bug_forgotten_network_left);
    fails += wifi_run("was_bug_new_network_list_clears_backoff", was_bug_new_network_list_clears_backoff);
    return fails;
#else
    CHECK_DONE();
#endif
}
