/* Test doubles for rd_http_ops_t:
 *  - fake_http_t: hands each request to a handler, logs "METHOD /path?query", and replays the
 *    handler's response (download() writes it to a file through .part like the real ones);
 *  - fake_abs_t: a small in-memory Audiobookshelf progress API (GET/PATCH/DELETE
 *    /api/me/progress, GET /api/me) on a controllable server clock, for sync scenarios. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "abs_client.h"

typedef struct fake_http fake_http_t;
typedef void (*fake_handler_fn)(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp);

#define FAKE_LOG 64

struct fake_http {
    rd_http_ops_t ops;
    fake_handler_fn handler;
    void *arg;
    int nreq;
    char log[FAKE_LOG][200];   /* "METHOD /path?query" (scheme and host removed) */
    char last_body[8192];      /* body of the last request with one */
    size_t last_max_body;      /* max_body of the last request() */
    bool down;                 /* no response at all (Wi-Fi off) */
    int64_t fail_after;        /* download: connection drops after this many bytes (0 = never) */
    bool ignore_range;         /* download: the server answers a resumed request with the whole file */
    int64_t last_from;         /* download: byte the last transfer started at (-1: none) */
};

void fake_http_init(fake_http_t *f, fake_handler_fn handler, void *arg);
/* The request's header value, or NULL. */
const char *fake_header(const rd_http_req_t *req, const char *name);
/* The URL without scheme and host ("/api/me?x=1"). */
const char *fake_path(const rd_http_req_t *req);
/* Sets a response (body copied; may be NULL). */
void fake_respond(rd_http_resp_t *resp, int status, const char *body);
/* True if the log has an entry equal to line. */
bool fake_logged(const fake_http_t *f, const char *line);

/* ---- fake ABS progress server ---- */

typedef struct {
    bool used;
    char id[ABS_ID_LEN];
    char item[ABS_ID_LEN];
    char loc[ABS_CFI_LEN]; /* "" = null */
    double prog;
    bool finished, hidden;
    int64_t last_update;
} fake_rec_t;

typedef struct {
    fake_rec_t recs[16];
    int64_t (*now)(void);     /* server clock, ms */
    const char *token;        /* the one accepted Bearer token */
    int next_id;
    int npatch, ndelete, nget;
    int patch_status;         /* != 0: answer PATCHes with this status */
    void (*during_patch)(void *arg); /* runs while a PATCH is "in flight" */
    void *during_arg;
} fake_abs_t;

void fake_abs_init(fake_abs_t *s, int64_t (*now)(void), const char *token);
/* Handler for fake_http_init (arg = fake_abs_t *). */
void fake_abs_handler(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp);
fake_rec_t *fake_abs_find(fake_abs_t *s, const char *item);
/* Another device saves a position (stamped at the server's now unless at != 0). */
fake_rec_t *fake_abs_put(fake_abs_t *s, const char *item, const char *loc, double prog, bool finished, int64_t at);
