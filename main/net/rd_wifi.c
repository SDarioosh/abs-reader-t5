#include "rd_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "rd_board.h"
#include "rd_time.h"
#include "rd_wifi_backoff.h"

static const char *TAG = "wifi";

#define BIT_GOT_IP BIT0
#define BIT_FAILED BIT1
/* One network gets at most this long before the next is tried. */
#define PER_NET_MS 12000

static rd_wifi_net_t s_nets[RD_WIFI_MAX];
static int s_nnets;
static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_ev;
static esp_netif_t *s_netif;
static bool s_inited, s_started, s_sntp;
static volatile rd_wifi_state_t s_state = RD_WIFI_OFF;
static int s_holders;
static int64_t s_idle_since_ms;
static char s_ssid[33];
static char s_err[160] = "";
static volatile bool s_synced;
static int s_last_reason;
static rd_wifi_backoff_t s_backoff; /* automatic work after failed tries (lock held) */
/* Server work holds the CPU at full speed and out of light sleep: downloads and TLS
 * handshakes are CPU-bound, and automatic light sleep between packets slows them down. */
static esp_pm_lock_handle_t s_pm_cpu, s_pm_nosleep;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        s_last_reason = d ? d->reason : 0;
        xEventGroupClearBits(s_ev, BIT_GOT_IP);
        xEventGroupSetBits(s_ev, BIT_FAILED);
        if (s_state == RD_WIFI_UP) {
            s_state = RD_WIFI_CONNECTING; /* the next acquire reconnects */
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
    }
}

static void on_time_sync(struct timeval *tv)
{
    s_synced = true;
    /* Keep the RTC right: the clock comes back from it after deep sleep. */
    if (rd_time_is_plausible(tv->tv_sec)) {
        t5_rtc_set(tv->tv_sec);
    }
    ESP_LOGI(TAG, "SNTP: clock set");
}

/* A failure here leaves Wi-Fi off for this boot (rd_wifi_acquire says why) instead of
 * aborting: the books already on the card can still be read. */
static void init_failed(const char *step, esp_err_t err)
{
    snprintf(s_err, sizeof(s_err), "Wi-Fi didn't start (%s: %s); restart the reader to try again",
             step, esp_err_to_name(err));
    ESP_LOGE(TAG, "%s", s_err);
}

void rd_wifi_init(void)
{
    if (s_inited) {
        return;
    }
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_ev = xEventGroupCreate();
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) {
        init_failed("netif", err);
        return;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        init_failed("event loop", err);
        return;
    }
    s_netif = esp_netif_create_default_wifi_sta();
    const wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        init_failed("driver", err);
        return;
    }
    /* Credentials come from config.json and the reader's own NVS list (rd_settings) at every
     * boot, and are handed to the driver per connection; the driver keeps none in flash. */
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "wifi_cpu", &s_pm_cpu);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "wifi_on", &s_pm_nosleep);
    s_inited = true;
}

void rd_wifi_set_networks(const rd_wifi_net_t *nets, int n)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    s_nnets = n < 0 ? 0 : n > RD_WIFI_MAX ? RD_WIFI_MAX : n;
    memcpy(s_nets, nets, sizeof(rd_wifi_net_t) * (size_t)s_nnets);
    xSemaphoreGiveRecursive(s_lock);
}

static const char *reason_text(int r)
{
    switch (r) {
    case WIFI_REASON_NO_AP_FOUND:
        return "not found. Check the name; this reader needs a 2.4 GHz network";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "password refused (it may have changed)";
    case WIFI_REASON_ASSOC_FAIL: return "the router didn't let the reader join";
    default: return "disconnected";
    }
}

static bool try_network(const rd_wifi_net_t *n, int timeout_ms)
{
    wifi_config_t wc = {0};
    /* Byte arrays, not strings: a 32-byte SSID or a 64-character key fills them with no NUL. */
    memcpy(wc.sta.ssid, n->ssid, strnlen(n->ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, n->password, strnlen(n->password, sizeof(wc.sta.password)));
    /* Accept whatever the network offers (open, WPA2, WPA3): the SSID chooses it. */
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_FAILED);
    s_last_reason = 0;
    snprintf(s_ssid, sizeof(s_ssid), "%s", n->ssid);
    s_state = RD_WIFI_CONNECTING;
    ESP_LOGI(TAG, "connecting to \"%s\"", n->ssid);
    if (esp_wifi_connect() != ESP_OK) {
        return false;
    }
    const EventBits_t b = xEventGroupWaitBits(s_ev, BIT_GOT_IP | BIT_FAILED, pdFALSE, pdFALSE,
                                              pdMS_TO_TICKS(timeout_ms));
    if (b & BIT_GOT_IP) {
        return true;
    }
    snprintf(s_err, sizeof(s_err), "\"%s\": %s", n->ssid,
             (b & BIT_FAILED) ? reason_text(s_last_reason) : "no answer (too far from the router?)");
    esp_wifi_disconnect();
    return false;
}

static void start_sntp(void)
{
    if (s_sntp) {
        return;
    }
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.sync_cb = on_time_sync;
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        s_sntp = true;
    }
}

/* Battery: sleep the modem between beacons while associated and idle (the linger after a job),
 * and cap TX power at 15 dBm (units of 0.25 dBm), plenty for a reader used next to its router. */
static void radio_tune(void)
{
    esp_wifi_set_ps(WIFI_PS_MAX_MODEM);
    esp_wifi_set_max_tx_power(60);
}

/* Radio off now: a try that joined nothing must not leave it searching for the idle time
 * (lock held, nothing holding it). */
static void stop_locked(void)
{
    if (s_started) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        s_started = false;
        ESP_LOGI(TAG, "off");
    }
    s_state = RD_WIFI_OFF;
    xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_FAILED);
}

static bool acquire(int timeout_ms, bool automatic)
{
    if (!s_inited) {
        if (!s_err[0]) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi not initialised");
        }
        return false;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    const bool up = s_state == RD_WIFI_UP && (xEventGroupGetBits(s_ev) & BIT_GOT_IP);
    if (automatic && !up && rd_wifi_backoff_skip(&s_backoff, now_ms())) {
        const int64_t left = (s_backoff.until_ms - now_ms() + 59999) / 60000;
        snprintf(s_err, sizeof(s_err), "no saved Wi-Fi network answered; trying again in %d min",
                 (int)left);
        xSemaphoreGiveRecursive(s_lock);
        return false;
    }
    if (s_holders++ == 0) {
        if (s_pm_cpu) {
            esp_pm_lock_acquire(s_pm_cpu);
            esp_pm_lock_acquire(s_pm_nosleep);
        }
    }
    bool ok = s_state == RD_WIFI_UP && (xEventGroupGetBits(s_ev) & BIT_GOT_IP);
    if (!ok) {
        if (s_nnets == 0) {
            snprintf(s_err, sizeof(s_err), "no Wi-Fi network saved (Settings > Wi-Fi adds one)");
        } else {
            if (!s_started) {
                if (esp_wifi_start() == ESP_OK) {
                    s_started = true;
                    radio_tune();
                }
            }
            const int64_t deadline = now_ms() + timeout_ms;
            for (int i = 0; i < s_nnets && !ok; i++) {
                const int64_t left = deadline - now_ms();
                if (left <= 300) {
                    if (!s_err[0] || i == 0) {
                        snprintf(s_err, sizeof(s_err), "Wi-Fi timed out");
                    }
                    break;
                }
                ok = try_network(&s_nets[i], (int)(left < PER_NET_MS ? left : PER_NET_MS));
            }
        }
        if (ok) {
            s_state = RD_WIFI_UP;
            s_err[0] = '\0';
            rd_wifi_backoff_ok(&s_backoff);
            esp_netif_ip_info_t ip;
            if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
                ESP_LOGI(TAG, "up: \"%s\", " IPSTR, s_ssid, IP2STR(&ip.ip));
            }
            start_sntp();
        } else {
            s_state = s_started ? RD_WIFI_CONNECTING : RD_WIFI_OFF;
            if (s_nnets > 0) {
                rd_wifi_backoff_failed(&s_backoff, now_ms());
            }
            ESP_LOGW(TAG, "no network: %s (automatic work waits %lld min)", s_err,
                     (long long)(rd_wifi_backoff_wait_ms(s_backoff.fails) / 60000));
        }
    }
    if (!ok) {
        /* not held: the caller gets false and doesn't release */
        if (--s_holders == 0) {
            s_idle_since_ms = now_ms();
            if (s_pm_cpu) {
                esp_pm_lock_release(s_pm_cpu);
                esp_pm_lock_release(s_pm_nosleep);
            }
            stop_locked();
        }
    }
    xSemaphoreGiveRecursive(s_lock);
    return ok;
}

bool rd_wifi_acquire(int timeout_ms)
{
    return acquire(timeout_ms, false);
}

bool rd_wifi_acquire_auto(int timeout_ms)
{
    return acquire(timeout_ms, true);
}

/* Keep the CPU up and out of light sleep while a scan or a trial runs (lock held). */
static void hold_locked(void)
{
    if (s_holders++ == 0 && s_pm_cpu) {
        esp_pm_lock_acquire(s_pm_cpu);
        esp_pm_lock_acquire(s_pm_nosleep);
    }
}

static void unhold_locked(void)
{
    if (s_holders > 0 && --s_holders == 0) {
        s_idle_since_ms = now_ms();
        if (s_pm_cpu) {
            esp_pm_lock_release(s_pm_cpu);
            esp_pm_lock_release(s_pm_nosleep);
        }
    }
}

static bool start_radio_locked(void)
{
    if (!s_started) {
        const esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi didn't start (%s)", esp_err_to_name(err));
            return false;
        }
        s_started = true;
        radio_tune();
    }
    return true;
}

int rd_wifi_scan(rd_wifi_ap_t *out, int max)
{
    if (!s_inited) {
        if (!s_err[0]) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi not initialised");
        }
        return -1;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    hold_locked();
    int n = -1;
    if (start_radio_locked()) {
        const wifi_scan_config_t sc = {0}; /* all channels, visible networks */
        const esp_err_t err = esp_wifi_scan_start(&sc, true);
        if (err != ESP_OK) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi scan failed (%s)", esp_err_to_name(err));
        } else {
            uint16_t found = 0;
            esp_wifi_scan_get_ap_num(&found);
            uint16_t take = found > 32 ? 32 : found;
            wifi_ap_record_t *recs = take ? calloc(take, sizeof(*recs)) : NULL;
            /* Always fetch (even into nothing): it frees the driver's list. */
            esp_wifi_scan_get_ap_records(&take, recs);
            if (found && !recs) {
                snprintf(s_err, sizeof(s_err), "Out of memory for the scan");
            } else {
                n = 0;
                /* The driver sorts by signal, strongest first; a name shows once. */
                for (int i = 0; i < take && n < max; i++) {
                    const char *ssid = (const char *)recs[i].ssid;
                    bool dup = !ssid[0];
                    for (int k = 0; k < n && !dup; k++) {
                        dup = strcmp(out[k].ssid, ssid) == 0;
                    }
                    if (dup) {
                        continue;
                    }
                    snprintf(out[n].ssid, sizeof(out[n].ssid), "%s", ssid);
                    out[n].rssi = recs[i].rssi;
                    out[n].open = recs[i].authmode == WIFI_AUTH_OPEN;
                    n++;
                }
                ESP_LOGI(TAG, "scan: %d network(s) heard, %d listed", (int)take, n);
            }
            free(recs);
        }
    }
    unhold_locked();
    xSemaphoreGiveRecursive(s_lock);
    return n;
}

bool rd_wifi_try(const rd_wifi_net_t *net, int timeout_ms)
{
    if (!s_inited) {
        if (!s_err[0]) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi not initialised");
        }
        return false;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    hold_locked();
    bool ok = false;
    if (start_radio_locked()) {
        if (s_state == RD_WIFI_UP) {
            /* joined to another network (or this one): leave it first, and let its
             * disconnect event pass so it can't be taken for this attempt's failure */
            esp_wifi_disconnect();
            xEventGroupWaitBits(s_ev, BIT_FAILED, pdTRUE, pdFALSE, pdMS_TO_TICKS(1500));
            s_state = RD_WIFI_CONNECTING;
        }
        ok = try_network(net, timeout_ms);
    }
    if (ok) {
        s_state = RD_WIFI_UP;
        s_err[0] = '\0';
        rd_wifi_backoff_ok(&s_backoff);
        start_sntp();
    } else {
        s_state = s_started ? RD_WIFI_CONNECTING : RD_WIFI_OFF;
        ESP_LOGW(TAG, "trial: %s", s_err);
    }
    unhold_locked();
    xSemaphoreGiveRecursive(s_lock);
    return ok;
}

void rd_wifi_release(void)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    if (s_holders > 0 && --s_holders == 0) {
        s_idle_since_ms = now_ms();
        if (s_pm_cpu) {
            esp_pm_lock_release(s_pm_cpu);
            esp_pm_lock_release(s_pm_nosleep);
        }
    }
    xSemaphoreGiveRecursive(s_lock);
}

void rd_wifi_stop(void)
{
    if (!s_inited) {
        return;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    stop_locked();
    xSemaphoreGiveRecursive(s_lock);
}

void rd_wifi_poll_idle(void)
{
    if (!s_inited) {
        return;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    const bool idle = s_started && s_holders == 0 && now_ms() - s_idle_since_ms >= RD_WIFI_IDLE_MS;
    xSemaphoreGiveRecursive(s_lock);
    if (idle) {
        rd_wifi_stop();
    }
}

int rd_wifi_idle_wait_ms(void)
{
    /* Read without the lock: a stale answer only moves one wake by a little. */
    if (!s_inited || !s_started) {
        return RD_WIFI_IDLE_MS;
    }
    if (s_holders > 0) {
        return 1000;
    }
    int64_t left = RD_WIFI_IDLE_MS - (now_ms() - s_idle_since_ms);
    if (left < 50) {
        left = 50;
    }
    return (int)(left > RD_WIFI_IDLE_MS ? RD_WIFI_IDLE_MS : left);
}

rd_wifi_state_t rd_wifi_state(void)
{
    return s_state;
}

void rd_wifi_describe(char *out, size_t len)
{
    const rd_wifi_state_t st = s_state;
    if (st == RD_WIFI_OFF) {
        snprintf(out, len, "off (on for server work)");
        return;
    }
    if (st == RD_WIFI_CONNECTING) {
        snprintf(out, len, "connecting to %s", s_ssid);
        return;
    }
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(s_netif, &ip);
    wifi_ap_record_t ap;
    const int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    snprintf(out, len, "%s, " IPSTR ", %d dBm", s_ssid, IP2STR(&ip.ip), rssi);
}

const char *rd_wifi_last_error(void)
{
    return s_err[0] ? s_err : "no network";
}

bool rd_wifi_time_synced(void)
{
    return s_synced;
}
