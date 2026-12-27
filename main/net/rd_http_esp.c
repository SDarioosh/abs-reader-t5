#include "rd_http_esp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "http";

#define DEFAULT_TIMEOUT_MS 15000
#define DOWNLOAD_TIMEOUT_MS 30000
#define READ_STEP_MS 3000
#define MAX_REDIRECTS 5
/* ABS access tokens are JWTs of ~250-700 bytes and refresh tokens as long; with Cloudflare
 * Access headers a request header block passes 2 KB. */
#define TX_BUF 4096
#define RX_BUF 4096
#define CHUNK 16384

static char *s_ca_pem; /* NULL: the certificate bundle */

/* One connection kept between the requests of a job (network task only): a TLS handshake
 * costs about 1.4 s. Kept only after a whole answer was read; rd_http_esp_close() ends it. */
static esp_http_client_handle_t s_held;
static char s_held_origin[300]; /* "https://host:port" it is connected to */
static bool s_conn_close;       /* the last answer said "Connection: close" */
static bool s_no_reuse;         /* this server refused a request on a kept connection */

void rd_http_esp_init(const char *ca_pem_path)
{
    /* Read again on the UI task (Retry, phone setup) while a request may be using the old
     * text, which esp_http_client doesn't copy: unchanged text stays, changed text is left
     * allocated (rare, a few KB). */
    char *old = s_ca_pem;
    FILE *f = ca_pem_path ? fopen(ca_pem_path, "rb") : NULL;
    if (!f) {
        s_ca_pem = NULL;
        ESP_LOGI(TAG, "HTTPS: ESP-IDF certificate bundle");
        return;
    }
    char *pem = NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0 && n < 64 * 1024) {
        pem = malloc((size_t)n + 1);
        if (pem && fread(pem, 1, (size_t)n, f) == (size_t)n) {
            pem[n] = '\0'; /* mbedtls wants the PEM NUL-terminated */
        } else {
            free(pem);
            pem = NULL;
        }
    }
    fclose(f);
    if (pem && old && strcmp(pem, old) == 0) {
        free(pem);
    } else {
        s_ca_pem = pem;
    }
    ESP_LOGI(TAG, "HTTPS: %s", s_ca_pem ? "ca.pem from the SD card only" : "ca.pem unreadable, using the bundle");
}

bool rd_http_esp_custom_ca(void)
{
    return s_ca_pem != NULL;
}

const char *rd_http_esp_ca_pem(void)
{
    return s_ca_pem;
}

static esp_err_t on_event(esp_http_client_event_t *e)
{
    rd_http_resp_t *resp = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
        strcasecmp(e->header_key, "Connection") == 0 && strcasecmp(e->header_value, "close") == 0) {
        s_conn_close = true;
    }
    if (e->event_id == HTTP_EVENT_ON_HEADER && resp && e->header_key && e->header_value &&
        strcasecmp(e->header_key, "Date") == 0) {
        snprintf(resp->date, sizeof(resp->date), "%s", e->header_value);
    }
    /* response headers only reach us here (esp_http_client_get_header reads the request's) */
    if (e->event_id == HTTP_EVENT_ON_HEADER && resp && e->header_key && e->header_value &&
        strcasecmp(e->header_key, "Content-Range") == 0) {
        long long from = -1;
        if (sscanf(e->header_value, "bytes %lld-", &from) == 1 && from >= 0) {
            resp->range_from = from;
        }
    }
    return ESP_OK;
}

static esp_http_client_method_t method_of(const char *m)
{
    if (!m || strcmp(m, "GET") == 0) {
        return HTTP_METHOD_GET;
    }
    if (strcmp(m, "POST") == 0) {
        return HTTP_METHOD_POST;
    }
    if (strcmp(m, "PATCH") == 0) {
        return HTTP_METHOD_PATCH;
    }
    if (strcmp(m, "DELETE") == 0) {
        return HTTP_METHOD_DELETE;
    }
    if (strcmp(m, "PUT") == 0) {
        return HTTP_METHOD_PUT;
    }
    return HTTP_METHOD_HEAD;
}

/* "https://host:port/path" -> "host:port" (lower-case compare is the caller's). */
static void host_of(const char *url, char *out, size_t len)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t n = strcspn(p, "/?#");
    const char *at = memchr(p, '@', n); /* userinfo is not part of the host */
    if (at) {
        n -= (size_t)(at + 1 - p);
        p = at + 1;
    }
    if (n >= len) {
        n = len - 1;
    }
    memcpy(out, p, n);
    out[n] = '\0';
}

static void set_error(rd_http_resp_t *resp, const char *what, esp_err_t err)
{
    snprintf(resp->error, sizeof(resp->error), "%s: %s", what, esp_err_to_name(err));
}

void rd_http_esp_close(void)
{
    if (s_held) {
        esp_http_client_cleanup(s_held);
        s_held = NULL;
    }
}

/* "https://host:port" of url; false when it doesn't fit (then the connection isn't kept). */
static bool origin_of(const char *url, char *out, size_t len)
{
    const char *p = strstr(url, "://");
    const size_t n = p ? (size_t)(p + 3 - url) + strcspn(p + 3, "/?#") : 0;
    if (n == 0 || n >= len) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, url, n);
    out[n] = '\0';
    return true;
}

/* Done with c: keep its connection for the next request, or close it. Kept only when the
 * answer was read to its end (what is left would be taken for the next answer's start). */
static void finish(esp_http_client_handle_t c, const rd_http_req_t *req, bool keep)
{
    if (!keep || s_conn_close || s_no_reuse || !s_held_origin[0] || !esp_http_client_is_complete_data_received(c)) {
        esp_http_client_cleanup(c);
        return;
    }
    for (int i = 0; i < req->nheaders && i < RD_HTTP_MAX_HEADERS; i++) {
        if (req->headers[i].name) {
            esp_http_client_delete_header(c, req->headers[i].name);
        }
    }
    esp_http_client_delete_header(c, "Content-Type");
    esp_http_client_delete_header(c, "Range");
    esp_http_client_set_user_data(c, NULL); /* the caller's resp goes away */
    s_held = c;
}

/* Open the request and read the response headers, following redirects. On success the
 * client is positioned at the body of the final response and *out holds it. */
static int open_request(const rd_http_req_t *req, rd_http_resp_t *resp, int timeout_ms, const char *range,
                        esp_http_client_handle_t *out)
{
    memset(resp, 0, sizeof(*resp));
    resp->content_length = -1;
    resp->range_from = -1;
    const esp_http_client_config_t cfg = {
        .url = req->url,
        .event_handler = on_event,
        .user_data = resp,
        .timeout_ms = timeout_ms,
        .buffer_size = RX_BUF,
        .buffer_size_tx = TX_BUF,
        .disable_auto_redirect = true,
        /* Only the SSL transport reads these, so set them for http:// too: a redirect to
         * https:// is then checked the same way. */
        .cert_pem = s_ca_pem,
        .crt_bundle_attach = s_ca_pem ? NULL : esp_crt_bundle_attach,
    };
    /* A POST (sign-in, token refresh) must not be sent twice, and a kept connection may turn
     * out closed only once it is used: always a new one. The rest can be repeated. */
    const bool post = req->method && strcmp(req->method, "POST") == 0;
    char origin[sizeof(s_held_origin)];
    const bool keepable = origin_of(req->url, origin, sizeof(origin)) && !post;
    if (s_held && (!keepable || strcmp(origin, s_held_origin) != 0)) {
        rd_http_esp_close();
    }
    snprintf(s_held_origin, sizeof(s_held_origin), "%s", keepable ? origin : "");
    esp_http_client_handle_t c = s_held;
    s_held = NULL; /* this request's now: finish() keeps it again */
    bool reused = c != NULL;
    if (reused && esp_http_client_set_url(c, req->url) != ESP_OK) {
        esp_http_client_cleanup(c);
        c = NULL;
        reused = false;
    }
    if (c) {
        esp_http_client_set_user_data(c, resp);
        esp_http_client_set_timeout_ms(c, timeout_ms);
    } else {
        c = esp_http_client_init(&cfg);
    }
    if (!c) {
        snprintf(resp->error, sizeof(resp->error), "out of memory");
        return -1;
    }
    esp_http_client_set_method(c, method_of(req->method));
    for (int i = 0; i < req->nheaders && i < RD_HTTP_MAX_HEADERS; i++) {
        if (req->headers[i].name && req->headers[i].value) {
            esp_http_client_set_header(c, req->headers[i].name, req->headers[i].value);
        }
    }
    if (req->content_type) {
        esp_http_client_set_header(c, "Content-Type", req->content_type);
    }
    if (range) {
        esp_http_client_set_header(c, "Range", range); /* not secret: kept across hosts */
    }
    const char *body = req->body;
    size_t body_len = req->body ? req->body_len : 0;
    char host0[128], host[128], url[512];
    host_of(req->url, host0, sizeof(host0));
    for (int redirects = 0;; redirects++) {
        s_conn_close = false;
        esp_err_t err = esp_http_client_open(c, (int)body_len);
        if (err != ESP_OK && reused) {
            /* the server had closed the kept connection: once more on a new one */
            reused = false;
            esp_http_client_close(c);
            redirects--;
            continue;
        }
        if (err != ESP_OK) {
            set_error(resp, "connect", err);
            esp_http_client_cleanup(c);
            return -1;
        }
        size_t sent = 0;
        while (sent < body_len) {
            const int w = esp_http_client_write(c, body + sent, (int)(body_len - sent));
            if (w <= 0) {
                break;
            }
            sent += (size_t)w;
        }
        const bool sent_all = sent == body_len;
        const int64_t got = sent_all ? esp_http_client_fetch_headers(c) : -1;
        if (got < 0) {
            /* closed under us, not a slow server: waiting out a second timeout helps nobody */
            if (reused && got != -ESP_ERR_HTTP_EAGAIN) {
                reused = false;
                esp_http_client_close(c);
                redirects--;
                continue;
            }
            snprintf(resp->error, sizeof(resp->error), "%s", sent_all ? "no response (timeout or connection closed)"
                                                                   : "send failed");
            esp_http_client_cleanup(c);
            return -1;
        }
        const int status = esp_http_client_get_status_code(c);
        if (reused && status == 400) {
            /* seen with an nginx front end (docs/BATTERY-BENCH.md, M3): a request it takes on
             * a new connection. Not processed, so ask again on one, and stop reusing. */
            ESP_LOGW(TAG, "400 on a kept connection: a new one for each request from now on");
            s_no_reuse = true;
            reused = false;
            esp_http_client_handle_t fresh = NULL;
            esp_http_client_cleanup(c);
            const int rc = open_request(req, resp, timeout_ms, range, &fresh);
            *out = fresh;
            return rc;
        }
        reused = false; /* it answered: the connection is live */
        const bool redirect = status == 301 || status == 302 || status == 303 || status == 307 ||
                              status == 308;
        if (!redirect || redirects >= MAX_REDIRECTS) {
            resp->status = status;
            resp->content_length =
                esp_http_client_is_chunked_response(c) ? -1 : esp_http_client_get_content_length(c);
            *out = c;
            return 0;
        }
        s_held_origin[0] = '\0'; /* what follows is another address: not kept */
        char junk[128];
        while (esp_http_client_read(c, junk, sizeof(junk)) > 0) {
            /* read, not esp_http_client_flush_response: that leaves the redirect's body in the
             * client, in front of the next answer from the same host */
        }
        if (esp_http_client_set_redirection(c) != ESP_OK) {
            /* a redirect without a Location: hand it to the caller as it is */
            resp->status = status;
            *out = c;
            return 0;
        }
        esp_http_client_get_url(c, url, sizeof(url));
        host_of(url, host, sizeof(host));
        if (strcasecmp(host, host0) != 0) {
            /* The request's own headers (Authorization, x-refresh-token, Cloudflare Access)
             * belong to the ABS server: never send them to another host. */
            for (int i = 0; i < req->nheaders && i < RD_HTTP_MAX_HEADERS; i++) {
                if (req->headers[i].name) {
                    esp_http_client_delete_header(c, req->headers[i].name);
                }
            }
            ESP_LOGI(TAG, "redirect %d to another host: request headers dropped", status);
        }
        if (status == 303 || ((status == 301 || status == 302) && body_len > 0)) {
            /* as browsers do: the redirected request is a GET without the body */
            esp_http_client_set_method(c, HTTP_METHOD_GET);
            esp_http_client_delete_header(c, "Content-Type");
            body = NULL;
            body_len = 0;
        }
        /* a fresh connection: the server may have closed this one after the redirect */
        esp_http_client_close(c);
    }
}

/* Response bodies (JSON pages up to a few hundred KB) go to PSRAM: the internal RAM is kept
 * for the SD card's DMA and the radio. The caller frees with free(), which takes either. */
static void *body_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

static void *body_grow(void *old, size_t n)
{
    void *p = heap_caps_realloc(old, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : realloc(old, n);
}

static int http_request(void *ctx, const rd_http_req_t *req, size_t max_body, rd_http_resp_t *resp)
{
    (void)ctx;
    esp_http_client_handle_t c = NULL;
    const int timeout = req->timeout_ms > 0 ? req->timeout_ms : DEFAULT_TIMEOUT_MS;
    if (open_request(req, resp, timeout, NULL, &c) != 0) {
        ESP_LOGW(TAG, "%s: %s", req->method ? req->method : "GET", resp->error);
        return -1;
    }
    if (resp->content_length > (int64_t)max_body) {
        snprintf(resp->error, sizeof(resp->error), "response too large (%lld bytes)",
                 (long long)resp->content_length);
        esp_http_client_cleanup(c);
        resp->status = 0;
        return -1;
    }
    size_t cap = resp->content_length > 0 ? (size_t)resp->content_length + 1 : 4096;
    char *buf = body_alloc(cap);
    size_t len = 0;
    int rc = 0;
    while (buf) {
        if (len + 1 >= cap) {
            if (cap > max_body) {
                snprintf(resp->error, sizeof(resp->error), "response larger than %u bytes",
                         (unsigned)max_body);
                rc = -1;
                break;
            }
            size_t ncap = cap * 2 > max_body + 1 ? max_body + 1 : cap * 2;
            char *nb = body_grow(buf, ncap);
            if (!nb) {
                free(buf);
                buf = NULL;
                break;
            }
            buf = nb;
            cap = ncap;
        }
        const int n = esp_http_client_read(c, buf + len, (int)(cap - 1 - len));
        if (n < 0) {
            snprintf(resp->error, sizeof(resp->error), "read failed (%d)", n);
            rc = -1;
            break;
        }
        if (n == 0) {
            if (esp_http_client_is_complete_data_received(c) || resp->content_length < 0) {
                break;
            }
            snprintf(resp->error, sizeof(resp->error), "connection closed early");
            rc = -1;
            break;
        }
        len += (size_t)n;
    }
    finish(c, req, buf && rc == 0);
    if (!buf) {
        snprintf(resp->error, sizeof(resp->error), "out of memory");
        resp->status = 0;
        return -1;
    }
    if (rc != 0) {
        free(buf);
        resp->status = 0;
        ESP_LOGW(TAG, "%s: %s", req->method ? req->method : "GET", resp->error);
        return -1;
    }
    buf[len] = '\0';
    resp->body = buf;
    resp->body_len = len;
    ESP_LOGD(TAG, "%s -> %d, %u bytes", req->method ? req->method : "GET", resp->status, (unsigned)len);
    return 0;
}

static int http_download(void *ctx, const rd_http_req_t *req, const char *dest_path,
                         rd_http_progress_fn progress, void *arg, rd_http_resp_t *resp)
{
    (void)ctx;
    char part[264];
    snprintf(part, sizeof(part), "%s.part", dest_path);
    int64_t have = 0; /* bytes of an earlier attempt to continue from */
    struct stat st;
    if (req->resume && stat(part, &st) == 0 && st.st_size > 0) {
        have = (int64_t)st.st_size;
    } else {
        unlink(part);
    }
    esp_http_client_handle_t c = NULL;
    for (;;) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%lld-", (long long)have);
        if (open_request(req, resp, req->timeout_ms > 0 ? req->timeout_ms : DOWNLOAD_TIMEOUT_MS,
                         have > 0 ? range : NULL, &c) != 0) {
            ESP_LOGW(TAG, "download: %s", resp->error);
            return -1; /* the .part stays for the next attempt */
        }
        if (have > 0 && resp->status == 206) {
            /* the rest only if it starts where the .part ends ("bytes <from>-<to>/<size>") */
            if (resp->range_from == have) {
                break;
            }
        } else if (have == 0 || resp->status == 200) {
            break; /* the whole file (again), or an error status for the caller */
        }
        /* the .part doesn't fit what the server has now (a 206 from elsewhere, 416, or an
         * error answer to the Range itself: Audiobookshelf answers 500 when the .part already
         * holds the whole file): start again from byte 0, once */
        ESP_LOGW(TAG, "download: can't continue at %lld bytes (%d): from the start", (long long)have, resp->status);
        esp_http_client_cleanup(c);
        unlink(part);
        have = 0;
    }
    if (resp->status < 200 || resp->status > 299) {
        char junk[256]; /* a cover's 404 page is short: read it, so the connection stays */
        for (int i = 0; i < 16 && esp_http_client_read(c, junk, sizeof(junk)) > 0; i++) {
        }
        finish(c, req, true);
        return 0; /* the caller reads the status; the .part (if any) stays */
    }
    const bool cont = resp->status == 206;
    if (cont) {
        ESP_LOGI(TAG, "download: continuing at %lld bytes", (long long)have);
        if (resp->content_length >= 0) {
            resp->content_length += have; /* the whole file, as progress and the end check count */
        }
    } else {
        have = 0;
    }
    FILE *f = fopen(part, cont ? "ab" : "wb");
    /* An internal-RAM buffer: the SD card's SPI DMA reads it without a bounce copy. */
    char *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) {
        buf = malloc(CHUNK);
    }
    int rc = 0;
    if (!f || !buf) {
        snprintf(resp->error, sizeof(resp->error), !f ? "can't write to the SD card" : "out of memory");
        resp->storage_error = !f;
        rc = -1;
    }
    int64_t done = have;
    /* A stalled server: wait in short steps, so that a cancel doesn't take the whole timeout. */
    const int limit = req->timeout_ms > 0 ? req->timeout_ms : DOWNLOAD_TIMEOUT_MS;
    int idle = 0;
    esp_http_client_set_timeout_ms(c, READ_STEP_MS);
    while (rc == 0) {
        const int n = esp_http_client_read(c, buf, CHUNK);
        if (n == -ESP_ERR_HTTP_EAGAIN && (idle += READ_STEP_MS) < limit) {
            if (progress && !progress(done, resp->content_length, arg)) {
                snprintf(resp->error, sizeof(resp->error), "cancelled");
                rc = -2;
            }
            continue;
        }
        idle = 0;
        if (n < 0) {
            snprintf(resp->error, sizeof(resp->error), "download interrupted (%d)", n);
            rc = -1;
            break;
        }
        if (n == 0) {
            if (!esp_http_client_is_complete_data_received(c) && resp->content_length >= 0 &&
                done < resp->content_length) {
                snprintf(resp->error, sizeof(resp->error), "connection closed at %lld of %lld bytes",
                         (long long)done, (long long)resp->content_length);
                rc = -1;
            }
            break;
        }
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
            snprintf(resp->error, sizeof(resp->error), "SD card full or write error");
            resp->storage_error = true;
            rc = -1;
            break;
        }
        done += n;
        if (progress && !progress(done, resp->content_length, arg)) {
            snprintf(resp->error, sizeof(resp->error), "cancelled");
            rc = -2;
            break;
        }
    }
    finish(c, req, rc == 0);
    free(buf);
    if (f && fclose(f) != 0 && rc == 0) {
        snprintf(resp->error, sizeof(resp->error), "SD card write error");
        resp->storage_error = true;
        rc = -1;
    }
    if (rc == 0) {
        unlink(dest_path); /* FAT's rename doesn't replace */
        if (rename(part, dest_path) != 0) {
            snprintf(resp->error, sizeof(resp->error), "can't rename the download on the SD card");
            resp->storage_error = true;
            rc = -1;
        }
    }
    if (rc != 0) {
        /* a network failure keeps what arrived when the caller can continue it */
        if (!req->resume || rc == -2 || resp->storage_error) {
            unlink(part);
        }
        if (rc == -1) {
            resp->status = 0;
        }
        ESP_LOGW(TAG, "download: %s (%lld bytes)", resp->error, (long long)done);
    } else {
        ESP_LOGI(TAG, "downloaded %lld bytes%s", (long long)done, cont ? " (continued)" : "");
    }
    return rc;
}

static const rd_http_ops_t s_ops = {
    .request = http_request,
    .download = http_download,
    .ctx = NULL,
};

const rd_http_ops_t *rd_http_esp_ops(void)
{
    return &s_ops;
}
