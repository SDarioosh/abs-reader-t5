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
#define BIT_JOINED BIT2 /* associated (STA_CONNECTED), the address not yet given */
/* One network gets at most this long before the next is tried, and, while others are left
 * to try, a fair share of what's left of the caller's time, but no less than MIN_TRY_MS. */
#define PER_NET_MS 12000
#define MIN_TRY_MS 5000
/* How long the driver may take to finish leaving a network (its DISCONNECTED event), and
 * to stop refusing a new connect or config while it does ("sta is connecting"). */
#define SETTLE_MS 1500
#define BUSY_RETRY_MS 100

static rd_wifi_net_t s_nets[RD_WIFI_MAX];
static int s_nnets;
static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_ev;
static esp_netif_t *s_netif;
static bool s_inited, s_started, s_sntp;
static volatile rd_wifi_state_t s_state = RD_WIFI_OFF;
static int s_holders;
static int64_t s_idle_since_ms;
static char s_ssid[33]; /* the network being joined or joined */
static volatile bool s_trying; /* a connect attempt runs (try_network) */
static volatile bool s_offlist; /* joined to a network not in s_nets (a trial, or just forgotten) */
/* The link dropped while work held it (out of range for a moment, the router restarted):
 * the event handler rejoins the same network by itself, this many times at most before the
 * next acquire takes over (the driver never rejoins on its own). */
#define REJOIN_MAX 3
#define REJOIN_WAIT_MS 6000
static volatile int s_rejoins;
static volatile bool s_rejoining;
static char s_err[160] = "";
static volatile bool s_synced;
static int s_last_reason;
static rd_wifi_backoff_t s_backoff; /* automatic work after failed tries (lock held) */
/* A list from rd_wifi_set_networks waiting for the lock (s_plock guards it). */
static SemaphoreHandle_t s_plock;
static rd_wifi_net_t s_pend[RD_WIFI_MAX];
static int s_npend;
static volatile bool s_haspend;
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
        /* The driver reports a network it was told to leave a little later: by then the next
         * one may be being joined, and that one's attempt mustn't read it as its own failure. */
        if (d && d->ssid_len && (d->ssid_len != strnlen(s_ssid, sizeof(s_ssid)) ||
                                 memcmp(d->ssid, s_ssid, d->ssid_len) != 0)) {
            return;
        }
        s_last_reason = d ? d->reason : 0;
        xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_JOINED);
        xEventGroupSetBits(s_ev, BIT_FAILED);
        const bool was_up = s_state == RD_WIFI_UP || s_rejoining;
        if (s_state == RD_WIFI_UP) {
            s_state = RD_WIFI_CONNECTING; /* the next acquire reconnects */
        }
        s_rejoining = false;
        /* Lost while work holds it, not because the reader left: rejoin now, so a download's
         * retry finds the link back. ASSOC_LEAVE is the reader's own disconnect or stop. */
        if (was_up && !s_trying && !s_offlist && s_holders > 0 &&
            s_last_reason != WIFI_REASON_ASSOC_LEAVE && s_rejoins < REJOIN_MAX) {
            s_rejoins++;
            if (esp_wifi_connect() == ESP_OK) {
                s_rejoining = true;
                xEventGroupClearBits(s_ev, BIT_FAILED); /* not over yet: the rejoin decides */
                ESP_LOGW(TAG, "\"%s\" dropped (%d): rejoining", s_ssid, s_last_reason);
            }
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(s_ev, BIT_JOINED);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
        if (s_rejoining) {
            s_rejoining = false;
            s_state = RD_WIFI_UP;
            ESP_LOGI(TAG, "\"%s\" back", s_ssid);
        }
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
    s_plock = xSemaphoreCreateRecursiveMutex();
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

static bool in_list_locked(const char *ssid)
{
    for (int i = 0; i < s_nnets; i++) {
        if (strcmp(s_nets[i].ssid, ssid) == 0) {
            return true;
        }
    }
    return false;
}

static void stop_locked(void);

/* The list in use (lock held). */
static void apply_list_locked(const rd_wifi_net_t *nets, int n)
{
    s_nnets = n < 0 ? 0 : n > RD_WIFI_MAX ? RD_WIFI_MAX : n;
    memcpy(s_nets, nets, sizeof(rd_wifi_net_t) * (size_t)s_nnets);
    /* A new list may have a network in range: automatic work tries again at once. */
    rd_wifi_backoff_ok(&s_backoff);
    /* Joined to a network that is no longer on the list (just forgotten): leave it, unless
     * work is using it right now; then the next acquire moves to a saved one. Recomputed, not
     * only set: the trial network the owner just saved is on the list now and is kept. */
    s_offlist = s_state != RD_WIFI_OFF && !in_list_locked(s_ssid);
    if (s_offlist && s_holders == 0) {
        stop_locked();
    }
}

/* A list handed over while the lock was busy (lock held): it takes effect now. */
static void apply_pending_locked(void)
{
    if (!s_haspend) {
        return;
    }
    rd_wifi_net_t l[RD_WIFI_MAX];
    xSemaphoreTakeRecursive(s_plock, portMAX_DELAY);
    const int n = s_npend;
    memcpy(l, s_pend, sizeof(l));
    memset(s_pend, 0, sizeof(s_pend));
    s_haspend = false;
    xSemaphoreGiveRecursive(s_plock);
    apply_list_locked(l, n);
    memset(l, 0, sizeof(l));
}

/* The radio's lock. Taking it, and letting it go, from the outermost level puts a waiting
 * list in use; never in the middle of a join or a scan. */
static int s_depth; /* lock held */

static void lock(void)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    if (s_depth++ == 0) {
        apply_pending_locked();
    }
}

static void unlock(void)
{
    if (--s_depth == 0) {
        apply_pending_locked();
    }
    xSemaphoreGiveRecursive(s_lock);
}

void rd_wifi_set_networks(const rd_wifi_net_t *nets, int n)
{
    if (!s_lock) {
        return;
    }
    /* Called from Settings > Wi-Fi on the UI task. The network task can hold the lock for a
     * whole join (up to 20 s): rather than wait (the screen would freeze after Save or
     * Forget), the list waits here and whoever holds the lock puts it in use before letting
     * go; if it let go just before the list came, the next lock (an acquire, the idle
     * check) puts it in use, before any work. */
    xSemaphoreTakeRecursive(s_plock, portMAX_DELAY);
    s_npend = n < 0 ? 0 : n > RD_WIFI_MAX ? RD_WIFI_MAX : n;
    memset(s_pend, 0, sizeof(s_pend));
    memcpy(s_pend, nets, sizeof(rd_wifi_net_t) * (size_t)s_npend);
    s_haspend = true;
    xSemaphoreGiveRecursive(s_plock);
    if (xSemaphoreTakeRecursive(s_lock, 0) == pdTRUE) {
        s_depth++;
        unlock();
    } else {
        ESP_LOGI(TAG, "new list of %d network(s): in use once the radio is free", s_npend);
    }
}

static const char *reason_text(int r)
{
    switch (r) {
    case WIFI_REASON_NO_AP_FOUND:
        return "not found. Check the name; this reader needs a 2.4 GHz network";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "its security isn't supported (the reader needs WPA2 or WPA3)";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD: return "signal too weak";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "password refused (it may have changed)";
    case WIFI_REASON_ASSOC_FAIL: return "the router didn't let the reader join";
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_ASSOC_EXPIRE:
    case WIFI_REASON_CONNECTION_FAIL:
    case WIFI_REASON_BEACON_TIMEOUT: return "the router stopped answering (too far away?)";
    default: return "disconnected";
    }
}

/* The driver refuses a new config or connect while it is still busy with the last one
 * ("sta is connecting"): wait for it, briefly, instead of giving up on the network. */
static esp_err_t when_idle(esp_err_t (*op)(void *), void *arg)
{
    esp_err_t err = op(arg);
    for (int waited = 0; (err == ESP_ERR_WIFI_CONN || err == ESP_ERR_WIFI_STATE) && waited < SETTLE_MS;
         waited += BUSY_RETRY_MS) {
        vTaskDelay(pdMS_TO_TICKS(BUSY_RETRY_MS));
        err = op(arg);
    }
    return err;
}

static esp_err_t op_set_config(void *wc)
{
    return esp_wifi_set_config(WIFI_IF_STA, wc);
}

static esp_err_t op_connect(void *unused)
{
    (void)unused;
    return esp_wifi_connect();
}

static esp_err_t op_scan(void *sc)
{
    return esp_wifi_scan_start(sc, true);
}

/* A blocking scan; the driver refuses one while it is still leaving a network. */
static esp_err_t scan_start(const wifi_scan_config_t *sc)
{
    return when_idle(op_scan, (void *)sc);
}

/* Leave the network being joined or joined, and let the driver's DISCONNECTED for it pass
 * (lock held). */
static void leave_locked(void)
{
    xEventGroupClearBits(s_ev, BIT_FAILED);
    if (esp_wifi_disconnect() == ESP_OK) {
        xEventGroupWaitBits(s_ev, BIT_FAILED, pdTRUE, pdFALSE, pdMS_TO_TICKS(SETTLE_MS));
    }
    xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_JOINED | BIT_FAILED);
}

/* One network, on `channel` (from a scan; 0: the driver scans every channel). */
static bool try_network(const rd_wifi_net_t *n, int channel, int timeout_ms)
{
    const int64_t t0 = now_ms();
    wifi_config_t wc = {0};
    /* Byte arrays, not strings: a 32-byte SSID or a 64-character key fills them with no NUL. */
    memcpy(wc.sta.ssid, n->ssid, strnlen(n->ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, n->password, strnlen(n->password, sizeof(wc.sta.password)));
    /* Accept whatever the network offers (open, WPA2, WPA3): the SSID chooses it. */
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    /* Heard on this channel just now: look only there, and take its strongest AP. */
    wc.sta.channel = (uint8_t)(channel > 0 && channel <= 14 ? channel : 0);
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    snprintf(s_ssid, sizeof(s_ssid), "%s", n->ssid);
    s_state = RD_WIFI_CONNECTING;
    s_trying = true;
    ESP_LOGI(TAG, "connecting to \"%s\"%s", n->ssid, wc.sta.channel ? " (heard)" : "");
    esp_err_t err = when_idle(op_set_config, &wc);
    if (err == ESP_OK) {
        xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_JOINED | BIT_FAILED);
        s_last_reason = 0;
        err = when_idle(op_connect, NULL);
    }
    memset(&wc, 0, sizeof(wc)); /* the password doesn't linger on the stack */
    if (err != ESP_OK) {
        snprintf(s_err, sizeof(s_err), "\"%s\": the reader couldn't start joining (%s)", n->ssid,
                 esp_err_to_name(err));
        s_trying = false;
        return false;
    }
    const int left = timeout_ms - (int)(now_ms() - t0);
    const EventBits_t b = xEventGroupWaitBits(s_ev, BIT_GOT_IP | BIT_FAILED, pdFALSE, pdFALSE,
                                              pdMS_TO_TICKS(left > 0 ? left : 1));
    s_trying = false;
    if (b & BIT_GOT_IP) {
        return true;
    }
    if (b & BIT_FAILED) {
        /* the driver gave up by itself and is idle: nothing to leave */
        snprintf(s_err, sizeof(s_err), "\"%s\": %s", n->ssid, reason_text(s_last_reason));
    } else {
        snprintf(s_err, sizeof(s_err), "\"%s\": %s", n->ssid,
                 (b & BIT_JOINED) ? "joined, but the router gave the reader no address"
                                  : "no answer (too far from the router?)");
        leave_locked();
    }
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
 * and cap TX power at 15 dBm (units of 0.25 dBm), plenty for a reader used next to its router.
 * While work holds the radio, wake for every beacon (the driver's default, MIN_MODEM): with
 * MAX_MODEM a download or a TLS handshake waits several beacons for each burst of data. */
static void radio_tune(void)
{
    esp_wifi_set_ps(s_holders > 0 ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM);
    esp_wifi_set_max_tx_power(60);
}

/* The CPU up and out of light sleep, and the modem awake, while anything holds the radio
 * (lock held). */
static void hold_locked(void)
{
    if (s_holders++ == 0) {
        if (s_pm_cpu) {
            esp_pm_lock_acquire(s_pm_cpu);
            esp_pm_lock_acquire(s_pm_nosleep);
        }
        if (s_started) {
            esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        }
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
        if (s_started) {
            esp_wifi_set_ps(WIFI_PS_MAX_MODEM);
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

/* Radio off now: a try that joined nothing must not leave it searching for the idle time
 * (lock held, nothing holding it). */
static void stop_locked(void)
{
    if (s_started) {
        const bool linked = s_state != RD_WIFI_OFF &&
                            (s_trying || (xEventGroupGetBits(s_ev) & (BIT_GOT_IP | BIT_JOINED)));
        xEventGroupClearBits(s_ev, BIT_FAILED);
        esp_wifi_disconnect();
        esp_wifi_stop();
        s_started = false;
        if (linked) {
            /* its DISCONNECTED comes a moment later: let it pass now, not into the next try */
            xEventGroupWaitBits(s_ev, BIT_FAILED, pdTRUE, pdFALSE, pdMS_TO_TICKS(300));
        }
        ESP_LOGI(TAG, "off");
    }
    s_state = RD_WIFI_OFF;
    s_offlist = false;
    s_rejoining = false;
    xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_JOINED | BIT_FAILED);
}

/* The order to try the networks in: a scan first, then the saved networks it heard, strongest
 * first, each on the channel it was heard on; then, only if the scan heard a network that
 * hides its name, the ones it didn't hear (they may be hidden). Without a scan, the list's
 * order. Returns how many to try (lock held, radio on). */
typedef struct {
    int idx;
    int rssi;    /* -128: not heard */
    int channel; /* 0: not heard */
} rd_wifi_plan_t;

static int plan_locked(rd_wifi_plan_t *plan, int *heard)
{
    *heard = 0;
    wifi_ap_record_t *recs = calloc(32, sizeof(*recs));
    uint16_t take = 0;
    bool scanned = false;
    if (recs) {
        const wifi_scan_config_t sc = {.show_hidden = true};
        const esp_err_t err = scan_start(&sc);
        if (err == ESP_OK) {
            uint16_t found = 0;
            esp_wifi_scan_get_ap_num(&found);
            take = found > 32 ? 32 : found;
            esp_wifi_scan_get_ap_records(&take, recs);
            scanned = true;
        } else {
            ESP_LOGW(TAG, "scan before joining failed (%s): trying the list in order",
                     esp_err_to_name(err));
        }
    }
    bool hidden_heard = false;
    for (int k = 0; k < take; k++) {
        hidden_heard |= recs[k].ssid[0] == 0;
    }
    int n = 0;
    for (int i = 0; i < s_nnets; i++) {
        rd_wifi_plan_t p = {.idx = i, .rssi = -128, .channel = 0};
        for (int k = 0; k < take; k++) {
            if (strncmp((const char *)recs[k].ssid, s_nets[i].ssid, sizeof(recs[k].ssid)) == 0 &&
                recs[k].rssi > p.rssi) {
                p.rssi = recs[k].rssi;
                p.channel = recs[k].primary;
            }
        }
        if (p.channel) {
            (*heard)++;
        } else if (scanned && !hidden_heard) {
            continue; /* not in range: skip it rather than scan for it again */
        }
        /* insertion by signal, stable: equal ones keep the list's order */
        int at = n;
        while (at > 0 && plan[at - 1].rssi < p.rssi) {
            plan[at] = plan[at - 1];
            at--;
        }
        plan[at] = p;
        n++;
    }
    if (scanned) {
        ESP_LOGI(TAG, "scan: %d network(s) heard, %d saved one(s) among them", (int)take, *heard);
    }
    free(recs);
    return n;
}

static bool up_locked(void)
{
    return s_state == RD_WIFI_UP && (xEventGroupGetBits(s_ev) & BIT_GOT_IP);
}

/* Try the saved networks (lock held, radio on): the plan's order, each with a fair share of
 * the time left. On failure s_err says why, naming the network most worth naming. */
static bool join_saved_locked(int timeout_ms)
{
    const int64_t deadline = now_ms() + timeout_ms;
    rd_wifi_plan_t plan[RD_WIFI_MAX];
    int heard = 0;
    const int n = plan_locked(plan, &heard);
    if (n == 0) {
        snprintf(s_err, sizeof(s_err), "none of the saved Wi-Fi networks is in range");
        return false;
    }
    char heard_err[sizeof(s_err)] = "";
    for (int i = 0; i < n; i++) {
        const int64_t left = deadline - now_ms();
        if (left <= 300) {
            if (!heard_err[0] && !s_err[0]) {
                snprintf(s_err, sizeof(s_err), "Wi-Fi timed out");
            }
            break;
        }
        int share = (int)(left / (n - i));
        if (share < MIN_TRY_MS) {
            share = MIN_TRY_MS;
        }
        if (share > PER_NET_MS) {
            share = PER_NET_MS;
        }
        if (share > left) {
            share = (int)left;
        }
        if (try_network(&s_nets[plan[i].idx], plan[i].channel, share)) {
            return true;
        }
        if (plan[i].channel && !heard_err[0]) {
            /* a network in range that refused is what the owner needs to hear about */
            snprintf(heard_err, sizeof(heard_err), "%s", s_err);
        }
    }
    if (heard_err[0]) {
        snprintf(s_err, sizeof(s_err), "%s", heard_err);
    }
    return false;
}

static bool acquire(int timeout_ms, bool automatic)
{
    if (!s_inited) {
        if (!s_err[0]) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi not initialised");
        }
        return false;
    }
    lock();
    if (automatic && !up_locked() && rd_wifi_backoff_skip(&s_backoff, now_ms())) {
        const int64_t left = (s_backoff.until_ms - now_ms() + 59999) / 60000;
        snprintf(s_err, sizeof(s_err), "no saved Wi-Fi network answered; trying again in %d min",
                 (int)left);
        unlock();
        return false;
    }
    /* Joined to a network that isn't saved (a Settings > Wi-Fi trial the owner didn't keep,
     * or one just forgotten): new work moves to a saved one, unless other work is using the
     * link right now. */
    if (up_locked() && s_offlist && s_holders == 0) {
        ESP_LOGI(TAG, "leaving \"%s\": not a saved network", s_ssid);
        leave_locked();
        s_state = RD_WIFI_CONNECTING;
    }
    hold_locked();
    if (s_rejoining) {
        /* the link dropped under other work and is coming back by itself: wait for it
         * rather than cut it off to start over */
        const int w = timeout_ms < REJOIN_WAIT_MS ? timeout_ms : REJOIN_WAIT_MS;
        xEventGroupWaitBits(s_ev, BIT_GOT_IP | BIT_FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(w));
        if (s_rejoining) {
            s_rejoining = false;
            leave_locked();
        }
        timeout_ms -= w; /* roughly: the share left for the saved networks */
        if (timeout_ms < MIN_TRY_MS) {
            timeout_ms = MIN_TRY_MS;
        }
    }
    bool ok = up_locked();
    if (!ok) {
        s_err[0] = '\0';
        if (s_nnets == 0) {
            snprintf(s_err, sizeof(s_err), "no Wi-Fi network saved (Settings > Wi-Fi adds one)");
        } else if (start_radio_locked()) {
            ok = join_saved_locked(timeout_ms);
        }
        if (ok) {
            s_state = RD_WIFI_UP;
            s_offlist = false;
            s_rejoins = 0;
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
        /* not held: the caller gets false and doesn't release; with nothing else holding
         * the radio it goes off now instead of searching for RD_WIFI_IDLE_MS */
        unhold_locked();
        if (s_holders == 0) {
            stop_locked();
        }
    }
    unlock();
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

int rd_wifi_scan(rd_wifi_ap_t *out, int max)
{
    if (!s_inited) {
        if (!s_err[0]) {
            snprintf(s_err, sizeof(s_err), "Wi-Fi not initialised");
        }
        return -1;
    }
    lock();
    hold_locked();
    int n = -1;
    if (start_radio_locked()) {
        const wifi_scan_config_t sc = {0}; /* all channels, visible networks */
        esp_err_t err = scan_start(&sc);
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
    unlock();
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
    lock();
    hold_locked();
    bool ok = false;
    if (start_radio_locked()) {
        if (s_state != RD_WIFI_OFF) {
            /* joined to another network (or this one): leave it first, and let its
             * disconnect event pass so it can't be taken for this attempt's failure */
            leave_locked();
            s_state = RD_WIFI_CONNECTING;
        }
        ok = try_network(net, 0, timeout_ms);
    }
    if (ok) {
        s_state = RD_WIFI_UP;
        s_offlist = !in_list_locked(net->ssid); /* kept only if the owner saves it */
        s_rejoins = 0;
        s_err[0] = '\0';
        rd_wifi_backoff_ok(&s_backoff);
        start_sntp();
    } else {
        s_state = s_started ? RD_WIFI_CONNECTING : RD_WIFI_OFF;
        ESP_LOGW(TAG, "trial: %s", s_err);
    }
    unhold_locked();
    if (!ok && s_holders == 0) {
        stop_locked(); /* nothing joined: don't leave the radio searching */
    }
    unlock();
    return ok;
}

void rd_wifi_release(void)
{
    lock();
    unhold_locked();
    unlock();
}

void rd_wifi_stop(void)
{
    if (!s_inited) {
        return;
    }
    lock();
    stop_locked();
    unlock();
}

void rd_wifi_poll_idle(void)
{
    if (!s_inited) {
        return;
    }
    lock();
    const bool idle = s_started && s_holders == 0 && now_ms() - s_idle_since_ms >= RD_WIFI_IDLE_MS;
    unlock();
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
        if (s_trying) {
            snprintf(out, len, "connecting to %s", s_ssid);
        } else {
            snprintf(out, len, "on, not connected"); /* the link dropped; the next job rejoins */
        }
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
