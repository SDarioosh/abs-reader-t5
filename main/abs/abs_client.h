/* Audiobookshelf client: the calls of abs-reader's AbsClient.kt, in C over rd_http_ops_t.
 * Pure (cJSON + rd_http), built on the host for tests and the live test.
 *
 * Auth (firmware): an ABS 2.26+ API key used as the Bearer token (abs_sign_in_key; no refresh,
 * no expiry). The older flow below is kept for the live test and legacy servers:
 * ABS 2.26+ access/refresh tokens (login with `x-return-tokens: true`, refresh with
 * `POST /auth/refresh` + `x-refresh-token`), falling back to the legacy `user.token`. A 401
 * refreshes once and retries; the new tokens are handed to the token store callback right
 * away (ABS rotates the refresh token, so losing them loses the session). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rd_http.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ABS_ID_LEN 64
#define ABS_TOKEN_LEN 1024
#define ABS_URL_LEN 256
#define ABS_TITLE_LEN 192
#define ABS_AUTHOR_LEN 128
#define ABS_CFI_LEN 512
#define ABS_MAX_EXTRA_HEADERS 4

typedef enum {
    ABS_OK = 0,
    ABS_ERR_NETWORK = -1,      /* no response (Wi-Fi, DNS, TLS, timeout) */
    ABS_ERR_UNAUTHORIZED = -2, /* 401: the key/token was revoked (or none set) and can't be refreshed */
    ABS_ERR_NOT_FOUND = -3,
    ABS_ERR_HTTP = -4,         /* other non-2xx; see abs_client_t.last_status */
    ABS_ERR_PARSE = -5,        /* unexpected JSON */
    ABS_ERR_STORAGE = -6,      /* SD write failed / disk full */
    ABS_ERR_CANCELLED = -7,
    ABS_ERR_BAD_LOGIN = -8,    /* the server rejected the API key (or the password login) */
    ABS_ERR_NOT_ABS = -9,      /* /status didn't look like Audiobookshelf */
    ABS_ERR_NOMEM = -10,
} abs_err_t;

const char *abs_err_str(abs_err_t e);

typedef struct {
    char access[ABS_TOKEN_LEN];
    char refresh[ABS_TOKEN_LEN]; /* "" for legacy tokens */
} abs_tokens_t;

/* Called whenever tokens change (login, refresh). The device stores them in NVS. */
typedef void (*abs_tokens_changed_fn)(const abs_tokens_t *tokens, void *arg);
/* Called with every response's Date header and the device's Unix ms when it arrived
 * (midpoint of send/receive), for the server clock offset (rd_clock in rd_sync.h). */
typedef void (*abs_server_date_fn)(int64_t server_date_ms, int64_t local_ms, void *arg);
/* Device Unix time in ms (host tests inject a fake). */
typedef int64_t (*abs_now_fn)(void);

typedef struct {
    char base_url[ABS_URL_LEN]; /* normalized: scheme, no trailing slash, sub-path kept */
    abs_tokens_t tokens;
    rd_http_header_t extra_headers[ABS_MAX_EXTRA_HEADERS]; /* e.g. Cloudflare Access */
    int nextra;
    const rd_http_ops_t *http;
    abs_tokens_changed_fn on_tokens;
    abs_server_date_fn on_date;
    abs_now_fn now_ms;
    void *cb_arg;
    int last_status;      /* HTTP status of the last call */
    char last_error[128]; /* human-readable detail of the last failure */
} abs_client_t;

/* "host:13378/" -> "https://host:13378" (adds https:// if no scheme, strips trailing '/'). */
void abs_normalize_url(const char *in, char *out, size_t out_len);

void abs_client_init(abs_client_t *c, const char *base_url, const rd_http_ops_t *http);

/* GET /status; ABS_ERR_NOT_ABS unless it answers {"app":"audiobookshelf",...}. */
abs_err_t abs_status(abs_client_t *c, char *server_version, size_t len);
/* POST /login (x-return-tokens: true). Fills c->tokens and calls on_tokens. */
abs_err_t abs_login(abs_client_t *c, const char *username, const char *password,
                    char *user_id, size_t user_id_len, char *default_library_id, size_t lib_len);

/* Sign in with an API key (ABS 2.26+; made by an admin, never expires): the key becomes the
 * Bearer token (c->tokens.access, no refresh token) and GET /api/me checks it and names the
 * user. ABS_ERR_BAD_LOGIN when the server rejects it (revoked, or from another server);
 * ABS_ERR_NETWORK / ABS_ERR_HTTP when the server couldn't be asked. The firmware signs in
 * only this way; abs_login and abs_refresh below remain for the live test and legacy use. */
abs_err_t abs_sign_in_key(abs_client_t *c, const char *api_key, char *user_id, size_t user_id_len,
                          char *username, size_t username_len);

/* POST /auth/refresh with x-refresh-token (normally done for you on a 401). ABS rotates the
 * refresh token: the new pair goes to c->tokens and on_tokens before this returns.
 * ABS_ERR_UNAUTHORIZED when there is no refresh token or the server rejected it (sign in
 * again); ABS_ERR_NETWORK / ABS_ERR_HTTP when the server couldn't be asked (session kept). */
abs_err_t abs_refresh(abs_client_t *c);

typedef struct {
    char id[ABS_ID_LEN];
    char name[96];
    bool is_book; /* mediaType == "book" (podcast libraries are skipped by the UI) */
    int display_order;
} abs_library_t;

/* GET /api/libraries, sorted by displayOrder. Returns count (<= max) or a negative abs_err_t.
 * With more than max libraries, book libraries are kept over audio and podcast ones. */
int abs_libraries(abs_client_t *c, abs_library_t *out, int max);

typedef struct {
    char id[ABS_ID_LEN];          /* library item id */
    char title[ABS_TITLE_LEN];
    char author[ABS_AUTHOR_LEN];
    char ebook_format[8];         /* "epub", "pdf", "cbz", ... ; "" if none */
    int64_t ebook_size;           /* bytes, -1 if unknown (expanded items: the ebook file;
                                   * minified items: media size when it has no audio) */
    int64_t added_at;
} abs_item_t;

typedef enum { ABS_SORT_TITLE, ABS_SORT_AUTHOR, ABS_SORT_ADDED } abs_sort_t;

/* GET /api/libraries/:id/items?limit&page&minified=1&sort&desc&filter=ebooks.<b64("ebook")>.
 * page is 0-based. *total gets the library's total match count. Returns count or error. */
int abs_library_items(abs_client_t *c, const char *library_id, int page, int limit, abs_sort_t sort,
                      bool desc, abs_item_t *out, int max, int *total);

/* GET /api/libraries/:id/search?q&limit (books only). Only books that have an ebook are kept
 * (an audiobook without one can't be read here); limit is what the server is asked for, at
 * most max are returned. Returns count or error. */
int abs_search(abs_client_t *c, const char *library_id, const char *query, int limit, abs_item_t *out,
               int max);

/* abs_search in every book library (GET /api/libraries first, displayOrder), results in that
 * order until max are kept: the reader's Search, which finds a book whatever library it is in.
 * At most ABS_SEARCH_LIBS libraries are looked at (book libraries kept first, as abs_libraries
 * does). Returns count or the first error. */
#define ABS_SEARCH_LIBS 16
int abs_search_all(abs_client_t *c, const char *query, int limit, abs_item_t *out, int max);

/* GET /api/items/:id?expanded=1 : title, author, ebook format/size. */
abs_err_t abs_item(abs_client_t *c, const char *item_id, abs_item_t *out);

typedef struct {
    char id[ABS_ID_LEN];          /* the progress record's own id (for DELETE) */
    char item_id[ABS_ID_LEN];     /* libraryItemId */
    bool has_episode;             /* podcast episode records are ignored by sync */
    double progress;              /* audiobook progress (unused) */
    bool is_finished;
    bool hide_from_continue;
    char ebook_location[ABS_CFI_LEN]; /* "" if null */
    bool has_ebook_progress;
    double ebook_progress;        /* 0..1 */
    int64_t last_update;          /* server ms */
    int64_t started_at;
    int64_t finished_at;          /* 0 if null */
} abs_progress_t;

/* GET /api/me/progress/:itemId. ABS_ERR_NOT_FOUND when the user never opened it. */
abs_err_t abs_get_progress(abs_client_t *c, const char *item_id, abs_progress_t *out);

typedef struct {
    const char *ebook_location; /* NULL -> JSON null */
    double ebook_progress;      /* 0..1 */
    bool is_finished;
    bool hide_from_continue;    /* applied as sent by the server */
} abs_progress_update_t;

/* PATCH /api/me/progress/:itemId */
abs_err_t abs_update_progress(abs_client_t *c, const char *item_id, const abs_progress_update_t *u);
/* DELETE /api/me/progress/:progressId (the record's id, not the item id) */
abs_err_t abs_delete_progress(abs_client_t *c, const char *progress_id);

/* GET /api/me -> mediaProgress[]. Calls fn for each record (streaming keeps RAM small).
 * Returns the number of records or an error. */
typedef void (*abs_progress_fn)(const abs_progress_t *p, void *arg);
int abs_me_progress(abs_client_t *c, abs_progress_fn fn, void *arg);

/* GET /api/items/:id/ebook streamed to dest_path (via .part, renamed on success).
 * ABS_ERR_STORAGE when the transport reports resp.storage_error (SD full / not writable),
 * ABS_ERR_NETWORK for a dropped connection, ABS_ERR_CANCELLED when progress returned false.
 * A dropped connection keeps <dest_path>.part, and the next call continues it (Range). */
abs_err_t abs_download_ebook(abs_client_t *c, const char *item_id, const char *dest_path,
                             rd_http_progress_fn progress, void *arg);

/* GET /api/items/:id/cover?width=W&format=jpeg to dest_path (optional, for the book list). */
abs_err_t abs_download_cover(abs_client_t *c, const char *item_id, int width, const char *dest_path);

#ifdef __cplusplus
}
#endif
