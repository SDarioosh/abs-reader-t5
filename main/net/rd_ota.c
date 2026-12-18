/* Firmware updates over Wi-Fi: rd_ota.h. */
#include "rd_ota.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "rd_http_esp.h"
#include "sdkconfig.h"

static const char *TAG = "ota";

#define OTA_TIMEOUT_MS 30000

static int s_status; /* the last HTTP status the update's client saw, 0 = none */

static esp_err_t on_event(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER || e->event_id == HTTP_EVENT_ON_DATA) {
        s_status = esp_http_client_get_status_code(e->client);
    }
    return ESP_OK;
}

static int fail(char *err, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", err);
    return -1;
}

#ifdef CONFIG_RD_UPDATE_URL
#define DEFAULT_URL CONFIG_RD_UPDATE_URL
#else
#define DEFAULT_URL ""
#endif

bool rd_ota_has_source(const char *url)
{
    return (url && url[0]) || DEFAULT_URL[0];
}

static bool url_ok(const char *url, char *err, size_t n)
{
    if (!url || !url[0]) {
        fail(err, n, "no \"update_url\" in config.json");
        return false;
    }
    if (strncmp(url, "https://", 8) == 0) {
        return true;
    }
#if CONFIG_RD_TARGET_QEMU
    if (strncmp(url, "http://", 7) == 0) {
        return true; /* the emulator's test server */
    }
#endif
    fail(err, n, "\"update_url\" must start with https://");
    return false;
}

/* Open the image and read its header. 0, or -1 (err set; nothing left open). */
static int open_image(const char *url, esp_https_ota_handle_t *h, esp_app_desc_t *desc, char *err, size_t n)
{
    /* The default (a GitHub release) is checked against the bundle: ca.pem is for the ABS
     * server and wouldn't verify GitHub. */
    const bool dflt = !url || !url[0];
    if (dflt) {
        url = DEFAULT_URL;
    }
    if (!url_ok(url, err, n)) {
        return -1;
    }
    const char *ca = dflt ? NULL : rd_http_esp_ca_pem();
    esp_http_client_config_t http = {
        .url = url,
        .event_handler = on_event,
        .timeout_ms = OTA_TIMEOUT_MS,
        .buffer_size = 4096,
        .buffer_size_tx = 2048,
        .keep_alive_enable = true,
        .cert_pem = ca,
        .crt_bundle_attach = ca ? NULL : esp_crt_bundle_attach,
    };
    const esp_https_ota_config_t cfg = {.http_config = &http};
    s_status = 0;
    *h = NULL;
    esp_err_t e = esp_https_ota_begin(&cfg, h);
    if (e != ESP_OK) {
        if (s_status >= 400) {
            return fail(err, n, "the update server answered HTTP %d", s_status);
        }
        return fail(err, n, "couldn't reach the update server (%s)", esp_err_to_name(e));
    }
    e = esp_https_ota_get_img_desc(*h, desc);
    if (e != ESP_OK) {
        esp_https_ota_abort(*h);
        *h = NULL;
        return fail(err, n, "that file isn't a firmware image (%s)", esp_err_to_name(e));
    }
    const esp_app_desc_t *run = esp_app_get_description();
    if (strncmp(desc->project_name, run->project_name, sizeof(desc->project_name)) != 0) {
        esp_https_ota_abort(*h);
        *h = NULL;
        return fail(err, n, "that file is firmware for \"%.32s\", not this reader", desc->project_name);
    }
    return 0;
}

int rd_ota_check(const char *url, rd_ota_info_t *info, char *err, size_t err_len)
{
    memset(info, 0, sizeof(*info));
    esp_https_ota_handle_t h;
    esp_app_desc_t desc;
    if (open_image(url, &h, &desc, err, err_len) != 0) {
        return -1;
    }
    esp_https_ota_abort(h); /* only the header was read: no slot was touched */
    snprintf(info->version, sizeof(info->version), "%.31s", desc.version);
    info->same = memcmp(desc.app_elf_sha256, esp_app_get_description()->app_elf_sha256,
                        sizeof(desc.app_elf_sha256)) == 0;
    ESP_LOGI(TAG, "the update has %s%s (running %s)", info->version, info->same ? ", this build" : "",
             rd_ota_version());
    return 0;
}

int rd_ota_install(const char *url, const char *want_version, rd_ota_progress_fn progress,
                   void *arg, char *err, size_t err_len)
{
    esp_https_ota_handle_t h;
    esp_app_desc_t desc;
    if (open_image(url, &h, &desc, err, err_len) != 0) {
        return -1;
    }
    if (want_version && want_version[0] && strncmp(desc.version, want_version, sizeof(desc.version)) != 0) {
        esp_https_ota_abort(h);
        return fail(err, err_len, "the file changed to version %.31s since the check", desc.version);
    }
    ESP_LOGI(TAG, "installing %s", desc.version);
    const int total = esp_https_ota_get_image_size(h);
    esp_err_t e;
    while ((e = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        if (progress && !progress(esp_https_ota_get_image_len_read(h), total, arg)) {
            esp_https_ota_abort(h);
            ESP_LOGI(TAG, "cancelled: the running firmware stays");
            return -2;
        }
    }
    if (e != ESP_OK) {
        esp_https_ota_abort(h);
        return fail(err, err_len, "download interrupted (%s)", esp_err_to_name(e));
    }
    if (!esp_https_ota_is_complete_data_received(h)) {
        esp_https_ota_abort(h);
        return fail(err, err_len, "the download ended early");
    }
    e = esp_https_ota_finish(h); /* checks the image, then makes it the one to boot */
    if (e == ESP_ERR_OTA_VALIDATE_FAILED) {
        return fail(err, err_len, "the downloaded image is damaged");
    }
    if (e != ESP_OK) {
        return fail(err, err_len, "couldn't finish the update (%s)", esp_err_to_name(e));
    }
    ESP_LOGI(TAG, "%s installed: runs after the restart", desc.version);
    return 0;
}

void rd_ota_confirm(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
            ESP_LOGI(TAG, "%s started: kept (no rollback)", rd_ota_version());
        }
    }
}

const char *rd_ota_version(void)
{
    return esp_app_get_description()->version;
}
