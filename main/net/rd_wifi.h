/* Wi-Fi station on demand (docs/DESIGN.md "Sync with Audiobookshelf"): switched on only
 * for server work (sign-in, lists, downloads, sync) and off again after RD_WIFI_IDLE_MS
 * without any, so reading stays on battery. The networks come from config.json and the
 * reader's own list; each connection scans first and joins the saved networks it heard,
 * strongest first (rd_wifi.c plan_locked). The first connection starts SNTP; each time it sets the clock the
 * PCF8563 RTC is set too, so the clock survives deep sleep and power-off.
 *
 * Only the network task (app/rd_net.c) calls acquire/release/poll; state and the
 * description are safe from any task. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rd_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 15 s keeps back-to-back jobs (library, then a book, then its download) on one
 * connection without leaving the radio up long after the last one. */
#define RD_WIFI_IDLE_MS 15000

typedef enum {
    RD_WIFI_OFF,
    RD_WIFI_CONNECTING,
    RD_WIFI_UP,
} rd_wifi_state_t;

/* netif, default event loop and the Wi-Fi driver (radio stays off). Once, at boot. */
void rd_wifi_init(void);
/* The networks to try (copied; at most RD_WIFI_MAX). */
void rd_wifi_set_networks(const rd_wifi_net_t *nets, int n);

/* A network the radio heard (Settings > Wi-Fi > Add a network). */
typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open; /* no password */
} rd_wifi_ap_t;
#define RD_WIFI_SCAN_MAX 12
/* Look for networks (the radio comes on if needed and goes off RD_WIFI_IDLE_MS later; takes
 * a few seconds). Fills out with the strongest max, each name once, hidden ones left out.
 * Returns how many, or -1 (rd_wifi_last_error() says why). Network task only. */
int rd_wifi_scan(rd_wifi_ap_t *out, int max);
/* Join this network now, whatever the list holds: true = it answered and gave an address
 * (the radio then stays up for the idle time, like after rd_wifi_acquire). On false,
 * rd_wifi_last_error() says why. Network task only. */
bool rd_wifi_try(const rd_wifi_net_t *net, int timeout_ms);

/* Connect if needed (each network in order, within timeout_ms in all) and hold the radio
 * and the CPU clock up until rd_wifi_release(). Returns false when no network answered;
 * rd_wifi_last_error() says why. Nested calls count. */
bool rd_wifi_acquire(int timeout_ms);
/* The same for work the reader does by itself (background pushes, the pull when a book
 * opens, library covers): after tries that joined nothing it returns false at once for a
 * while, without the radio (rd_wifi_backoff.h). A failed try of either kind switches the
 * radio off at once instead of leaving it searching for RD_WIFI_IDLE_MS. */
bool rd_wifi_acquire_auto(int timeout_ms);
void rd_wifi_release(void);
/* The network task calls this when idle: radio off once nothing held it for
 * RD_WIFI_IDLE_MS. */
void rd_wifi_poll_idle(void);
/* How long the network task may wait for a job before rd_wifi_poll_idle() has work: the
 * rest of the linger while the radio is on, RD_WIFI_IDLE_MS while it is off (then nothing
 * is due; the wait only bounds a stale answer). Any task. */
int rd_wifi_idle_wait_ms(void);
/* Radio off now (deep sleep). */
void rd_wifi_stop(void);

rd_wifi_state_t rd_wifi_state(void);
/* "Home, 192.168.1.23, -61 dBm" / "off" / "connecting to Home". */
void rd_wifi_describe(char *out, size_t len);
const char *rd_wifi_last_error(void);
/* SNTP has set the clock at least once since boot. */
bool rd_wifi_time_synced(void);

#ifdef __cplusplus
}
#endif
