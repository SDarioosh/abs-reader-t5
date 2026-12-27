/* /sdcard/abs-reader/config.json: what the owner writes on the SD card (README "Setup").
 *
 * {
 *   "wifi": [ {"ssid": "Home", "password": "..."} ],      optional, 1-4 networks, tried in order
 *                                                          (Settings > Wi-Fi on the reader adds more)
 *   "server": "https://abs.example.com",                  ABS URL (sub-path ok)
 *                                                          (no username or password: the reader's API key
 *                                                          is set over the USB console, kept in NVS only)
 *   "headers": {"CF-Access-Client-Id": "..."},             optional, max 4
 *   "timezone": "EST5EDT,M3.2.0,M11.1.0",                  optional POSIX TZ for the clock
 *   "library": "Books",                                    optional; no longer used (Search looks in every book library)
 *   "console": false,                                      optional: true starts the USB console
 *   "update_url": "https://host/abs-reader.bin"            optional: where Status > Update looks
 * }
 * Pure (cJSON); host-tested. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_CFG_MAX_WIFI 4
#define RD_CFG_MAX_HEADERS 4
/* Networks added on the reader itself (Settings > Wi-Fi), kept in NVS. */
#define RD_WIFI_SAVED_MAX 4
/* What the radio tries: the saved ones first, then config.json's. */
#define RD_WIFI_MAX (RD_WIFI_SAVED_MAX + RD_CFG_MAX_WIFI)

typedef struct {
    char ssid[33];
    char password[65];
} rd_wifi_net_t;

/* Lists of networks (pure, host-tested). Newest first: add puts net at the front, replacing
 * an entry with the same ssid, and drops the oldest when the list is full (max). Returns the
 * new count. */
int rd_wifilist_add(rd_wifi_net_t *list, int n, int max, const rd_wifi_net_t *net);
/* Removes the entry with this ssid; returns the new count (n when there was none). */
int rd_wifilist_remove(rd_wifi_net_t *list, int n, const char *ssid);
/* config.json's networks forgotten on the reader (Settings > Wi-Fi > Forget), kept in NVS as
 * name and password: the file stays as the owner wrote it, and an entry they change in it (a
 * new password) is a new network that comes back.
 * drop: the networks of cfg not in hidden, in order; returns how many (out may be cfg).
 * hide: hidden rebuilt as its entries still in cfg plus cfg's entries named ssid; returns the
 * count (at most max). unhide: hidden without any entry named ssid (added again). */
int rd_wifilist_drop_hidden(rd_wifi_net_t *out, const rd_wifi_net_t *cfg, int ncfg,
                            const rd_wifi_net_t *hidden, int nhidden);
int rd_wifilist_hide(rd_wifi_net_t *hidden, int nhidden, int max, const rd_wifi_net_t *cfg, int ncfg,
                     const char *ssid);
int rd_wifilist_unhide(rd_wifi_net_t *hidden, int nhidden, const char *ssid);
/* first, then those of `then` whose ssid isn't in first, at most max; returns the count. */
int rd_wifilist_merge(rd_wifi_net_t *out, int max, const rd_wifi_net_t *first, int nfirst,
                      const rd_wifi_net_t *then, int nthen);

typedef struct {
    rd_wifi_net_t wifi[RD_CFG_MAX_WIFI];
    int nwifi;
    char server[256];
    char header_name[RD_CFG_MAX_HEADERS][64];
    char header_value[RD_CFG_MAX_HEADERS][256];
    int nheaders;
    char timezone[64];
    char library[96];
    bool console; /* the USB serial console (commands that drive the reader): off unless true */
    char update_url[256]; /* firmware image for Status > Update; "" = the latest GitHub release */
} rd_config_t;

/* Parse config JSON text. Returns 0, or -1 with a one-line reason in err (shown on the
 * setup screen, e.g. "config.json: \"server\" is missing"). */
int rd_config_parse(const char *json, rd_config_t *out, char *err, size_t err_len);

#ifdef __cplusplus
}
#endif
