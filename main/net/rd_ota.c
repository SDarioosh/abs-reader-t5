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
#include "rd_sd.h"
#include "sdkconfig.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "ota";

#define OTA_TIMEOUT_MS 30000
/* The files next to the image: a checksum line, the release notes (a CHANGELOG section). */
#define SHA_FILE_MAX 160
#define NOTES_FILE_MAX 8192
#define NOTES_SHOWN 150 /* characters of notes the Install dialog has room for */
#define DICT_LIST_MAX 2048
#define DICT_BUF 4096
#define DICT_REDIRECTS 5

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

/* ---- the dictionary next to the image ---- */

static int file_sha(const char *path, uint8_t out[32])
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf = f ? malloc(DICT_BUF) : NULL;
    if (!buf) {
        if (f) {
            fclose(f);
        }
        return -1;
    }
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int rc = mbedtls_sha256_starts(&ctx, 0);
    size_t n;
    while (rc == 0 && (n = fread(buf, 1, DICT_BUF, f)) > 0) {
        rc = mbedtls_sha256_update(&ctx, buf, n);
    }
    if (rc == 0 && ferror(f)) {
        rc = -1;
    }
    if (rc == 0) {
        rc = mbedtls_sha256_finish(&ctx, out);
    }
    mbedtls_sha256_free(&ctx);
    free(buf);
    fclose(f);
    return rc == 0 ? 0 : -1;
}

/* Hash the first `have` bytes of part into ctx (a download stopped partway, to continue). */
static int hash_part(const char *part, int64_t have, mbedtls_sha256_context *ctx, uint8_t *buf)
{
    FILE *f = fopen(part, "rb");
    if (!f) {
        return -1;
    }
    int64_t left = have;
    while (left > 0) {
        const size_t want = left > DICT_BUF ? DICT_BUF : (size_t)left;
        if (fread(buf, 1, want, f) != want) {
            break;
        }
        mbedtls_sha256_update(ctx, buf, want);
        left -= (int64_t)want;
    }
    fclose(f);
    return left == 0 ? 0 : -1;
}

/* GET url into part, hashing on the way. 0, -1 (err set), -2 cancelled. *done grows by the
 * bytes of the file. A part left by an earlier try is continued with a Range request (it is
 * kept when a try is cancelled or the connection drops); *resumed says so, for the caller to
 * fetch the file whole once if the result doesn't match. */
static int dict_get(const char *url, const char *ca, const char *part, uint8_t sha[32], int64_t *done,
                    bool *resumed, rd_ota_progress_fn progress, void *arg, char *err, size_t n)
{
    *resumed = false;
    esp_http_client_config_t http = {
        .url = url,
        .timeout_ms = OTA_TIMEOUT_MS,
        .buffer_size = 4096, /* GitHub's redirect carries a long signed address */
        .buffer_size_tx = 2048,
        .keep_alive_enable = true,
        .cert_pem = ca,
        .crt_bundle_attach = ca ? NULL : esp_crt_bundle_attach,
    };
    esp_http_client_handle_t c = esp_http_client_init(&http);
    uint8_t *buf = c ? malloc(DICT_BUF) : NULL;
    if (!buf) {
        if (c) {
            esp_http_client_cleanup(c);
        }
        return fail(err, n, "out of memory");
    }
    int rc = -1, status = 0;
    bool keep = false; /* the part is a good start of the file: kept for the next try */
    FILE *f = NULL;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    struct stat st;
    int64_t have = stat(part, &st) == 0 ? (int64_t)st.st_size : 0;
    char range[40];
    if (have > 0) {
        snprintf(range, sizeof(range), "bytes=%lld-", (long long)have);
        esp_http_client_set_header(c, "Range", range);
    }
    for (int hops = 0;; hops++) {
        const esp_err_t e = esp_http_client_open(c, 0);
        if (e != ESP_OK || esp_http_client_fetch_headers(c) < 0) {
            keep = have > 0;
            fail(err, n, "couldn't reach the update server (%s)", esp_err_to_name(e));
            goto out;
        }
        status = esp_http_client_get_status_code(c);
        const bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        const bool unsatisfiable = status == 416 && have > 0; /* the part is longer than the file */
        if ((!redirect && !unsatisfiable) || hops >= DICT_REDIRECTS) {
            break;
        }
        while (esp_http_client_read(c, (char *)buf, DICT_BUF) > 0) {
            /* the answer's body, read away before the next request */
        }
        if (unsatisfiable) {
            unlink(part);
            have = 0;
            esp_http_client_delete_header(c, "Range");
        } else if (esp_http_client_set_redirection(c) != ESP_OK) {
            keep = have > 0;
            fail(err, n, "the update server's redirect couldn't be followed");
            goto out;
        }
    }
    if (status != 200 && !(status == 206 && have > 0)) {
        keep = have > 0;
        fail(err, n, "the update server answered HTTP %d", status);
        goto out;
    }
    if (mbedtls_sha256_starts(&ctx, 0) != 0) {
        fail(err, n, "couldn't check the download");
        goto out;
    }
    if (status == 206) {
        if (hash_part(part, have, &ctx, buf) != 0) {
            fail(err, n, "couldn't read the card");
            goto out;
        }
        ESP_LOGI(TAG, "dictionary: going on after %lld bytes", (long long)have);
        *resumed = true;
        *done += have;
    }
    f = fopen(part, status == 206 ? "ab" : "wb"); /* a 200 is the whole file: from the start */
    if (!f) {
        fail(err, n, "couldn't write to the card (%s)", strerror(errno));
        goto out;
    }
    for (;;) {
        const int got = esp_http_client_read(c, (char *)buf, DICT_BUF);
        if (got < 0) {
            keep = true;
            fail(err, n, "download interrupted");
            goto out;
        }
        if (got == 0) {
            if (!esp_http_client_is_complete_data_received(c)) {
                keep = true;
                fail(err, n, "the download ended early");
                goto out;
            }
            break;
        }
        if (fwrite(buf, 1, (size_t)got, f) != (size_t)got) {
            fail(err, n, "couldn't write to the card (is it full?)");
            goto out;
        }
        mbedtls_sha256_update(&ctx, buf, (size_t)got);
        *done += got;
        if (progress && !progress(*done, -1, arg)) {
            keep = true;
            rc = -2;
            goto out;
        }
    }
    if (fclose(f) != 0) {
        f = NULL;
        fail(err, n, "couldn't write to the card (is it full?)");
        goto out;
    }
    f = NULL;
    rc = mbedtls_sha256_finish(&ctx, sha) == 0 ? 0 : fail(err, n, "couldn't check the download");
out:
    mbedtls_sha256_free(&ctx);
    if (f && fclose(f) != 0) {
        keep = false;
    }
    if (rc != 0 && !keep) {
        unlink(part);
    }
    free(buf);
    esp_http_client_cleanup(c);
    return rc;
}

int rd_ota_dict_install(const char *url, const char *dir, rd_ota_progress_fn progress, void *arg,
                        char *err, size_t err_len)
{
    const bool dflt = !url || !url[0];
    const char *base = dflt ? DEFAULT_URL : url;
    if (!url_ok(base, err, err_len)) {
        return -1;
    }
    char *list = malloc(DICT_LIST_MAX);
    rd_ota_dict_file_t *files = calloc(RD_OTA_DICT_MAX_FILES, sizeof(*files));
    char *addr = malloc(512), *path = malloc(160), *part = malloc(168);
    int rc = -1;
    if (!list || !files || !addr || !path || !part) {
        fail(err, err_len, "out of memory");
        goto out;
    }
    const int len = fetch_small(url, RD_OTA_DICT_SUFFIX, list, DICT_LIST_MAX);
    if (len == 0) {
        ESP_LOGI(TAG, "dictionary: none published next to the image");
        rc = 1;
        goto out;
    }
    if (len < 0) {
        fail(err, err_len, "couldn't read the release's dictionary list");
        goto out;
    }
    const int nf = rd_ota_dict_parse(list, (size_t)len, files, RD_OTA_DICT_MAX_FILES);
    if (nf <= 0) {
        fail(err, err_len, "the release's dictionary list is damaged");
        goto out;
    }
    if (rd_fs_mkdirs(dir) != 0) {
        fail(err, err_len, "couldn't make the folder %s", dir);
        goto out;
    }
    const char *ca = dflt ? NULL : rd_http_esp_ca_pem();
    int64_t done = 0;
    int fetched = 0;
    for (int i = 0; i < nf; i++) {
        snprintf(path, 160, "%s/%s", dir, files[i].name);
        snprintf(part, 168, "%s.part", path);
        uint8_t got[32];
        if (rd_fs_exists(path) && file_sha(path, got) == 0 && rd_ota_sha_equal(got, files[i].sha)) {
            continue; /* there from an install stopped halfway */
        }
        if (rd_ota_neighbour_url(base, files[i].name, addr, 512) != 0) {
            fail(err, err_len, "the update address is too long");
            goto out;
        }
        ESP_LOGI(TAG, "dictionary: getting %s", files[i].name);
        bool resumed = false;
        for (int whole = 0;; whole++) {
            rc = dict_get(addr, ca, part, got, &done, &resumed, progress, arg, err, err_len);
            if (rc != 0 || rd_ota_sha_equal(got, files[i].sha) || !resumed || whole) {
                break;
            }
            /* continued from an earlier try's part that wasn't this file's start (a new
             * release meanwhile): once more from the beginning */
            ESP_LOGW(TAG, "dictionary: %s continued doesn't match, getting it whole", files[i].name);
            unlink(part);
        }
        if (rc != 0) {
            if (rc == -2) {
                ESP_LOGI(TAG, "dictionary: stopped (%lld bytes so far, kept)", (long long)done);
            }
            goto out;
        }
        rc = -1;
        if (!rd_ota_sha_equal(got, files[i].sha)) {
            unlink(part);
            fail(err, err_len, "%s doesn't match the release (damaged on the way)", files[i].name);
            goto out;
        }
        unlink(path);
        if (rename(part, path) != 0) {
            unlink(part);
            fail(err, err_len, "couldn't write to the card (%s)", strerror(errno));
            goto out;
        }
        fetched++;
    }
    rc = 0;
    rd_log_event("dictionary installed: %d files (%d fetched, %lld bytes)", nf, fetched, (long long)done);
out:
    free(list);
    free(files);
    free(addr);
    free(path);
    free(part);
    return rc;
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
