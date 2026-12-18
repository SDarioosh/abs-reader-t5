/* config.json parsing and the password strip after the first login. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "rd_config.h"

static const char *FULL =
    "{\n"
    "  \"wifi\": [ {\"ssid\": \"Home\", \"password\": \"wifi-pw-1\"},\n"
    "            {\"ssid\": \"Phone\", \"password\": \"\"} ],\n"
    "  \"server\": \"https://abs.example.com/abs\",\n"
    "  \"username\": \"reader\",\n"
    "  \"password\": \"server-pw\",\n"
    "  \"keep_password\": false,\n"
    "  \"headers\": {\"CF-Access-Client-Id\": \"id-1\", \"CF-Access-Client-Secret\": \"sec\"},\n"
    "  \"timezone\": \"EST5EDT,M3.2.0,M11.1.0\",\n"
    "  \"library\": \"Books\"\n"
    "}\n";

static void parses_full_example(void)
{
    rd_config_t c;
    char err[128];
    CHECK_EQ_INT(rd_config_parse(FULL, &c, err, sizeof(err)), 0);
    CHECK_EQ_STR(err, "");
    CHECK_EQ_INT(c.nwifi, 2);
    CHECK_EQ_STR(c.wifi[0].ssid, "Home");
    CHECK_EQ_STR(c.wifi[0].password, "wifi-pw-1");
    CHECK_EQ_STR(c.wifi[1].ssid, "Phone");
    CHECK_EQ_STR(c.wifi[1].password, "");
    CHECK_EQ_STR(c.server, "https://abs.example.com/abs");
    CHECK_EQ_STR(c.username, "reader");
    CHECK_EQ_STR(c.password, "server-pw");
    CHECK(!c.keep_password);
    CHECK_EQ_INT(c.nheaders, 2);
    CHECK_EQ_STR(c.header_name[1], "CF-Access-Client-Secret");
    CHECK_EQ_STR(c.header_value[1], "sec");
    CHECK_EQ_STR(c.timezone, "EST5EDT,M3.2.0,M11.1.0");
    CHECK_EQ_STR(c.library, "Books");
    CHECK(!c.console); /* the USB console is off unless asked for */
}

static void minimal_and_single_wifi_object(void)
{
    rd_config_t c;
    char err[128];
    const char *j = "{\"wifi\": {\"ssid\": \"Solo\"}, \"server\": \"abs.lan:13378\", \"username\": \"u\","
                    " \"keep_password\": true}";
    CHECK_EQ_INT(rd_config_parse(j, &c, err, sizeof(err)), 0);
    CHECK_EQ_INT(c.nwifi, 1);
    CHECK_EQ_STR(c.wifi[0].ssid, "Solo");
    CHECK_EQ_STR(c.password, ""); /* already stripped after the first login */
    CHECK(c.keep_password);
    CHECK_EQ_INT(c.nheaders, 0);
    CHECK_EQ_STR(c.timezone, "");
    CHECK_EQ_STR(c.update_url, ""); /* no updates unless asked for */

    /* Without "keep_password" the password stays (a lost session signs in again by itself). */
    const char *k = "{\"wifi\": {\"ssid\": \"Solo\"}, \"server\": \"s\", \"username\": \"u\", \"password\": \"p\"}";
    CHECK_EQ_INT(rd_config_parse(k, &c, err, sizeof(err)), 0);
    CHECK(c.keep_password);
    const char *n = "{\"wifi\": {\"ssid\": \"Solo\"}, \"server\": \"s\", \"username\": \"u\", \"keep_password\": null}";
    CHECK_EQ_INT(rd_config_parse(n, &c, err, sizeof(err)), 0);
    CHECK(c.keep_password);

    /* "console": true starts the USB console; anything but a boolean is a mistake */
    const char *con = "{\"wifi\": {\"ssid\": \"S\"}, \"server\": \"s\", \"username\": \"u\", \"console\": true}";
    CHECK_EQ_INT(rd_config_parse(con, &c, err, sizeof(err)), 0);
    CHECK(c.console);
    const char *bad = "{\"wifi\": {\"ssid\": \"S\"}, \"server\": \"s\", \"username\": \"u\", \"console\": \"yes\"}";
    CHECK_EQ_INT(rd_config_parse(bad, &c, err, sizeof(err)), -1);
    CHECK_CONTAINS(err, "\"console\" must be true or false");

    /* "update_url": where Status > Update looks; blank counts as absent */
    const char *up = "{\"wifi\": {\"ssid\": \"S\"}, \"server\": \"s\", \"username\": \"u\","
                     " \"update_url\": \"https://files.example.com/abs-reader.bin\"}";
    CHECK_EQ_INT(rd_config_parse(up, &c, err, sizeof(err)), 0);
    CHECK_EQ_STR(c.update_url, "https://files.example.com/abs-reader.bin");
    const char *blank = "{\"wifi\": {\"ssid\": \"S\"}, \"server\": \"s\", \"username\": \"u\", \"update_url\": \" \"}";
    CHECK_EQ_INT(rd_config_parse(blank, &c, err, sizeof(err)), 0);
    CHECK_EQ_STR(c.update_url, "");
}

static void expect_error(const char *json, const char *needle)
{
    rd_config_t c;
    char err[128] = "";
    CHECK_EQ_INT(rd_config_parse(json, &c, err, sizeof(err)), -1);
    CHECK_CONTAINS(err, "config.json: ");
    CHECK_CONTAINS(err, needle);
    CHECK_EQ_STR(c.password, ""); /* nothing half-parsed left behind */
}

static void reports_errors(void)
{
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"username\": \"u\", \"password\": \"p\"}", "\"server\" is missing");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": \"s\"}", "\"username\" is missing");
    expect_error("{\"wifi\": [{\"password\": \"x\"}], \"server\": \"s\", \"username\": \"u\"}", "no \"ssid\"");
    expect_error("{\"wifi\": [{\"ssid\":\"1\"},{\"ssid\":\"2\"},{\"ssid\":\"3\"},{\"ssid\":\"4\"},{\"ssid\":\"5\"}],"
                 " \"server\": \"s\", \"username\": \"u\"}", "at most 4");
    expect_error("{\n\"wifi\": [{\"ssid\": \"a\"}]\n\"server\": \"s\"}", "near line 3");
    expect_error("[1, 2]", "must be a JSON object");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": 5, \"username\": \"u\"}", "\"server\" must be a string");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": \"s\", \"username\": \"u\", \"keep_password\": \"yes\"}",
                 "keep_password");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": \"s\", \"username\": \"u\","
                 " \"headers\": {\"X-A\": \"ok\\r\\nEvil: 1\"}}", "invalid characters");
    expect_error("{\"wifi\": [{\"ssid\": \"0123456789012345678901234567890123\"}], \"server\": \"s\", \"username\": \"u\"}",
                 "too long");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": \"s\", \"username\": \"u\","
                 " \"headers\": {\"A\":\"1\",\"B\":\"2\",\"C\":\"3\",\"D\":\"4\",\"E\":\"5\"}}", "at most 4");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": \"s\", \"username\": \"u\","
                 " \"update_url\": \"files.example.com/fw.bin\"}", "\"update_url\" must start with https://");
    expect_error("{\"wifi\": [{\"ssid\": \"a\"}], \"server\": \"s\", \"username\": \"u\", \"update_url\": 1}",
                 "\"update_url\" must be a string");
    rd_config_t c;
    CHECK_EQ_INT(rd_config_parse(NULL, &c, NULL, 0), -1); /* no err buffer is fine */
}

/* Networks can be added on the reader (Settings > Wi-Fi), so config.json needn't name any. */
static void wifi_is_optional(void)
{
    rd_config_t c;
    char err[128] = "";
    CHECK_EQ_INT(rd_config_parse("{\"server\": \"s\", \"username\": \"u\"}", &c, err, sizeof(err)), 0);
    CHECK_EQ_INT(c.nwifi, 0);
    CHECK_EQ_INT(rd_config_parse("{\"wifi\": [], \"server\": \"s\", \"username\": \"u\"}", &c, err, sizeof(err)), 0);
    CHECK_EQ_INT(c.nwifi, 0);
}

static rd_wifi_net_t net(const char *ssid, const char *pw)
{
    rd_wifi_net_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.ssid, sizeof(n.ssid), "%s", ssid);
    snprintf(n.password, sizeof(n.password), "%s", pw);
    return n;
}

static void wifi_lists(void)
{
    rd_wifi_net_t l[RD_WIFI_SAVED_MAX];
    memset(l, 0, sizeof(l));
    int n = 0;
    rd_wifi_net_t a = net("A", "pa"), b = net("B", "pb"), c = net("C", "pc"), d = net("D", "pd"),
                  e = net("E", "pe");
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &a);
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &b);
    CHECK_EQ_INT(n, 2);
    CHECK_EQ_STR(l[0].ssid, "B"); /* newest first: tried first */
    CHECK_EQ_STR(l[1].ssid, "A");
    /* the same name again replaces it (a new password) and moves it to the front */
    rd_wifi_net_t a2 = net("A", "new");
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &a2);
    CHECK_EQ_INT(n, 2);
    CHECK_EQ_STR(l[0].ssid, "A");
    CHECK_EQ_STR(l[0].password, "new");
    CHECK_EQ_STR(l[1].ssid, "B");
    /* full: the oldest goes */
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &c);
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &d);
    CHECK_EQ_INT(n, 4);
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &e);
    CHECK_EQ_INT(n, 4);
    CHECK_EQ_STR(l[0].ssid, "E");
    CHECK_EQ_STR(l[3].ssid, "A"); /* B, the oldest, is gone */
    /* a full list replacing the oldest entry by name keeps four */
    rd_wifi_net_t a3 = net("A", "again");
    n = rd_wifilist_add(l, n, RD_WIFI_SAVED_MAX, &a3);
    CHECK_EQ_INT(n, 4);
    CHECK_EQ_STR(l[0].ssid, "A");
    CHECK_EQ_STR(l[1].ssid, "E");
    CHECK_EQ_STR(l[3].ssid, "C");

    n = rd_wifilist_remove(l, n, "E");
    CHECK_EQ_INT(n, 3);
    CHECK_EQ_STR(l[0].ssid, "A");
    CHECK_EQ_STR(l[1].ssid, "D");
    CHECK_EQ_STR(l[2].ssid, "C");
    CHECK_EQ_STR(l[3].password, ""); /* nothing left behind */
    CHECK_EQ_INT(rd_wifilist_remove(l, n, "nope"), 3);

    /* merge: the saved ones first, config.json's after, a name once (the saved one wins) */
    rd_wifi_net_t cfg[2] = {net("C", "from-config"), net("Home", "h")};
    rd_wifi_net_t all[RD_WIFI_MAX];
    const int m = rd_wifilist_merge(all, RD_WIFI_MAX, l, n, cfg, 2);
    CHECK_EQ_INT(m, 4);
    CHECK_EQ_STR(all[2].ssid, "C");
    CHECK_EQ_STR(all[2].password, "pc");
    CHECK_EQ_STR(all[3].ssid, "Home");
    CHECK_EQ_INT(rd_wifilist_merge(all, 2, l, n, cfg, 2), 2); /* limited by max */
    CHECK_EQ_INT(rd_wifilist_merge(all, RD_WIFI_MAX, NULL, 0, cfg, 2), 2);
    CHECK_EQ_INT(rd_wifilist_merge(all, RD_WIFI_MAX, NULL, 0, NULL, 0), 0);
}

static void strips_only_the_server_password(void)
{
    char *out = rd_config_strip_password(FULL);
    CHECK(out != NULL);
    rd_config_t c;
    char err[128];
    CHECK_EQ_INT(rd_config_parse(out, &c, err, sizeof(err)), 0);
    CHECK_EQ_STR(c.password, "");
    CHECK_EQ_STR(c.wifi[0].password, "wifi-pw-1"); /* the Wi-Fi password stays */
    CHECK_EQ_STR(c.server, "https://abs.example.com/abs");
    CHECK_EQ_INT(c.nheaders, 2);
    CHECK(strstr(out, "server-pw") == NULL);
    /* Key order kept: server before username before keep_password. */
    const char *s = strstr(out, "\"server\""), *u = strstr(out, "\"username\""), *k = strstr(out, "\"keep_password\"");
    CHECK(s && u && k && s < u && u < k);
    free(out);

    CHECK(rd_config_strip_password("{not json") == NULL);
    CHECK(rd_config_strip_password("[]") == NULL);
    out = rd_config_strip_password("{\"server\":\"s\"}"); /* nothing to strip */
    CHECK_CONTAINS(out, "\"server\"");
    free(out);
}

int main(void)
{
    RUN(parses_full_example);
    RUN(minimal_and_single_wifi_object);
    RUN(reports_errors);
    RUN(wifi_is_optional);
    RUN(wifi_lists);
    RUN(strips_only_the_server_password);
    CHECK_DONE();
}
