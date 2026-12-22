/* Firmware updates over Wi-Fi: rd_ota.h. */
#include "rd_ota.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "mbedtls/sha256.h"
#include "rd_http_esp.h"
#include "rd_log.h"
#include "rd_ota_util.h"
#include "sdkconfig.h"

static const char *TAG = "ota";

#define OTA_TIMEOUT_MS 30000
/* The files next to the image: a checksum line, the release notes (a CHANGELOG section). */
#define SHA_FILE_MAX 160
#define NOTES_FILE_MAX 8192
#define NOTES_SHOWN 150 /* characters of notes the Install dialog has room for */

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

/* ---- the small files next to the image ---- */

typedef struct {
    char *buf;
    size_t len, cap;
    bool too_big;
} small_t;

static esp_err_t on_small(esp_http_client_event_t *e)
{
    small_t *b = e->user_data;
    const int status = esp_http_client_get_status_code(e->client);
    /* only the final answer's body: a redirect's (GitHub sends one first) is not the file */
    if (e->event_id == HTTP_EVENT_ON_DATA && b && status >= 200 && status < 300) {
        if (b->len + (size_t)e->data_len >= b->cap) {
            b->too_big = true;
        } else {
            memcpy(b->buf + b->len, e->data, (size_t)e->data_len);
            b->len += (size_t)e->data_len;
        }
    }
    return ESP_OK;
}

/* GET the file published next to the image at img_url (url_ok's rules; the default against
 * the bundle, an update_url against ca.pem when there is one) into out. Returns its length,
 * 0 when the server has none (404: an older release), -1 when it couldn't be read. */
static int fetch_small(const char *img_url, const char *suffix, char *out, size_t cap)
{
    const bool dflt = !img_url || !img_url[0];
    const char *base = dflt ? DEFAULT_URL : img_url;
    char url[512], err[8];
    if (!url_ok(base, err, sizeof(err)) || rd_ota_sibling_url(base, suffix, url, sizeof(url)) != 0) {
        return -1;
    }
    small_t b = {.buf = out, .cap = cap};
    const char *ca = dflt ? NULL : rd_http_esp_ca_pem();
    esp_http_client_config_t http = {
        .url = url,
        .event_handler = on_small,
        .user_data = &b,
        .timeout_ms = 15000,
        .buffer_size = 4096, /* GitHub's redirect carries a long signed address */
        .buffer_size_tx = 2048,
        .cert_pem = ca,
        .crt_bundle_attach = ca ? NULL : esp_crt_bundle_attach,
    };
    esp_http_client_handle_t c = esp_http_client_init(&http);
    if (!c) {
        return -1;
    }
    const esp_err_t e = esp_http_client_perform(c);
    const int status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (e != ESP_OK) {
        return -1;
    }
    if (status == 404) {
        return 0;
    }
    if (status < 200 || status >= 300 || b.too_big) {
        return -1;
    }
    out[b.len] = '\0';
    return (int)b.len;
}

int rd_ota_notes(const char *url, char *out, size_t len)
{
    if (!out || len == 0) {
        return 0;
    }
    out[0] = '\0';
    char *md = malloc(NOTES_FILE_MAX);
    if (!md) {
        return 0;
    }
    const int n = fetch_small(url, RD_OTA_NOTES_SUFFIX, md, NOTES_FILE_MAX);
    const size_t shown = n > 0 ? rd_ota_notes_shorten(md, (size_t)n, out, len, NOTES_SHOWN) : 0;
    free(md);
    ESP_LOGI(TAG, "release notes: %s", shown ? "found" : n == 0 ? "none published" : "not readable");
    return (int)shown;
}

/* The release's checksum of abs_reader_t5.bin. false when it has none (or it can't be read):
 * then the image's own checks decide, as for releases made before checksums were published. */
static bool release_sha(const char *url, uint8_t out[32])
{
    char txt[SHA_FILE_MAX];
    const int n = fetch_small(url, RD_OTA_SHA_SUFFIX, txt, sizeof(txt));
    if (n > 0 && rd_ota_parse_sha256(txt, (size_t)n, out) == 0) {
        return true;
    }
    ESP_LOGI(TAG, "no checksum file %s: the image's own checks only", n == 0 ? "published" : "readable");
    return false;
}

/* SHA-256 of the first len bytes written to the update slot: the file as downloaded. */
static int written_sha(size_t len, uint8_t out[32])
{
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL);
    uint8_t *buf = malloc(4096);
    if (!p || !buf || len > p->size) {
        free(buf);
        return -1;
    }
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int rc = mbedtls_sha256_starts(&ctx, 0);
    for (size_t off = 0; rc == 0 && off < len; off += 4096) {
        const size_t n = len - off < 4096 ? len - off : 4096;
        rc = esp_partition_read(p, off, buf, n) == ESP_OK ? mbedtls_sha256_update(&ctx, buf, n) : -1;
    }
    if (rc == 0) {
        rc = mbedtls_sha256_finish(&ctx, out);
    }
    mbedtls_sha256_free(&ctx);
    free(buf);
    return rc == 0 ? 0 : -1;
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
    uint8_t want_sha[32];
    const bool have_sha = release_sha(url, want_sha);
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
    if (have_sha) {
        /* Before the image is made bootable: the bytes in the slot must be the release's. */
        uint8_t got[32];
        const int len = esp_https_ota_get_image_len_read(h);
        if (len <= 0 || written_sha((size_t)len, got) != 0) {
            esp_https_ota_abort(h);
            return fail(err, err_len, "couldn't check the download");
        }
        if (!rd_ota_sha_equal(got, want_sha)) {
            esp_https_ota_abort(h);
            return fail(err, err_len, "the download doesn't match the release (damaged on the way)");
        }
        ESP_LOGI(TAG, "checksum matches the release");
    }
    e = esp_https_ota_finish(h); /* checks the image, then makes it the one to boot */
    if (e == ESP_ERR_OTA_VALIDATE_FAILED) {
        return fail(err, err_len, "the downloaded image is damaged");
    }
    if (e != ESP_OK) {
        return fail(err, err_len, "couldn't finish the update (%s)", esp_err_to_name(e));
    }
    rd_log_event("update %s installed%s: runs after the restart", desc.version, have_sha ? " (checksum ok)" : "");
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
