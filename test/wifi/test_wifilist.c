/* The list of networks around the radio: config.json's "wifi" (rd_config_parse), the reader's
 * own list (rd_wifilist_add / rd_wifilist_remove, as rd_app_save_wifi / rd_app_forget_wifi use
 * them on the NVS copy), config.json's networks forgotten on the reader (rd_wifilist_hide) and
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

/* What rd_app_forget_wifi does: drop the reader's entry, and leave config.json's entries of
 * that name out (rd_wifilist_hide); rd_app_wifi_networks then merges what is left. */
static int forget(rd_wifi_net_t *saved, int ns, rd_wifi_net_t *hidden, int *nh, const rd_config_t *c,
                  const char *ssid)
{
    ns = rd_wifilist_remove(saved, ns, ssid);
    *nh = rd_wifilist_hide(hidden, *nh, RD_CFG_MAX_WIFI, c->wifi, c->nwifi, ssid);
    return ns;
}

static int radio_list_hidden(rd_wifi_net_t *out, const rd_wifi_net_t *saved, int ns, const rd_config_t *c,
                             const rd_wifi_net_t *hidden, int nh)
{
    rd_wifi_net_t cfg[RD_CFG_MAX_WIFI];
    const int nc = rd_wifilist_drop_hidden(cfg, c->wifi, c->nwifi, hidden, nh);
    return rd_wifilist_merge(out, RD_WIFI_MAX, saved, ns, cfg, nc);
}

/* Settings > Wi-Fi > tap "Home" > Forget, when config.json names it too: the radio was handed
 * it again right after, from the file, and the list showed it back as "config.json". The
 * file's own networks couldn't be forgotten at all ("edit the file to change it"). Now both
 * are left out on this reader; the file isn't touched. */
static void was_bug_forgotten_network_in_config_json_still_tried(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"Home\", \"password\": \"f\"},"
                       " {\"ssid\": \"Office\", \"password\": \"o\"}], \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX] = {net("Home", "r"), net("Cafe", "c")};
    rd_wifi_net_t hidden[RD_CFG_MAX_WIFI];
    memset(hidden, 0, sizeof(hidden));
    int nh = 0;
    int ns = forget(saved, 2, hidden, &nh, &c, "Home");
    CHECK_EQ_INT(ns, 1);
    CHECK_EQ_INT(nh, 1);
    rd_wifi_net_t all[RD_WIFI_MAX];
    int n = radio_list_hidden(all, saved, ns, &c, hidden, nh);
    CHECK(!radio_has_ssid(all, n, "Home")); /* was tried with the file's password */
    CHECK(radio_has_ssid(all, n, "Office"));
    /* a network only the file names */
    ns = forget(saved, ns, hidden, &nh, &c, "Office");
    CHECK_EQ_INT(nh, 2);
    n = radio_list_hidden(all, saved, ns, &c, hidden, nh);
    CHECK_EQ_INT(n, 1);
    CHECK_EQ_STR(all[0].ssid, "Cafe");
    CHECK_EQ_STR(c.wifi[0].ssid, "Home"); /* the file's list is as it was */
}

/* Added again on the reader: the file's entry of that name counts again. An entry the owner
 * changes in the file (the router's new password) is a new network: it comes back. Entries
 * the file no longer names are dropped from the hidden list at the next forget. */
static void hidden_config_network_comes_back(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"Home\", \"password\": \"f\"},"
                       " {\"ssid\": \"Office\", \"password\": \"o\"}], \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX];
    memset(saved, 0, sizeof(saved));
    rd_wifi_net_t hidden[RD_CFG_MAX_WIFI];
    memset(hidden, 0, sizeof(hidden));
    int nh = 0;
    int ns = forget(saved, 0, hidden, &nh, &c, "Home");
    ns = forget(saved, ns, hidden, &nh, &c, "Office");
    CHECK_EQ_INT(nh, 2);
    /* Settings > Wi-Fi > Add "Office" (rd_app_save_wifi) */
    const rd_wifi_net_t o = net("Office", "o");
    ns = rd_wifilist_add(saved, ns, RD_WIFI_SAVED_MAX, &o);
    nh = rd_wifilist_unhide(hidden, nh, "Office");
    CHECK_EQ_INT(nh, 1);
    rd_wifi_net_t all[RD_WIFI_MAX];
    int n = radio_list_hidden(all, saved, ns, &c, hidden, nh);
    CHECK_EQ_INT(n, 1);
    CHECK_EQ_STR(all[0].ssid, "Office");
    /* the owner puts Home's new password in the file */
    rd_config_t c2;
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\": \"Home\", \"password\": \"new\"},"
                       " {\"ssid\": \"Office\", \"password\": \"o\"}], \"server\": \"s\"}",
                       &c2, err, sizeof(err)),
                 0);
    n = radio_list_hidden(all, saved, ns, &c2, hidden, nh);
    CHECK(radio_tries(all, n, "Home", "new"));
    /* forgetting another prunes the stale Home/f entry */
    ns = forget(saved, ns, hidden, &nh, &c2, "Office");
    CHECK_EQ_INT(nh, 1);
    CHECK_EQ_STR(hidden[0].password, "o");
}

/* The file names one network twice (two passwords): forget leaves both out, a full file fits
 * the hidden list, and unhide takes out every entry of the name. */
static void hide_edges(void)
{
    rd_config_t c;
    char err[160];
    CHECK_EQ_INT(parse("{\"wifi\": [{\"ssid\":\"A\",\"password\":\"1\"},{\"ssid\":\"A\",\"password\":\"2\"},"
                       "{\"ssid\":\"B\"},{\"ssid\":\"C\"}], \"server\": \"s\"}",
                       &c, err, sizeof(err)),
                 0);
    rd_wifi_net_t hidden[RD_CFG_MAX_WIFI];
    memset(hidden, 0, sizeof(hidden));
    int nh = rd_wifilist_hide(hidden, 0, RD_CFG_MAX_WIFI, c.wifi, c.nwifi, "A");
    CHECK_EQ_INT(nh, 2);
    nh = rd_wifilist_hide(hidden, nh, RD_CFG_MAX_WIFI, c.wifi, c.nwifi, "B");
    nh = rd_wifilist_hide(hidden, nh, RD_CFG_MAX_WIFI, c.wifi, c.nwifi, "C");
    nh = rd_wifilist_hide(hidden, nh, RD_CFG_MAX_WIFI, c.wifi, c.nwifi, "C"); /* twice */
    CHECK_EQ_INT(nh, 4);
    rd_wifi_net_t left[RD_CFG_MAX_WIFI];
    CHECK_EQ_INT(rd_wifilist_drop_hidden(left, c.wifi, c.nwifi, hidden, nh), 0);
    nh = rd_wifilist_unhide(hidden, nh, "A");
    CHECK_EQ_INT(nh, 2);
    CHECK_EQ_INT(rd_wifilist_drop_hidden(left, c.wifi, c.nwifi, hidden, nh), 2);
    CHECK_EQ_STR(left[1].password, "2");
    /* a name the file doesn't have hides nothing */
    nh = rd_wifilist_hide(hidden, nh, RD_CFG_MAX_WIFI, c.wifi, c.nwifi, "Z");
    CHECK_EQ_INT(nh, 2);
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

/* Settings > Wi-Fi > Add "Cafe": rd_wifi_try joins it (not saved yet, so off the list), then
 * the save hands the radio [Cafe, Home]. The next job must stay on the network just saved:
 * rd_wifi_set_networks only ever set the "joined to a network that isn't saved" mark and
 * never cleared it, so the next acquire left Cafe ("not a saved network") for Home, and
 * away from home found nothing at all. */
static void was_bug_saved_trial_network_is_left(void)
{
    static const char *const H[] = {"Home"};
    fake_ap("Home", PW("Home"), -40, 1);
    fake_ap("Cafe", PW("Cafe"), -60, 6);
    wifi_setup(1, H);
    const rd_wifi_net_t c = pwnet("Cafe");
    CHECK(rd_wifi_try(&c, 15000));
    CHECK_EQ_STR(fake_joined_ssid(), "Cafe");
    const int calls = fake_connect_calls();
    const rd_wifi_net_t l[2] = {pwnet("Cafe"), pwnet("Home")};
    rd_wifi_set_networks(l, 2);
    fake_advance_ms(1000);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Cafe");   /* was "Home" */
    CHECK_EQ_INT(fake_connect_calls(), calls); /* no leave and rejoin */
    rd_wifi_release();
}

/* Forget "Office" while a job holds the link (a long dictionary download): the link stays
 * for that job, right. But when it drops under the job, the driver rejoined the forgotten
 * network, since it rejoins by name, not from the list. */
static void was_bug_forgotten_network_rejoined_while_held(void)
{
    static const char *const OH[] = {"Office", "Home"};
    fake_ap("Office", PW("Office"), -50, 6);
    fake_ap("Home", PW("Home"), -60, 1);
    wifi_setup(2, OH);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Office");
    const rd_wifi_net_t h = pwnet("Home");
    rd_wifi_set_networks(&h, 1); /* forget Office */
    const int calls = fake_connect_calls();
    fake_drop_link();
    fake_advance_ms(8000);
    CHECK_EQ_INT(fake_connect_calls(), calls); /* was: rejoined "Office" */
    CHECK(strcmp(fake_joined_ssid(), "Office") != 0);
    rd_wifi_release();
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
}

/* The UI task saves or forgets while the network task is in the middle of a join (a sync,
 * a scan, a trial: up to 20 s). rd_wifi_set_networks waited for the radio's lock that whole
 * time, so the Settings screen froze on "Saved" / "Forgot", and the list reached the radio
 * only after the join. Now the list waits for the lock instead of the screen, and is in use
 * as soon as the join ends. */
static void ui_forgets_office(void)
{
    const rd_wifi_net_t h = pwnet("Home");
    rd_wifi_set_networks(&h, 1);
}

static void was_bug_list_change_blocks_ui_during_join(void)
{
    static const char *const OH[] = {"Office", "Home"};
    fake_ap("Office", PW("Office"), -50, 6);
    fake_ap("Home", PW("Home"), -60, 1);
    wifi_setup(2, OH);
    fake_other_task_at(500, ui_forgets_office); /* mid-join */
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_INT(fake_would_block(), 0); /* was 1: the UI task waited for the join */
    rd_wifi_release();
    fake_advance_ms(1000);
    CHECK(rd_wifi_acquire(20000)); /* the forget is in use: off Office */
    CHECK_EQ_STR(fake_joined_ssid(), "Home");
    rd_wifi_release();
}

/* Save during a trial's join: the list waits for the trial; the trial network, on the new
 * list, is kept. */
static void ui_saves_cafe(void)
{
    const rd_wifi_net_t l[2] = {pwnet("Cafe"), pwnet("Home")};
    rd_wifi_set_networks(l, 2);
}

static void was_bug_save_during_trial_blocks_ui(void)
{
    static const char *const H[] = {"Home"};
    fake_ap("Cafe", PW("Cafe"), -50, 6); /* Home out of range */
    wifi_setup(1, H);
    fake_other_task_at(300, ui_saves_cafe);
    const rd_wifi_net_t c = pwnet("Cafe");
    CHECK(rd_wifi_try(&c, 15000));
    CHECK_EQ_INT(fake_would_block(), 0);
    fake_advance_ms(1000);
    CHECK(rd_wifi_acquire(20000));
    CHECK_EQ_STR(fake_joined_ssid(), "Cafe");
    rd_wifi_release();
}
#endif

int main(void)
{
    RUN(was_bug_newer_config_password_reaches_radio);
    RUN(reader_password_wins_over_file);
    RUN(was_bug_forgotten_network_in_config_json_still_tried);
    RUN(hidden_config_network_comes_back);
    RUN(hide_edges);
    RUN(was_bug_wifi_null_is_absent);
    RUN(ssid_and_password_edges);
    RUN(weak_password_shapes_are_accepted);
    RUN(full_lists_fit_and_order);
#ifdef WITH_FAKE_DRIVER
    int fails = check_failures ? 1 : 0;
    fails += wifi_run("was_bug_forgotten_network_left", was_bug_forgotten_network_left);
    fails += wifi_run("was_bug_new_network_list_clears_backoff", was_bug_new_network_list_clears_backoff);
    fails += wifi_run("was_bug_saved_trial_network_is_left", was_bug_saved_trial_network_is_left);
    fails += wifi_run("was_bug_forgotten_network_rejoined_while_held",
                      was_bug_forgotten_network_rejoined_while_held);
    fails += wifi_run("was_bug_list_change_blocks_ui_during_join",
                      was_bug_list_change_blocks_ui_during_join);
    fails += wifi_run("was_bug_save_during_trial_blocks_ui", was_bug_save_during_trial_blocks_ui);
    return fails;
#else
    CHECK_DONE();
#endif
}
