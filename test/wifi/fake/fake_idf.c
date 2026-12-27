/* The fake ESP-IDF behind test/wifi: simulated clock, FreeRTOS primitives, and a model of the
 * Wi-Fi station driver (see fake_wifi.h for the model's rules). Single-threaded: the driver's
 * events are delivered while rd_wifi.c waits. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "fake_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "rd_board.h"

int fake_log_verbose;
fake_knobs_t fake;
esp_event_base_t const WIFI_EVENT = "WIFI_EVENT";
esp_event_base_t const IP_EVENT = "IP_EVENT";

/* ---- clock and event queue ---- */

static int64_t s_now_ms;
static int s_nother, s_task, s_would_block; /* another task: see fake_other_task_at */

typedef struct {
    int64_t at;
    esp_event_base_t base;
    int32_t id;
    int attempt; /* connect attempt it belongs to (0: none); a cancelled attempt's events go */
    wifi_event_sta_disconnected_t disc;
    int action; /* driver state change when delivered */
} ev_t;
enum { ACT_NONE, ACT_IDLE, ACT_CONNECTED, ACT_GOT_IP };

#define MAXEV 64
static ev_t s_q[MAXEV];
static int s_nq;

typedef struct {
    esp_event_base_t base;
    int32_t id;
    esp_event_handler_t h;
    void *arg;
} handler_t;
static handler_t s_handlers[8];
static int s_nhandlers;

/* ---- driver model ---- */

typedef struct {
    char ssid[33];
    char password[65];
    int rssi, channel;
    bool hidden, silent, no_dhcp, present;
    int fail_reason;
} ap_t;
static ap_t s_aps[FAKE_MAX_APS];
static int s_naps;

enum { ST_IDLE, ST_CONNECTING, ST_CONNECTED, ST_SETTLING };
static bool s_drv_init, s_started, s_got_ip;
static int s_st = ST_IDLE;
static int64_t s_settle_until;
static int s_attempt; /* current attempt id */
static int s_cur_ap = -1;
static wifi_config_t s_cfg;
static int s_connect_calls, s_connect_refused, s_setcfg_refused, s_scans, s_sntp_inits;
static char s_log[FAKE_MAX_LOG][33];
static int s_nlog;
static uint16_t s_scan_n;
static wifi_ap_record_t s_scan_recs[FAKE_MAX_APS];
static esp_sntp_time_cb_t s_sntp_cb;
static int s_ps_mode;

typedef struct fake_pm_lock {
    int held;
} pm_t;
static pm_t s_pm[4];
static int s_npm;

void fake_reset(void)
{
    memset(&fake, 0, sizeof(fake));
    fake.disconnect_settle_ms = 100;
    fake.scan_all_ms = 2000;
    fake.scan_chan_ms = 150;
    s_now_ms = 1000;
    s_nq = s_nhandlers = s_naps = s_npm = 0;
    s_drv_init = s_started = s_got_ip = false;
    s_st = ST_IDLE;
    s_attempt = 0;
    s_cur_ap = -1;
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_connect_calls = s_connect_refused = s_setcfg_refused = s_scans = s_sntp_inits = 0;
    s_nlog = 0;
    s_nother = s_task = s_would_block = 0;
    s_scan_n = 0;
    s_sntp_cb = NULL;
    s_ps_mode = WIFI_PS_NONE;
}

static void post(int64_t at, esp_event_base_t base, int32_t id, int attempt, int action, uint16_t reason)
{
    if (s_nq >= MAXEV) {
        fprintf(stderr, "fake: event queue full\n");
        abort();
    }
    ev_t *e = &s_q[s_nq++];
    memset(e, 0, sizeof(*e));
    e->at = at;
    e->base = base;
    e->id = id;
    e->attempt = attempt;
    e->action = action;
    e->disc.reason = reason;
    const char *ssid = (const char *)s_cfg.sta.ssid;
    e->disc.ssid_len = (uint8_t)strnlen(ssid, 32);
    memcpy(e->disc.ssid, ssid, e->disc.ssid_len);
}

static void cancel_attempt(int attempt)
{
    int k = 0;
    for (int i = 0; i < s_nq; i++) {
        if (s_q[i].attempt != attempt || attempt == 0) {
            s_q[k++] = s_q[i];
        }
    }
    s_nq = k;
}

static void deliver(ev_t e)
{
    switch (e.action) {
    case ACT_IDLE:
        s_st = ST_IDLE;
        s_got_ip = false;
        s_cur_ap = -1;
        break;
    case ACT_CONNECTED: s_st = ST_CONNECTED; break;
    case ACT_GOT_IP: s_got_ip = true; break;
    default: break;
    }
    void *data = (e.base == WIFI_EVENT && e.id == WIFI_EVENT_STA_DISCONNECTED) ? &e.disc : NULL;
    for (int i = 0; i < s_nhandlers; i++) {
        const handler_t *h = &s_handlers[i];
        if (h->base == e.base && (h->id == ESP_EVENT_ANY_ID || h->id == e.id)) {
            h->h(h->arg, e.base, e.id, data);
        }
    }
}

static int64_t next_due(int64_t until)
{
    int64_t t = -1;
    for (int i = 0; i < s_nq; i++) {
        if (s_q[i].at <= until && (t < 0 || s_q[i].at < t)) {
            t = s_q[i].at;
        }
    }
    return t;
}

/* ---- another task ---- */

/* Work another task (the UI task) does at a set time, while rd_wifi.c waits. */
typedef struct {
    int64_t at;
    void (*fn)(void);
} other_t;
static other_t s_other[8];
static int s_nother;
static int s_task;        /* 0: the test's own (network) task; 1: fake_other_task_at's */
static int s_would_block; /* other-task waits for a lock this task holds */

void fake_other_task_at(int at_ms_from_now, void (*fn)(void))
{
    s_other[s_nother].at = s_now_ms + at_ms_from_now;
    s_other[s_nother].fn = fn;
    s_nother++;
}
int fake_would_block(void) { return s_would_block; }

static bool run_other(int64_t until)
{
    int best = -1;
    for (int i = 0; i < s_nother; i++) {
        if (s_other[i].at <= until && (best < 0 || s_other[i].at < s_other[best].at)) {
            best = i;
        }
    }
    if (best < 0) {
        return false;
    }
    const other_t o = s_other[best];
    memmove(&s_other[best], &s_other[best + 1], (size_t)(s_nother - best - 1) * sizeof(other_t));
    s_nother--;
    if (o.at > s_now_ms) {
        s_now_ms = o.at;
    }
    s_task = 1;
    o.fn();
    s_task = 0;
    return true;
}

/* Deliver every event due by `until`, in time order, moving the clock with them. */
static void run_until(int64_t until)
{
    for (;;) {
        if (s_task == 0) {
            int64_t ev = next_due(until);
            int64_t ot = -1;
            for (int i = 0; i < s_nother; i++) {
                if (s_other[i].at <= until && (ot < 0 || s_other[i].at < ot)) {
                    ot = s_other[i].at;
                }
            }
            if (ot >= 0 && (ev < 0 || ot <= ev) && run_other(until)) {
                continue;
            }
        }
        int best = -1;
        for (int i = 0; i < s_nq; i++) {
            if (s_q[i].at <= until && (best < 0 || s_q[i].at < s_q[best].at)) {
                best = i;
            }
        }
        if (best < 0) {
            break;
        }
        const ev_t e = s_q[best];
        memmove(&s_q[best], &s_q[best + 1], (size_t)(s_nq - best - 1) * sizeof(ev_t));
        s_nq--;
        if (e.at > s_now_ms) {
            s_now_ms = e.at;
        }
        deliver(e);
    }
    if (until > s_now_ms) {
        s_now_ms = until;
    }
}

static int64_t next_event_at(void)
{
    int64_t t = -1;
    for (int i = 0; i < s_nq; i++) {
        if (t < 0 || s_q[i].at < t) {
            t = s_q[i].at;
        }
    }
    return t;
}

static bool busy(void)
{
    if (s_st == ST_CONNECTING) {
        return true;
    }
    if (s_st == ST_SETTLING && s_now_ms < s_settle_until) {
        return true;
    }
    if (s_st == ST_SETTLING) {
        s_st = ST_IDLE;
    }
    return false;
}

/* ---- control API ---- */

int fake_ap(const char *ssid, const char *password, int rssi, int channel)
{
    ap_t *a = &s_aps[s_naps];
    memset(a, 0, sizeof(*a));
    snprintf(a->ssid, sizeof(a->ssid), "%s", ssid);
    snprintf(a->password, sizeof(a->password), "%s", password ? password : "");
    a->rssi = rssi;
    a->channel = channel;
    a->present = true;
    return s_naps++;
}

#define SET_FLAG(fn, field)                                                                \
    void fn(const char *ssid, bool v)                                                      \
    {                                                                                      \
        for (int i = 0; i < s_naps; i++)                                                   \
            if (strcmp(s_aps[i].ssid, ssid) == 0) s_aps[i].field = v;                      \
    }
SET_FLAG(fake_ap_hidden, hidden)
SET_FLAG(fake_ap_silent, silent)
SET_FLAG(fake_ap_no_dhcp, no_dhcp)

void fake_ap_remove(const char *ssid)
{
    for (int i = 0; i < s_naps; i++) {
        if (strcmp(s_aps[i].ssid, ssid) == 0) {
            s_aps[i].present = false;
        }
    }
}

void fake_ap_fail_reason(const char *ssid, int reason)
{
    for (int i = 0; i < s_naps; i++) {
        if (strcmp(s_aps[i].ssid, ssid) == 0) {
            s_aps[i].fail_reason = reason;
        }
    }
}

void fake_drop_link(void)
{
    if (s_st == ST_CONNECTED || s_st == ST_CONNECTING) {
        cancel_attempt(s_attempt);
        s_st = ST_IDLE;
        s_got_ip = false;
        s_cur_ap = -1;
        post(s_now_ms, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, 0, ACT_NONE, WIFI_REASON_BEACON_TIMEOUT);
    }
}

int64_t fake_now_ms(void) { return s_now_ms; }
void fake_advance_ms(int ms) { run_until(s_now_ms + ms); }
const char *fake_joined_ssid(void)
{
    return (s_st == ST_CONNECTED && s_got_ip && s_cur_ap >= 0) ? s_aps[s_cur_ap].ssid : "";
}
bool fake_radio_started(void) { return s_started; }
int fake_pm_held(void)
{
    int n = 0;
    for (int i = 0; i < s_npm; i++) n += s_pm[i].held;
    return n;
}
int fake_connect_calls(void) { return s_connect_calls; }
int fake_connect_refused(void) { return s_connect_refused; }
int fake_set_config_refused(void) { return s_setcfg_refused; }
int fake_scans(void) { return s_scans; }
int fake_sntp_inits(void) { return s_sntp_inits; }
int fake_ps_mode(void) { return s_ps_mode; }
const char *fake_connect_log(int i) { return i < s_nlog ? s_log[i] : NULL; }

/* ---- esp_timer, FreeRTOS ---- */

int64_t esp_timer_get_time(void) { return s_now_ms * 1000; }
void vTaskDelay(TickType_t t) { run_until(s_now_ms + (int64_t)t); }

struct fake_mutex {
    int depth;
    int owner; /* task holding it, while depth > 0 */
};
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { return calloc(1, sizeof(struct fake_mutex)); }
/* The other task finding the lock held: with no wait it fails, as FreeRTOS does; a wait can't
 * be modelled single-threaded, so it is counted (fake_would_block) and let through. */
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t m, TickType_t t)
{
    if (m->depth > 0 && m->owner != s_task) {
        if (t == 0) {
            return pdFALSE;
        }
        s_would_block++;
    }
    if (m->depth == 0) {
        m->owner = s_task;
    }
    m->depth++;
    return pdTRUE;
}
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t m)
{
    if (m->depth <= 0) {
        fprintf(stderr, "fake: mutex given more than taken\n");
        abort();
    }
    m->depth--;
    return pdTRUE;
}

struct fake_evgroup {
    EventBits_t bits;
};
EventGroupHandle_t xEventGroupCreate(void) { return calloc(1, sizeof(struct fake_evgroup)); }
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t b) { return g->bits |= b; }
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t b)
{
    const EventBits_t was = g->bits;
    g->bits &= ~b;
    return was;
}
EventBits_t xEventGroupGetBits(EventGroupHandle_t g) { return g->bits; }
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t b, BaseType_t clear, BaseType_t all, TickType_t t)
{
    const int64_t deadline = t == portMAX_DELAY ? -1 : s_now_ms + (int64_t)t;
    for (;;) {
        const bool ok = all ? (g->bits & b) == b : (g->bits & b) != 0;
        if (ok) {
            const EventBits_t r = g->bits;
            if (clear) {
                g->bits &= ~b;
            }
            return r;
        }
        const int64_t nx = next_event_at();
        if (deadline >= 0 && (nx < 0 || nx > deadline)) {
            run_until(deadline);
            return g->bits;
        }
        if (nx < 0) {
            fprintf(stderr, "fake: wait forever with nothing to come\n");
            abort();
        }
        run_until(nx);
    }
}

/* ---- esp_event, esp_netif, esp_pm, SNTP, RTC ---- */

esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
esp_err_t esp_event_handler_register(esp_event_base_t base, int32_t id, esp_event_handler_t h, void *arg)
{
    s_handlers[s_nhandlers++] = (handler_t){base, id, h, arg};
    return ESP_OK;
}
struct esp_netif_obj {
    int dummy;
};
static struct esp_netif_obj s_netif;
esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_netif_t *esp_netif_create_default_wifi_sta(void) { return &s_netif; }
esp_err_t esp_netif_get_ip_info(esp_netif_t *n, esp_netif_ip_info_t *ip)
{
    (void)n;
    memset(ip, 0, sizeof(*ip));
    if (s_got_ip) {
        ip->ip.addr = 192u | (168u << 8) | (1u << 16) | (23u << 24);
    }
    return ESP_OK;
}
esp_err_t esp_pm_lock_create(esp_pm_lock_type_t t, int arg, const char *name, esp_pm_lock_handle_t *out)
{
    (void)t;
    (void)arg;
    (void)name;
    s_pm[s_npm].held = 0;
    *out = &s_pm[s_npm++];
    return ESP_OK;
}
esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t h)
{
    h->held++;
    return ESP_OK;
}
esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t h)
{
    if (h->held <= 0) {
        fprintf(stderr, "fake: PM lock released more than acquired\n");
        abort();
    }
    h->held--;
    return ESP_OK;
}
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *cfg)
{
    if (fake.sntp_fails) {
        return ESP_FAIL;
    }
    s_sntp_inits++;
    s_sntp_cb = cfg->sync_cb;
    return ESP_OK;
}
esp_err_t t5_rtc_set(int64_t epoch)
{
    (void)epoch;
    return ESP_OK;
}
bool rd_time_is_plausible(int64_t epoch) { return epoch > 1700000000; }
const char *esp_err_to_name(esp_err_t e)
{
    switch (e) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_WIFI_CONN: return "ESP_ERR_WIFI_CONN";
    case ESP_ERR_WIFI_STATE: return "ESP_ERR_WIFI_STATE";
    case ESP_ERR_WIFI_NOT_STARTED: return "ESP_ERR_WIFI_NOT_STARTED";
    default: return "ESP_ERR_?";
    }
}

/* ---- the Wi-Fi driver ---- */

esp_err_t esp_wifi_init(const wifi_init_config_t *cfg)
{
    (void)cfg;
    s_drv_init = true;
    return ESP_OK;
}
esp_err_t esp_wifi_set_storage(wifi_storage_t s)
{
    (void)s;
    return ESP_OK;
}
esp_err_t esp_wifi_set_mode(wifi_mode_t m)
{
    (void)m;
    return ESP_OK;
}
esp_err_t esp_wifi_set_ps(wifi_ps_type_t t)
{
    s_ps_mode = (int)t;
    return ESP_OK;
}
esp_err_t esp_wifi_set_max_tx_power(int8_t p)
{
    (void)p;
    return ESP_OK;
}

esp_err_t esp_wifi_start(void)
{
    if (!s_drv_init) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (fake.start_fails) {
        return ESP_FAIL;
    }
    s_started = true;
    return ESP_OK;
}

esp_err_t esp_wifi_stop(void)
{
    if (!s_started) {
        return ESP_OK;
    }
    if (s_st == ST_CONNECTING || s_st == ST_CONNECTED) {
        cancel_attempt(s_attempt);
        post(s_now_ms, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, 0, ACT_NONE, WIFI_REASON_ASSOC_LEAVE);
    }
    s_st = ST_IDLE;
    s_got_ip = false;
    s_cur_ap = -1;
    s_started = false;
    return ESP_OK;
}

esp_err_t esp_wifi_set_config(wifi_interface_t i, wifi_config_t *c)
{
    (void)i;
    if (busy()) {
        s_setcfg_refused++;
        return ESP_ERR_WIFI_STATE;
    }
    s_cfg = *c;
    return ESP_OK;
}

esp_err_t esp_wifi_get_config(wifi_interface_t i, wifi_config_t *c)
{
    (void)i;
    *c = s_cfg;
    return ESP_OK;
}

esp_err_t esp_wifi_connect(void)
{
    if (!s_started) {
        s_connect_refused++;
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    if (busy() || s_st == ST_CONNECTED) {
        s_connect_refused++;
        return ESP_ERR_WIFI_CONN;
    }
    char ssid[33] = {0};
    memcpy(ssid, s_cfg.sta.ssid, 32);
    if (s_nlog < FAKE_MAX_LOG) {
        snprintf(s_log[s_nlog++], 33, "%s", ssid);
    }
    s_connect_calls++;
    s_attempt++;
    s_st = ST_CONNECTING;
    /* the strongest AP in range with that name (hidden ones answer a directed probe) */
    int best = -1;
    for (int i = 0; i < s_naps; i++) {
        const ap_t *a = &s_aps[i];
        if (a->present && strcmp(a->ssid, ssid) == 0 &&
            (!s_cfg.sta.channel || s_cfg.sta.channel == a->channel) &&
            (best < 0 || a->rssi > s_aps[best].rssi)) {
            best = i;
        }
    }
    const int64_t scan_end = s_now_ms + (s_cfg.sta.channel ? fake.scan_chan_ms : fake.scan_all_ms);
    if (best < 0) {
        post(scan_end, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, s_attempt, ACT_IDLE,
             s_cfg.sta.channel ? WIFI_REASON_NO_AP_FOUND : WIFI_REASON_NO_AP_FOUND);
        return ESP_OK;
    }
    const ap_t *a = &s_aps[best];
    s_cur_ap = best;
    if (a->silent) {
        return ESP_OK; /* nothing comes */
    }
    if (a->fail_reason) {
        post(scan_end + 300, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, s_attempt, ACT_IDLE,
             (uint16_t)a->fail_reason);
        return ESP_OK;
    }
    char pw[65] = {0};
    memcpy(pw, s_cfg.sta.password, 64);
    if (strcmp(pw, a->password) != 0) {
        post(scan_end + 1500, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, s_attempt, ACT_IDLE,
             WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT);
        return ESP_OK;
    }
    post(scan_end + 300, WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, s_attempt, ACT_CONNECTED, 0);
    if (!a->no_dhcp) {
        post(scan_end + 1000, IP_EVENT, IP_EVENT_STA_GOT_IP, s_attempt, ACT_GOT_IP, 0);
    }
    return ESP_OK;
}

esp_err_t esp_wifi_disconnect(void)
{
    if (!s_started) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    if (s_st == ST_CONNECTING || s_st == ST_CONNECTED) {
        cancel_attempt(s_attempt);
        s_st = ST_SETTLING;
        s_settle_until = s_now_ms + fake.disconnect_settle_ms;
        s_got_ip = false;
        s_cur_ap = -1;
        post(s_now_ms + 30, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, 0, ACT_NONE, WIFI_REASON_ASSOC_LEAVE);
    } else if (fake.idle_disconnect_event) {
        post(s_now_ms + 30, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, 0, ACT_NONE, WIFI_REASON_ASSOC_LEAVE);
    }
    return ESP_OK;
}

esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *c, bool block)
{
    (void)c;
    if (!s_started) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    if (busy()) {
        return ESP_ERR_WIFI_STATE; /* "STA is connecting, scan are not allowed" */
    }
    s_scans++;
    s_scan_n = 0;
    for (int i = 0; i < s_naps; i++) {
        const ap_t *a = &s_aps[i];
        if (!a->present) {
            continue;
        }
        wifi_ap_record_t *r = &s_scan_recs[s_scan_n++];
        memset(r, 0, sizeof(*r));
        if (!a->hidden) {
            snprintf((char *)r->ssid, sizeof(r->ssid), "%s", a->ssid);
        }
        r->rssi = (int8_t)a->rssi;
        r->primary = (uint8_t)a->channel;
        r->bssid[5] = (uint8_t)i;
        r->authmode = a->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    }
    /* strongest first, as the driver sorts them */
    for (int i = 1; i < s_scan_n; i++) {
        for (int k = i; k > 0 && s_scan_recs[k].rssi > s_scan_recs[k - 1].rssi; k--) {
            const wifi_ap_record_t t = s_scan_recs[k];
            s_scan_recs[k] = s_scan_recs[k - 1];
            s_scan_recs[k - 1] = t;
        }
    }
    if (block) {
        run_until(s_now_ms + fake.scan_all_ms);
    }
    return ESP_OK;
}

esp_err_t esp_wifi_scan_get_ap_num(uint16_t *n)
{
    *n = s_scan_n;
    return ESP_OK;
}

esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *recs)
{
    if (*n > s_scan_n) {
        *n = s_scan_n;
    }
    if (recs) {
        memcpy(recs, s_scan_recs, *n * sizeof(*recs));
    }
    s_scan_n = 0; /* the driver's list is freed */
    return ESP_OK;
}

esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap)
{
    if (s_st != ST_CONNECTED || s_cur_ap < 0) {
        return ESP_ERR_WIFI_CONN;
    }
    memset(ap, 0, sizeof(*ap));
    snprintf((char *)ap->ssid, sizeof(ap->ssid), "%s", s_aps[s_cur_ap].ssid);
    ap->rssi = (int8_t)s_aps[s_cur_ap].rssi;
    ap->primary = (uint8_t)s_aps[s_cur_ap].channel;
    return ESP_OK;
}
