/* Control and inspection of the fake Wi-Fi driver and simulated clock (test/wifi).
 *
 * The model, in short:
 *   - Time is simulated (1 ms ticks). It runs only while rd_wifi.c waits (xEventGroupWaitBits,
 *     vTaskDelay, a blocking scan); the driver's events are delivered then, from the queue,
 *     as the driver's own task would deliver them.
 *   - esp_wifi_connect() scans for the configured SSID (all channels about 2 s; about 0.15 s
 *     when the config names the channel), then joins the strongest AP with that name:
 *     STA_CONNECTED +0.3 s, GOT_IP +0.7 s. No AP: DISCONNECTED NO_AP_FOUND after the scan.
 *     Wrong password: DISCONNECTED 4WAY_HANDSHAKE_TIMEOUT 1.5 s after the scan. A "silent" AP
 *     is heard by scans but never finishes joining (no event; only a timeout ends the try).
 *   - While a connect is in progress (scan or join, until its DISCONNECTED or GOT_IP), and
 *     for disconnect_settle_ms after esp_wifi_disconnect(): esp_wifi_connect() returns
 *     ESP_ERR_WIFI_CONN ("sta is connecting, return error"), esp_wifi_set_config() returns
 *     ESP_ERR_WIFI_STATE and leaves the config as it was, and scans fail.
 *   - esp_wifi_disconnect() while connecting or connected cancels the attempt and posts
 *     DISCONNECTED ASSOC_LEAVE ~30 ms later (asynchronously). While idle it posts nothing
 *     unless fake.idle_disconnect_event is set.
 *   - esp_wifi_stop() posts DISCONNECTED ASSOC_LEAVE if it was connecting or connected. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FAKE_MAX_APS 16
#define FAKE_MAX_LOG 64

typedef struct {
    bool idle_disconnect_event; /* esp_wifi_disconnect() while idle still posts ASSOC_LEAVE */
    int disconnect_settle_ms;   /* busy after esp_wifi_disconnect() (default 100) */
    int scan_all_ms;            /* esp_wifi_scan_start / connect without channel (default 2000) */
    int scan_chan_ms;           /* connect scan with the channel given (default 150) */
    bool start_fails;           /* esp_wifi_start() returns ESP_FAIL */
    bool sntp_fails;
} fake_knobs_t;
extern fake_knobs_t fake;

void fake_reset(void);
/* An AP in range. Returns its index. */
int fake_ap(const char *ssid, const char *password, int rssi, int channel);
void fake_ap_hidden(const char *ssid, bool hidden); /* left out of scan results */
void fake_ap_silent(const char *ssid, bool silent); /* heard, never completes a join */
void fake_ap_no_dhcp(const char *ssid, bool no_dhcp); /* joins, never gets an address */
void fake_ap_remove(const char *ssid);              /* out of range from now on */
/* Joining this AP ends with DISCONNECTED <reason> 300 ms after the connect scan (0: off),
 * e.g. 210/211 for a security mismatch, 205 CONNECTION_FAIL. (test_wifi_core) */
void fake_ap_fail_reason(const char *ssid, int reason);
/* The link to the AP drops (beacon timeout), as when walking out of range mid-download. */
void fake_drop_link(void);

/* Run fn as another task (the UI task) at that time, while rd_wifi.c waits. Inside fn a lock
 * the test's own task holds can't be taken with no wait; a wait for it is counted. */
void fake_other_task_at(int at_ms_from_now, void (*fn)(void));
int fake_would_block(void); /* waits the other task would have spent blocked on a held lock */

int64_t fake_now_ms(void);
void fake_advance_ms(int ms); /* delivers due events */

/* What happened. */
const char *fake_joined_ssid(void); /* "" unless connected with an address */
bool fake_radio_started(void);
int fake_pm_held(void);             /* PM locks currently held (all handles) */
int fake_connect_calls(void);       /* esp_wifi_connect() calls that started a connect */
int fake_connect_refused(void);     /* esp_wifi_connect() calls refused (busy, not started) */
int fake_set_config_refused(void);
int fake_scans(void);               /* esp_wifi_scan_start() calls that ran */
int fake_sntp_inits(void);
int fake_ps_mode(void);             /* last esp_wifi_set_ps() (WIFI_PS_NONE at reset) */
/* SSIDs esp_wifi_connect() started a connect for, in order (NULL past the end). */
const char *fake_connect_log(int i);
