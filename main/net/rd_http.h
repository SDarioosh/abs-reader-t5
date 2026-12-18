/* HTTP transport used by the ABS client. Two implementations:
 *  - main/net/rd_http_esp.c: esp_http_client (device; cert bundle or /sdcard/abs-reader/ca.pem);
 *  - test/host/rd_http_curl.c: libcurl (host tools and the live test against a real ABS);
 *  - tests can plug in a fake that replays canned responses.
 * Pure interface: no ESP-IDF types. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_HTTP_MAX_HEADERS 8

typedef struct {
    const char *name;
    const char *value;
} rd_http_header_t;

typedef struct {
    const char *method;  /* "GET", "POST", "PATCH", "DELETE" */
    const char *url;     /* full URL */
    rd_http_header_t headers[RD_HTTP_MAX_HEADERS];
    int nheaders;
    const char *body;    /* may be NULL */
    size_t body_len;
    const char *content_type; /* e.g. "application/json", or NULL */
    int timeout_ms;      /* 0 = transport default (15 s) */
    bool resume;         /* download(): continue a <dest>.part left by an earlier attempt with a
                          * Range request (from byte 0 when the server answers 200), and keep
                          * the .part when the network fails, for the next attempt */
} rd_http_req_t;

typedef struct {
    int status;            /* HTTP status, or 0 when no response (network error) */
    char date[40];         /* the Date response header, "" if none */
    char *body;            /* malloc'd, NUL-terminated (may be NULL); free with free() */
    size_t body_len;
    int64_t content_length; /* -1 if unknown */
    int64_t range_from;    /* first byte of a 206 answer (its Content-Range), -1 if none */
    char error[96];        /* transport error text when status == 0 */
    bool storage_error;    /* download(): the local file couldn't be written (SD full or
                            * missing), as opposed to a network failure */
} rd_http_resp_t;

/* Download progress: bytes so far, total (-1 if unknown). Return false to cancel. */
typedef bool (*rd_http_progress_fn)(int64_t done, int64_t total, void *arg);

typedef struct rd_http_ops {
    /* Perform a request and read the whole body into memory (bodies over max_body bytes are
     * an error). Returns 0 when a response arrived (any status), -1 on a network error. */
    int (*request)(void *ctx, const rd_http_req_t *req, size_t max_body, rd_http_resp_t *resp);
    /* Stream a GET response to dest_path (written to dest_path + ".part", renamed on success,
     * deleted on failure). The response body is not kept in resp->body. Returns 0 when a
     * response arrived (check status: non-2xx leaves no file), -1 on a network or storage
     * error (resp->error says which), -2 when cancelled. */
    int (*download)(void *ctx, const rd_http_req_t *req, const char *dest_path,
                    rd_http_progress_fn progress, void *arg, rd_http_resp_t *resp);
    void *ctx;
} rd_http_ops_t;

/* Frees resp->body and clears it (safe on a zeroed or already freed response). */
void rd_http_resp_free(rd_http_resp_t *resp);

/* "Tue, 15 Nov 1994 08:12:31 GMT" -> Unix ms; 0 if it can't be parsed. Pure. */
int64_t rd_http_parse_date(const char *value);

#ifdef __cplusplus
}
#endif
