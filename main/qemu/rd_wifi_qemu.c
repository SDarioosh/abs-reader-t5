/* rd_wifi.h for the emulator build (CONFIG_RD_TARGET_QEMU): Espressif's QEMU has no Wi-Fi,
 * but its esp32s3 machine has an OpenCores Ethernet MAC (-nic user,model=open_eth). This
 * keeps rd_wifi.h's on-demand behaviour (up for server work, off RD_WIFI_IDLE_MS after the
 * last holder, nested acquires) over that interface, so the network task, the ABS client
 * and esp_http_client run unchanged against a server on the host (QEMU's user networking:
 * the host is 10.0.2.2). The networks from config.json are only checked for being there:
 * the "connection" is the Ethernet link plus a DHCP lease from QEMU. No SNTP: the clock
 * comes from the server's Date header, as it does on the T5 before SNTP answers.
 *
 * "Off" keeps the Ethernet link and its lease: openeth in QEMU 9.2.2 gets no new DHCP
 * lease after esp_eth_stop/start, so stopping it for real would end networking for the
 * rest of the run. The state still goes off and on as the T5's radio would. */
#include <stdio.h>
#include <string.h>

#include "esp_eth.h"
#include "esp_eth_mac_openeth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "rd_wifi.h"

static const char *TAG = "wifi-qemu";

#define BIT_GOT_IP BIT0

static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_ev;
static esp_netif_t *s_netif;
static esp_eth_handle_t s_eth;
static bool s_inited, s_started;
static volatile rd_wifi_state_t s_state = RD_WIFI_OFF;
static int s_holders, s_nnets;
static int64_t s_idle_since_ms;
static char s_name[33];
static char s_err[96] = "";

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
    } else if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) {
        xEventGroupClearBits(s_ev, BIT_GOT_IP);
        if (s_state == RD_WIFI_UP) {
            s_state = RD_WIFI_CONNECTING;
        }
    }
}

void rd_wifi_init(void)
{
    if (s_inited) {
        return;
    }
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
    const esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    s_netif = esp_netif_new(&ncfg);
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.autonego_timeout_ms = 100;
    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_dp83848(&phy_cfg);
    const esp_eth_config_t ecfg = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_ERROR_CHECK(esp_eth_driver_install(&ecfg, &s_eth));
    ESP_ERROR_CHECK(esp_netif_attach(s_netif, esp_eth_new_netif_glue(s_eth)));
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_event, NULL);
    esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED, on_event, NULL);
    s_inited = true;
    ESP_LOGI(TAG, "emulator build: Wi-Fi is replaced by QEMU's OpenCores Ethernet");
}

void rd_wifi_set_networks(const rd_wifi_net_t *nets, int n)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    s_nnets = n < 0 ? 0 : n > RD_WIFI_MAX ? RD_WIFI_MAX : n;
    snprintf(s_name, sizeof(s_name), "%s", s_nnets ? nets[0].ssid : "");
    xSemaphoreGiveRecursive(s_lock);
}

bool rd_wifi_acquire(int timeout_ms)
{
    if (!s_inited) {
        snprintf(s_err, sizeof(s_err), "Wi-Fi not initialised");
        return false;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    s_holders++;
    bool ok = s_state == RD_WIFI_UP && (xEventGroupGetBits(s_ev) & BIT_GOT_IP);
    if (!ok && s_nnets > 0 && (xEventGroupGetBits(s_ev) & BIT_GOT_IP)) {
        ok = true; /* "on" again: the link and its lease are still there */
        s_state = RD_WIFI_UP;
        ESP_LOGI(TAG, "on");
    }
    if (!ok) {
        if (s_nnets == 0) {
            snprintf(s_err, sizeof(s_err), "no Wi-Fi network saved (Settings > Wi-Fi adds one)");
        } else {
            if (!s_started && esp_eth_start(s_eth) == ESP_OK) {
                s_started = true;
            }
            s_state = RD_WIFI_CONNECTING;
            ESP_LOGI(TAG, "connecting (\"%s\" stands for the emulator's Ethernet)", s_name);
            const EventBits_t b = xEventGroupWaitBits(s_ev, BIT_GOT_IP, pdFALSE, pdFALSE,
                                                      pdMS_TO_TICKS(timeout_ms));
            ok = (b & BIT_GOT_IP) != 0;
            if (!ok) {
                snprintf(s_err, sizeof(s_err), "\"%s\": no DHCP lease from QEMU", s_name);
            }
        }
        if (ok) {
            s_state = RD_WIFI_UP;
            s_err[0] = '\0';
            esp_netif_ip_info_t ip;
            if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
                ESP_LOGI(TAG, "up: " IPSTR, IP2STR(&ip.ip));
            }
        } else {
            s_state = s_started ? RD_WIFI_CONNECTING : RD_WIFI_OFF;
            ESP_LOGW(TAG, "no network: %s", s_err);
            if (--s_holders == 0) {
                s_idle_since_ms = now_ms();
            }
        }
    }
    xSemaphoreGiveRecursive(s_lock);
    return ok;
}

/* No backoff here: the emulator's link never goes missing, and the scenarios expect every
 * push to reach the test server. */
bool rd_wifi_acquire_auto(int timeout_ms)
{
    return rd_wifi_acquire(timeout_ms);
}

/* The emulator hears three made-up networks (an open one, and a name that tests the
 * on-screen keyboard's characters); a trial "joins" whatever name is given whose password is
 * not "wrong" (the way tools/qemu/scenarios.py makes a refused password), over the
 * Ethernet link. */
int rd_wifi_scan(rd_wifi_ap_t *out, int max)
{
    static const rd_wifi_ap_t fake[] = {
        {"QEMU-Home", -48, false},
        {"Cafe Open", -63, true},
        {"Neighbour's 2.4", -81, false},
    };
    int n = 0;
    for (; n < max && n < (int)(sizeof(fake) / sizeof(fake[0])); n++) {
        out[n] = fake[n];
    }
    ESP_LOGI(TAG, "scan: %d made-up network(s)", n);
    return n;
}

bool rd_wifi_try(const rd_wifi_net_t *net, int timeout_ms)
{
    if (strcmp(net->password, "wrong") == 0) {
        snprintf(s_err, sizeof(s_err), "\"%s\": password refused (it may have changed)", net->ssid);
        return false;
    }
    /* acquire wants a network in the list; the emulator's link doesn't care which */
    const int saved = s_nnets;
    if (s_nnets == 0) {
        s_nnets = 1;
    }
    const bool ok = rd_wifi_acquire(timeout_ms);
    s_nnets = saved;
    if (ok) {
        snprintf(s_name, sizeof(s_name), "%s", net->ssid);
        rd_wifi_release();
    }
    return ok;
}

void rd_wifi_release(void)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    if (s_holders > 0 && --s_holders == 0) {
        s_idle_since_ms = now_ms();
    }
    xSemaphoreGiveRecursive(s_lock);
}

void rd_wifi_stop(void)
{
    if (!s_inited) {
        return;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    if (s_state != RD_WIFI_OFF) {
        ESP_LOGI(TAG, "off (the emulator keeps the Ethernet link)");
    }
    s_state = RD_WIFI_OFF;
    xSemaphoreGiveRecursive(s_lock);
}

void rd_wifi_poll_idle(void)
{
    if (!s_inited) {
        return;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    const bool idle = s_state != RD_WIFI_OFF && s_holders == 0 &&
                      now_ms() - s_idle_since_ms >= RD_WIFI_IDLE_MS;
    xSemaphoreGiveRecursive(s_lock);
    if (idle) {
        rd_wifi_stop();
    }
}

int rd_wifi_idle_wait_ms(void)
{
    if (!s_inited || s_state == RD_WIFI_OFF) {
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
        snprintf(out, len, "connecting to %s", s_name);
        return;
    }
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(s_netif, &ip);
    snprintf(out, len, "%s (QEMU Ethernet), " IPSTR, s_name, IP2STR(&ip.ip));
}

const char *rd_wifi_last_error(void)
{
    return s_err[0] ? s_err : "no network";
}

bool rd_wifi_time_synced(void)
{
    return false;
}
