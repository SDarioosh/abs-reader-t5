/* rd_http_ops_t over libcurl (host only). Mirrors what main/net/rd_http_esp.c does on the
 * device: whole-body requests with a size cap, and downloads streamed to <dest>.part that
 * are renamed on success and deleted on failure. */
#include "rd_http_curl.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    rd_http_resp_t *resp;
    size_t max_body;
    size_t cap;
    bool too_big;
    /* download */
    FILE *out;
    const char *part;
    bool write_failed;
    rd_http_progress_fn progress;
    void *arg;
    bool cancelled;
    CURL *curl;
} xfer_t;

static size_t on_header(char *buf, size_t size, size_t n, void *ud)
{
    xfer_t *x = ud;
    size_t len = size * n;
    if (len > 5 && strncasecmp(buf, "Date:", 5) == 0) {
        const char *v = buf + 5;
        while (*v == ' ') v++;
        size_t vl = len - (size_t)(v - buf);
        while (vl > 0 && (v[vl - 1] == '\r' || v[vl - 1] == '\n')) vl--;
        if (vl >= sizeof(x->resp->date)) vl = sizeof(x->resp->date) - 1;
        memcpy(x->resp->date, v, vl);
        x->resp->date[vl] = '\0';
    }
    return len;
}

static bool append(xfer_t *x, const char *data, size_t len)
{
    rd_http_resp_t *r = x->resp;
    if (r->body_len + len > x->max_body) {
        x->too_big = true;
        return false;
    }
    if (r->body_len + len + 1 > x->cap) {
        size_t cap = x->cap ? x->cap * 2 : 4096;
        while (cap < r->body_len + len + 1) cap *= 2;
        char *b = realloc(r->body, cap);
        if (!b) return false;
        r->body = b;
        x->cap = cap;
    }
    memcpy(r->body + r->body_len, data, len);
    r->body_len += len;
    r->body[r->body_len] = '\0';
    return true;
}

static size_t on_body(char *data, size_t size, size_t n, void *ud)
{
    xfer_t *x = ud;
    size_t len = size * n;
    if (x->out) {
        long code = 0;
        curl_easy_getinfo(x->curl, CURLINFO_RESPONSE_CODE, &code);
        if (code >= 200 && code < 300) {
            if (fwrite(data, 1, len, x->out) != len) {
                x->write_failed = true;
                return 0;
            }
            return len;
        }
        /* An error page: keep it in memory (small) instead of the file. */
        x->max_body = 64 * 1024;
    }
    return append(x, data, len) ? len : 0;
}

static int on_progress(void *ud, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
    (void)ultotal;
    (void)ulnow;
    xfer_t *x = ud;
    if (!x->progress || dlnow == 0) return 0;
    if (!x->progress((int64_t)dlnow, dltotal > 0 ? (int64_t)dltotal : -1, x->arg)) {
        x->cancelled = true;
        return 1;
    }
    return 0;
}

static CURL *setup(const rd_http_req_t *req, xfer_t *x, struct curl_slist **hdrs, const char *ca_file)
{
    CURL *c = curl_easy_init();
    if (!c) return NULL;
    x->curl = c;
    curl_easy_setopt(c, CURLOPT_URL, req->url);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, x);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, x);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    if (ca_file) curl_easy_setopt(c, CURLOPT_CAINFO, ca_file);
    if (strcmp(req->method, "GET") != 0) curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, req->method);
    if (req->body || strcmp(req->method, "POST") == 0 || strcmp(req->method, "PATCH") == 0) {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, req->body ? req->body : "");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)(req->body ? req->body_len : 0));
    }
    *hdrs = NULL;
    char line[1400];
    for (int i = 0; i < req->nheaders; i++) {
        snprintf(line, sizeof(line), "%s: %s", req->headers[i].name, req->headers[i].value);
        *hdrs = curl_slist_append(*hdrs, line);
    }
    if (req->content_type) {
        snprintf(line, sizeof(line), "Content-Type: %s", req->content_type);
        *hdrs = curl_slist_append(*hdrs, line);
    } else if (req->body || strcmp(req->method, "POST") == 0) {
        *hdrs = curl_slist_append(*hdrs, "Content-Type:"); /* drop curl's form default */
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, *hdrs);
    return c;
}

static void finish(CURL *c, rd_http_resp_t *resp)
{
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    resp->status = (int)code;
    curl_off_t cl = -1;
    curl_easy_getinfo(c, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl);
    resp->content_length = cl;
}

typedef struct {
    const char *ca_file;
} curl_ctx_t;

static int curl_request(void *ctx, const rd_http_req_t *req, size_t max_body, rd_http_resp_t *resp)
{
    curl_ctx_t *cc = ctx;
    xfer_t x = {.resp = resp, .max_body = max_body};
    struct curl_slist *hdrs;
    CURL *c = setup(req, &x, &hdrs, cc->ca_file);
    if (!c) return -1;
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, (long)(req->timeout_ms > 0 ? req->timeout_ms : 15000));
    CURLcode rc = curl_easy_perform(c);
    int ret = 0;
    if (rc != CURLE_OK) {
        snprintf(resp->error, sizeof(resp->error), "%s", x.too_big ? "response too large" : curl_easy_strerror(rc));
        rd_http_resp_free(resp);
        resp->status = 0;
        ret = -1;
    } else {
        finish(c, resp);
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return ret;
}

static int curl_download(void *ctx, const rd_http_req_t *req, const char *dest_path, rd_http_progress_fn progress,
                         void *arg, rd_http_resp_t *resp)
{
    curl_ctx_t *cc = ctx;
    char part[1024];
    snprintf(part, sizeof(part), "%s.part", dest_path);
    FILE *out = fopen(part, "wb");
    if (!out) {
        snprintf(resp->error, sizeof(resp->error), "can't create %.60s", part);
        resp->storage_error = true;
        return -1;
    }
    xfer_t x = {.resp = resp, .max_body = 64 * 1024, .out = out, .part = part, .progress = progress, .arg = arg};
    struct curl_slist *hdrs;
    CURL *c = setup(req, &x, &hdrs, cc->ca_file);
    if (!c) {
        fclose(out);
        remove(part);
        return -1;
    }
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &x);
    /* No overall timeout (a big book on a slow link); abort if stalled for 60 s. */
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
    CURLcode rc = curl_easy_perform(c);
    bool closed_ok = fclose(out) == 0;
    int ret = 0;
    if (rc == CURLE_OK) finish(c, resp);
    if (rc != CURLE_OK || !closed_ok) {
        if (x.cancelled) {
            ret = -2;
        } else {
            ret = -1;
            resp->storage_error = x.write_failed || !closed_ok;
            snprintf(resp->error, sizeof(resp->error), "%s", resp->storage_error ? "write failed" : curl_easy_strerror(rc));
        }
        remove(part);
        rd_http_resp_free(resp);
        if (ret == -1 && !resp->storage_error) resp->status = 0;
    } else if (resp->status < 200 || resp->status >= 300) {
        remove(part); /* error page in resp->body */
    } else {
        rd_http_resp_free(resp);
        if (rename(part, dest_path) != 0) {
            remove(part);
            resp->storage_error = true;
            snprintf(resp->error, sizeof(resp->error), "can't rename %.60s", part);
            ret = -1;
        }
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return ret;
}

void rd_http_curl_init(rd_http_ops_t *ops, const char *ca_file)
{
    static curl_ctx_t ctx;
    static bool global_done;
    if (!global_done) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        global_done = true;
    }
    ctx.ca_file = ca_file;
    ops->request = curl_request;
    ops->download = curl_download;
    ops->ctx = &ctx;
}
