/* config.json parsing and the password strip after the first login. */
#include <stdlib.h>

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
    expect_error("{\"server\": \"s\", \"username\": \"u\"}", "\"wifi\" is missing");
    expect_error("{\"wifi\": [], \"server\": \"s\", \"username\": \"u\"}", "\"wifi\" is missing");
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
    RUN(strips_only_the_server_password);
    CHECK_DONE();
}
