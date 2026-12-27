/* Audiobookshelf client: a C port of abs-reader's AbsClient.kt over rd_http_ops_t.
 * Pure C11 + cJSON; no ESP-IDF. See abs_client.h for the auth model. */
#include "abs_client.h"

#include <stdarg.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

/* Response body caps. /api/me and /login carry the whole progress list; library pages and
 * expanded items can be large for big libraries / audiobooks with many tracks. */
#define CAP_SMALL (64 * 1024)
#define CAP_LIBS (256 * 1024)
#define CAP_PAGE (512 * 1024)
#define CAP_ITEM (1024 * 1024)
#define CAP_ME (4 * 1024 * 1024) /* /api/me, login, refresh: they carry the whole progress list */

#define URL_MAX 1024

const char *abs_err_str(abs_err_t e)
{
    switch (e) {
    case ABS_OK: return "OK";
    case ABS_ERR_NETWORK: return "Can't reach the server";
    case ABS_ERR_UNAUTHORIZED: return "The server turned this reader's key down";
    case ABS_ERR_NOT_FOUND: return "Not found on the server";
    case ABS_ERR_HTTP: return "Server error";
    case ABS_ERR_PARSE: return "Unexpected server response";
    case ABS_ERR_STORAGE: return "Couldn't write to the SD card";
    case ABS_ERR_CANCELLED: return "Cancelled";
    case ABS_ERR_BAD_LOGIN: return "The sign-in key was not accepted";
    case ABS_ERR_NOT_ABS: return "Not an Audiobookshelf server";
    case ABS_ERR_NOMEM: return "Out of memory";
    }
    return "Unknown error";
}

/* ---- small helpers ------------------------------------------------------------------- */

static void set_error(abs_client_t *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->last_error, sizeof(c->last_error), fmt, ap);
    va_end(ap);
}

/* Copies src into dst (size n), never cutting a UTF-8 sequence in half. */
static void copy_utf8(char *dst, size_t n, const char *src)
{
    if (n == 0) return;
    if (!src) src = "";
    size_t len = strlen(src);
    if (len >= n) {
        len = n - 1;
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* Drops an incomplete UTF-8 sequence at the end of s (after a cut). */
static void utf8_trim(char *s)
{
    size_t len = strlen(s), i = len;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) i--;
    if (i == 0) return;
    unsigned char lead = (unsigned char)s[i - 1];
    size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    if (len - (i - 1) < need) s[i - 1] = '\0';
}

static const char *jstr(const cJSON *obj, const char *name)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* Numbers can exceed 2^31 (ms timestamps, file sizes): read the double. */
static int64_t jint(const cJSON *obj, const char *name, int64_t dflt)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsNumber(v) ? (int64_t)v->valuedouble : dflt;
}

static bool jbool(const cJSON *obj, const char *name)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, name));
}

/* Percent-encodes everything but RFC 3986 unreserved characters. */
static void url_encode(const char *in, char *out, size_t out_len)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 1 < out_len; p++) {
        unsigned char ch = *p;
        bool plain = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                     ch == '-' || ch == '.' || ch == '_' || ch == '~';
        if (plain) {
            out[o++] = (char)ch;
        } else {
            if (o + 3 >= out_len) break;
            out[o++] = '%';
            out[o++] = hex[ch >> 4];
            out[o++] = hex[ch & 15];
        }
    }
    out[o] = '\0';
}

static void base64(const char *in, char *out, size_t out_len)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(in), o = 0;
    for (size_t i = 0; i < n && o + 4 < out_len; i += 3) {
        uint32_t v = (uint32_t)(unsigned char)in[i] << 16;
        if (i + 1 < n) v |= (uint32_t)(unsigned char)in[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned char)in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = i + 1 < n ? tbl[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? tbl[v & 63] : '=';
    }
    out[o] = '\0';
}

/* Builds base_url + path; returns false if it doesn't fit. */
static bool make_url(abs_client_t *c, char *url, const char *fmt, ...)
{
    size_t b = strlen(c->base_url);
    if (b >= URL_MAX) return false;
    memcpy(url, c->base_url, b);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(url + b, URL_MAX - b, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= URL_MAX - b) {
        set_error(c, "URL too long");
        return false;
    }
    return true;
}

static void add_header(rd_http_req_t *req, const char *name, const char *value)
{
    if (req->nheaders < RD_HTTP_MAX_HEADERS) {
        req->headers[req->nheaders].name = name;
        req->headers[req->nheaders].value = value;
        req->nheaders++;
    }
}

/* Request with the configured extra headers (e.g. Cloudflare Access) and, if auth_buf is
 * given, "Authorization: Bearer <access>" built into it. */
static void init_req(abs_client_t *c, rd_http_req_t *req, const char *method, const char *url,
                     char *auth_buf, size_t auth_len)
{
    memset(req, 0, sizeof(*req));
    req->method = method;
    req->url = url;
    for (int i = 0; i < c->nextra && i < ABS_MAX_EXTRA_HEADERS; i++) {
        add_header(req, c->extra_headers[i].name, c->extra_headers[i].value);
    }
    if (auth_buf) {
        snprintf(auth_buf, auth_len, "Bearer %s", c->tokens.access);
        add_header(req, "Authorization", auth_buf);
    }
}

/* Hands the response's Date header to the clock callback, timed at the request midpoint. */
static void report_date(abs_client_t *c, const rd_http_resp_t *resp, int64_t t0)
{
    if (!c->on_date || !c->now_ms || !resp->date[0]) return;
    int64_t server = rd_http_parse_date(resp->date);
    if (server <= 0) return;
    int64_t t1 = c->now_ms();
    c->on_date(server, t0 + (t1 - t0) / 2, c->cb_arg);
}

/* One request; records status, error text and the Date header. */
static abs_err_t raw(abs_client_t *c, const rd_http_req_t *req, size_t max_body, rd_http_resp_t *resp)
{
    memset(resp, 0, sizeof(*resp));
    int64_t t0 = c->now_ms ? c->now_ms() : 0;
    int rc = c->http->request(c->http->ctx, req, max_body, resp);
    c->last_status = resp->status;
    if (rc != 0 || resp->status == 0) {
        set_error(c, "%s", resp->error[0] ? resp->error : "no response");
        rd_http_resp_free(resp);
        return ABS_ERR_NETWORK;
    }
    report_date(c, resp, t0);
    return ABS_OK;
}

/* Maps a non-2xx status to an error and keeps a snippet of the body for last_error. */
static abs_err_t status_err(abs_client_t *c, const rd_http_resp_t *resp)
{
    int s = resp->status;
    if (s >= 200 && s < 300) return ABS_OK;
    char snippet[64] = "";
    if (resp->body) copy_utf8(snippet, sizeof(snippet), resp->body);
    for (char *p = snippet; *p; p++) {
        if (*p == '\n' || *p == '\r') *p = ' ';
    }
    set_error(c, "HTTP %d%s%s", s, snippet[0] ? ": " : "", snippet);
    if (s == 401) return ABS_ERR_UNAUTHORIZED;
    if (s == 404) return ABS_ERR_NOT_FOUND;
    return ABS_ERR_HTTP;
}

static void tokens_changed(abs_client_t *c)
{
    if (c->on_tokens) c->on_tokens(&c->tokens, c->cb_arg);
}

/* ---- public: setup, status, login, refresh -------------------------------------------- */

void abs_normalize_url(const char *in, char *out, size_t out_len)
{
    if (out_len == 0) return;
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') in++;
    size_t len = strlen(in);
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '\r' ||
                       in[len - 1] == '\n' || in[len - 1] == '/')) {
        len--;
    }
    bool has_scheme = (len >= 7 && strncmp(in, "http://", 7) == 0) ||
                      (len >= 8 && strncmp(in, "https://", 8) == 0);
    snprintf(out, out_len, "%s%.*s", has_scheme ? "" : "https://", (int)len, in);
}

void abs_client_init(abs_client_t *c, const char *base_url, const rd_http_ops_t *http)
{
    memset(c, 0, sizeof(*c));
    abs_normalize_url(base_url ? base_url : "", c->base_url, sizeof(c->base_url));
    c->http = http;
}

abs_err_t abs_status(abs_client_t *c, char *server_version, size_t len)
{
    char url[URL_MAX];
    if (!make_url(c, url, "/status")) return ABS_ERR_NOT_ABS;
    rd_http_req_t req;
    init_req(c, &req, "GET", url, NULL, 0);
    rd_http_resp_t resp;
    abs_err_t e = raw(c, &req, CAP_SMALL, &resp);
    if (e != ABS_OK) return e;
    e = ABS_ERR_NOT_ABS;
    if (resp.status >= 200 && resp.status < 300 && resp.body) {
        cJSON *root = cJSON_Parse(resp.body);
        const char *app = jstr(root, "app");
        if (app && strcmp(app, "audiobookshelf") == 0) {
            if (server_version) copy_utf8(server_version, len, jstr(root, "serverVersion"));
            e = ABS_OK;
        }
        cJSON_Delete(root);
    }
    if (e != ABS_OK) {
        /* A web page instead of JSON: most often a hotel or guest network's sign-in page,
         * which answers every address until someone signs in with a browser. */
        const char *b = resp.body ? resp.body : "";
        b += strspn(b, " \t\r\n");
        if (*b == '<' || strstr(b, "<html") || strstr(b, "<HTML")) {
            set_error(c, "A web page answered instead of the server. On a hotel or guest Wi-Fi a "
                         "sign-in page may be in the way (this reader can't open it).");
        } else {
            set_error(c, "That doesn't look like an Audiobookshelf server (HTTP %d)", resp.status);
        }
    }
    rd_http_resp_free(&resp);
    return e;
}

/* ---- the progress list, without one big cJSON tree ----
 * /api/me, /login and /auth/refresh carry the account's whole progress list, which on a shared
 * account with audiobooks runs to megabytes. As one cJSON tree it would take several times its
 * size in memory, so the list is walked object by object over the raw body instead. */

/* End of the JSON value (string, object or array) that starts at s[i]; returns the index just
 * past it, or 0 if it doesn't end inside len. */
static size_t json_skip(const char *s, size_t len, size_t i)
{
    if (s[i] == '"') {
        for (i++; i < len; i++) {
            if (s[i] == '\\') {
                i++;
            } else if (s[i] == '"') {
                return i + 1;
            }
        }
        return 0;
    }
    int depth = 0;
    for (; i < len; i++) {
        const char ch = s[i];
        if (ch == '"') {
            const size_t e = json_skip(s, len, i);
            if (!e) return 0;
            i = e - 1;
        } else if (ch == '{' || ch == '[') {
            depth++;
        } else if (ch == '}' || ch == ']') {
            if (--depth == 0) return i + 1;
        }
    }
    return 0;
}

/* Finds the array under "key" (at any depth, as a key, not inside a string): sets [*a, *b) to
 * the span from its '[' to just past its ']'. */
static bool json_find_array(const char *s, size_t len, const char *key, size_t *a, size_t *b)
{
    const size_t klen = strlen(key);
    for (size_t i = 0; i < len; i++) {
        if (s[i] != '"') continue;
        const size_t e = json_skip(s, len, i);
        if (!e) return false;
        size_t j = e;
        while (j < len && isspace((unsigned char)s[j])) j++;
        if (j < len && s[j] == ':' && e - i == klen + 2 && memcmp(s + i + 1, key, klen) == 0) {
            j++;
            while (j < len && isspace((unsigned char)s[j])) j++;
            if (j < len && s[j] == '[') {
                const size_t end = json_skip(s, len, j);
                if (!end) return false;
                *a = j;
                *b = end;
                return true;
            }
        }
        i = e - 1;
    }
    return false;
}

/* Blanks the progress list out of a body that is only needed for its tokens. */
static void drop_progress_list(char *body, size_t len)
{
    size_t a, b;
    if (body && json_find_array(body, len, "mediaProgress", &a, &b) && b - a > 2) {
        memset(body + a + 1, ' ', b - a - 2);
    }
}

abs_err_t abs_login(abs_client_t *c, const char *username, const char *password,
                    char *user_id, size_t user_id_len, char *default_library_id, size_t lib_len)
{
    char url[URL_MAX];
    if (!make_url(c, url, "/login")) return ABS_ERR_HTTP;
    cJSON *body = cJSON_CreateObject();
    if (!body) return ABS_ERR_NOMEM;
    cJSON_AddStringToObject(body, "username", username ? username : "");
    cJSON_AddStringToObject(body, "password", password ? password : "");
    char *text = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!text) return ABS_ERR_NOMEM;

    rd_http_req_t req;
    init_req(c, &req, "POST", url, NULL, 0);
    add_header(&req, "x-return-tokens", "true"); /* ABS 2.26+: include the refresh token */
    req.body = text;
    req.body_len = strlen(text);
    req.content_type = "application/json";
    rd_http_resp_t resp;
    abs_err_t e = raw(c, &req, CAP_ME, &resp);
    /* The password is in this buffer: wipe it before freeing. */
    memset(text, 0, req.body_len);
    free(text);
    if (e != ABS_OK) return e;
    if (resp.status == 401) {
        set_error(c, "Wrong username or password");
        rd_http_resp_free(&resp);
        return ABS_ERR_BAD_LOGIN;
    }
    e = status_err(c, &resp);
    if (e == ABS_ERR_UNAUTHORIZED || e == ABS_ERR_NOT_FOUND) e = ABS_ERR_HTTP;
    if (e != ABS_OK) {
        rd_http_resp_free(&resp);
        return e;
    }
    drop_progress_list(resp.body, resp.body_len);
    cJSON *root = resp.body ? cJSON_ParseWithLength(resp.body, resp.body_len) : NULL;
    rd_http_resp_free(&resp);
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(root, "user");
    const char *access = jstr(user, "accessToken");
    if (!access) access = jstr(user, "token"); /* servers before 2.26: legacy token only */
    const char *refresh = jstr(user, "refreshToken");
    if (!access) {
        set_error(c, "The server didn't return a usable token");
        cJSON_Delete(root);
        return ABS_ERR_PARSE;
    }
    /* A token cut short or dropped would sign the reader out later with no way back: say so
     * now, while someone is looking at the setup screen. */
    if (strlen(access) >= ABS_TOKEN_LEN || (refresh && strlen(refresh) >= ABS_TOKEN_LEN)) {
        set_error(c, "The server's sign-in token is too long for this reader (%u characters, %d max)",
                  (unsigned)strlen(strlen(access) >= ABS_TOKEN_LEN ? access : refresh), ABS_TOKEN_LEN - 1);
        cJSON_Delete(root);
        return ABS_ERR_PARSE;
    }
    copy_utf8(c->tokens.access, sizeof(c->tokens.access), access);
    copy_utf8(c->tokens.refresh, sizeof(c->tokens.refresh), refresh ? refresh : "");
    if (user_id) copy_utf8(user_id, user_id_len, jstr(user, "id"));
    if (default_library_id) copy_utf8(default_library_id, lib_len, jstr(root, "userDefaultLibraryId"));
    cJSON_Delete(root);
    tokens_changed(c);
    return ABS_OK;
}

static abs_err_t authed(abs_client_t *c, const char *method, const char *url, const char *body,
                        size_t max_body, rd_http_resp_t *resp);

abs_err_t abs_sign_in_key(abs_client_t *c, const char *api_key, char *user_id, size_t user_id_len,
                          char *username, size_t username_len)
{
    if (!api_key || !api_key[0]) {
        set_error(c, "No sign-in key is stored on this reader");
        return ABS_ERR_BAD_LOGIN;
    }
    if (strlen(api_key) >= ABS_TOKEN_LEN) {
        set_error(c, "The sign-in key is too long for this reader (%u characters, %d max)",
                  (unsigned)strlen(api_key), ABS_TOKEN_LEN - 1);
        return ABS_ERR_PARSE;
    }
    copy_utf8(c->tokens.access, sizeof(c->tokens.access), api_key);
    c->tokens.refresh[0] = '\0'; /* a key doesn't expire and has no refresh token */
    char url[URL_MAX];
    if (!make_url(c, url, "/api/me")) return ABS_ERR_HTTP;
    rd_http_resp_t resp;
    abs_err_t e = authed(c, "GET", url, NULL, CAP_ME, &resp); /* frees resp on an error */
    if (e == ABS_ERR_UNAUTHORIZED) {
        set_error(c, "The server doesn't accept this sign-in key (revoked, or made on another server)");
        c->tokens.access[0] = '\0';
        return ABS_ERR_BAD_LOGIN;
    }
    if (e != ABS_OK) {
        if (e == ABS_ERR_NOT_FOUND) e = ABS_ERR_HTTP;
        return e;
    }
    drop_progress_list(resp.body, resp.body_len);
    cJSON *root = resp.body ? cJSON_ParseWithLength(resp.body, resp.body_len) : NULL;
    rd_http_resp_free(&resp);
    const char *id = jstr(root, "id");
    if (!id) {
        set_error(c, "The server's answer for this key has no user");
        cJSON_Delete(root);
        return ABS_ERR_PARSE;
    }
    if (user_id) copy_utf8(user_id, user_id_len, id);
    if (username) copy_utf8(username, username_len, jstr(root, "username"));
    cJSON_Delete(root);
    return ABS_OK;
}

abs_err_t abs_refresh(abs_client_t *c)
{
    if (!c->tokens.refresh[0]) {
        set_error(c, "No refresh token (legacy session): sign in again");
        return ABS_ERR_UNAUTHORIZED;
    }
    char url[URL_MAX];
    if (!make_url(c, url, "/auth/refresh")) return ABS_ERR_HTTP;
    rd_http_req_t req;
    init_req(c, &req, "POST", url, NULL, 0);
    add_header(&req, "x-refresh-token", c->tokens.refresh);
    rd_http_resp_t resp;
    /* The refresh answer includes the user (with its progress list). */
    abs_err_t e = raw(c, &req, CAP_ME, &resp);
    if (e != ABS_OK) return e;
    if (resp.status == 401) {
        set_error(c, "The server rejected the refresh token: sign in again");
        rd_http_resp_free(&resp);
        return ABS_ERR_UNAUTHORIZED;
    }
    e = status_err(c, &resp);
    if (e != ABS_OK) {
        /* A server or proxy outage is not an expired session: keep the tokens. */
        rd_http_resp_free(&resp);
        return e == ABS_ERR_NOT_FOUND ? ABS_ERR_HTTP : e;
    }
    drop_progress_list(resp.body, resp.body_len);
    cJSON *root = resp.body ? cJSON_ParseWithLength(resp.body, resp.body_len) : NULL;
    rd_http_resp_free(&resp);
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(root, "user");
    const char *access = jstr(user, "accessToken");
    if (!access) access = jstr(user, "token");
    if (!access) {
        set_error(c, "The server didn't return a token");
        cJSON_Delete(root);
        return ABS_ERR_HTTP;
    }
    const char *refresh = jstr(user, "refreshToken");
    if (strlen(access) >= ABS_TOKEN_LEN || (refresh && strlen(refresh) >= ABS_TOKEN_LEN)) {
        /* ABS has already rotated the old refresh token, so keeping it would only fail later:
         * forget the session now and say why (a sign-in reports the same). */
        set_error(c, "The server's sign-in token is too long for this reader (%u characters, %d max)",
                  (unsigned)strlen(strlen(access) >= ABS_TOKEN_LEN ? access : refresh), ABS_TOKEN_LEN - 1);
        cJSON_Delete(root);
        c->tokens.access[0] = '\0';
        c->tokens.refresh[0] = '\0';
        tokens_changed(c);
        return ABS_ERR_UNAUTHORIZED;
    }
    copy_utf8(c->tokens.access, sizeof(c->tokens.access), access);
    if (refresh) copy_utf8(c->tokens.refresh, sizeof(c->tokens.refresh), refresh);
    cJSON_Delete(root);
    /* ABS already rotated the refresh token: persist before anything else can fail. */
    tokens_changed(c);
    return ABS_OK;
}

/* ---- authenticated calls ------------------------------------------------------------- */

/* Runs an authenticated request; on 401 refreshes once and retries (AbsClient.withAuthRetry).
 * On ABS_OK resp holds a 2xx response (free it); otherwise resp is freed. */
static abs_err_t authed(abs_client_t *c, const char *method, const char *url, const char *body,
                        size_t max_body, rd_http_resp_t *resp)
{
    memset(resp, 0, sizeof(*resp));
    if (!c->tokens.access[0]) {
        set_error(c, "Not signed in");
        return ABS_ERR_UNAUTHORIZED;
    }
    char auth[ABS_TOKEN_LEN + 8];
    for (int attempt = 0; attempt < 2; attempt++) {
        rd_http_req_t req;
        init_req(c, &req, method, url, auth, sizeof(auth));
        if (body) {
            req.body = body;
            req.body_len = strlen(body);
            req.content_type = "application/json";
        }
        abs_err_t e = raw(c, &req, max_body, resp);
        if (e != ABS_OK) return e;
        if (resp->status == 401 && attempt == 0 && c->tokens.refresh[0]) {
            rd_http_resp_free(resp);
            e = abs_refresh(c);
            if (e != ABS_OK) return e;
            continue;
        }
        e = status_err(c, resp);
        if (e != ABS_OK) rd_http_resp_free(resp);
        return e;
    }
    return ABS_ERR_UNAUTHORIZED; /* not reached */
}

/* authed() + JSON parse of the body. *root must be freed with cJSON_Delete. */
static abs_err_t authed_json(abs_client_t *c, const char *url, size_t max_body, cJSON **root)
{
    rd_http_resp_t resp;
    *root = NULL;
    abs_err_t e = authed(c, "GET", url, NULL, max_body, &resp);
    if (e != ABS_OK) return e;
    *root = resp.body ? cJSON_ParseWithLength(resp.body, resp.body_len) : NULL;
    rd_http_resp_free(&resp);
    if (!*root) {
        set_error(c, "Unexpected (not JSON) response");
        return ABS_ERR_PARSE;
    }
    return ABS_OK;
}

int abs_libraries(abs_client_t *c, abs_library_t *out, int max)
{
    char url[URL_MAX];
    if (!make_url(c, url, "/api/libraries")) return ABS_ERR_HTTP;
    cJSON *root;
    abs_err_t e = authed_json(c, url, CAP_LIBS, &root);
    if (e != ABS_OK) return e;
    const cJSON *libs = cJSON_GetObjectItemCaseSensitive(root, "libraries");
    if (!cJSON_IsArray(libs)) {
        cJSON_Delete(root);
        set_error(c, "No \"libraries\" in the response");
        return ABS_ERR_PARSE;
    }
    int n = 0;
    const cJSON *lib;
    cJSON_ArrayForEach(lib, libs)
    {
        const char *id = jstr(lib, "id");
        if (!id) continue;
        const char *mt = jstr(lib, "mediaType");
        const bool book = !mt || strcmp(mt, "book") == 0;
        int at = n;
        if (n >= max) {
            /* full: a book library still takes the place of an audio or podcast one */
            for (at = max - 1; at >= 0 && (!book || out[at].is_book); at--) {
            }
            if (at < 0) continue;
        } else {
            n++;
        }
        abs_library_t *l = &out[at];
        memset(l, 0, sizeof(*l));
        copy_utf8(l->id, sizeof(l->id), id);
        copy_utf8(l->name, sizeof(l->name), jstr(lib, "name"));
        l->is_book = book;
        l->display_order = (int)jint(lib, "displayOrder", 0);
    }
    cJSON_Delete(root);
    /* Stable insertion sort by displayOrder (sortedBy in the app). */
    for (int i = 1; i < n; i++) {
        abs_library_t tmp = out[i];
        int j = i;
        while (j > 0 && out[j - 1].display_order > tmp.display_order) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = tmp;
    }
    return n;
}

/* Fills an item from a minified, expanded or search result library item. */
static bool parse_item(const cJSON *it, abs_item_t *out)
{
    const char *id = jstr(it, "id");
    if (!id) return false;
    memset(out, 0, sizeof(*out));
    copy_utf8(out->id, sizeof(out->id), id);
    out->added_at = jint(it, "addedAt", 0);
    out->ebook_size = -1;
    const cJSON *media = cJSON_GetObjectItemCaseSensitive(it, "media");
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(media, "metadata");
    copy_utf8(out->title, sizeof(out->title), jstr(meta, "title"));
    const char *author = jstr(meta, "authorName");
    if (author && author[0]) {
        copy_utf8(out->author, sizeof(out->author), author);
    } else {
        /* Expanded items have authors[] instead of authorName: join the names. */
        const cJSON *authors = cJSON_GetObjectItemCaseSensitive(meta, "authors");
        const cJSON *a;
        size_t len = 0;
        cJSON_ArrayForEach(a, authors)
        {
            const char *name = jstr(a, "name");
            if (!name) continue;
            int w = snprintf(out->author + len, sizeof(out->author) - len, "%s%s", len ? ", " : "", name);
            if (w < 0 || (size_t)w >= sizeof(out->author) - len) {
                utf8_trim(out->author); /* snprintf may have cut a sequence */
                break;
            }
            len += (size_t)w;
        }
    }
    /* Expanded: media.ebookFile {ebookFormat, metadata.size}; minified: media.ebookFormat. */
    const cJSON *ebook_file = cJSON_GetObjectItemCaseSensitive(media, "ebookFile");
    const char *fmt = jstr(ebook_file, "ebookFormat");
    if (cJSON_IsObject(ebook_file)) {
        const cJSON *fmeta = cJSON_GetObjectItemCaseSensitive(ebook_file, "metadata");
        out->ebook_size = jint(fmeta, "size", -1);
    }
    if (!fmt) fmt = jstr(media, "ebookFormat");
    copy_utf8(out->ebook_format, sizeof(out->ebook_format), fmt);
    if (out->ebook_size < 0 && fmt && jint(media, "numAudioFiles", 0) == 0 &&
        jint(media, "numTracks", 0) == 0) {
        /* Minified, ebook-only item: the media size is the ebook's. */
        out->ebook_size = jint(media, "size", -1);
    }
    return true;
}

int abs_library_items(abs_client_t *c, const char *library_id, int page, int limit, abs_sort_t sort,
                      bool desc, abs_item_t *out, int max, int *total)
{
    static const char *const keys[] = {"media.metadata.title", "media.metadata.authorName", "addedAt"};
    char lib[ABS_ID_LEN * 3], filter[48], b64[16];
    url_encode(library_id, lib, sizeof(lib));
    base64("ebook", b64, sizeof(b64)); /* ABS filters are group.base64(value) */
    char raw_filter[32];
    snprintf(raw_filter, sizeof(raw_filter), "ebooks.%s", b64);
    url_encode(raw_filter, filter, sizeof(filter));
    int s = (int)sort;
    if (s < 0 || s > 2) s = 0;
    char url[URL_MAX];
    if (!make_url(c, url, "/api/libraries/%s/items?limit=%d&page=%d&minified=1&sort=%s&desc=%d&filter=%s",
                  lib, limit, page, keys[s], desc ? 1 : 0, filter)) {
        return ABS_ERR_HTTP;
    }
    cJSON *root;
    abs_err_t e = authed_json(c, url, CAP_PAGE, &root);
    if (e != ABS_OK) return e;
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(root, "results");
    if (!cJSON_IsArray(results)) {
        cJSON_Delete(root);
        set_error(c, "No \"results\" in the response");
        return ABS_ERR_PARSE;
    }
    if (total) *total = (int)jint(root, "total", 0);
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, results)
    {
        if (n >= max) break;
        if (parse_item(it, &out[n])) n++;
    }
    cJSON_Delete(root);
    return n;
}

int abs_search(abs_client_t *c, const char *library_id, const char *query, int limit, abs_item_t *out,
               int max)
{
    char lib[ABS_ID_LEN * 3], q[384];
    url_encode(library_id, lib, sizeof(lib));
    url_encode(query ? query : "", q, sizeof(q));
    if (limit <= 0) limit = max;
    char url[URL_MAX];
    if (!make_url(c, url, "/api/libraries/%s/search?q=%s&limit=%d", lib, q, limit)) return ABS_ERR_HTTP;
    cJSON *root;
    /* Search answers carry expanded items (an audiobook's every track): a bigger cap. */
    abs_err_t e = authed_json(c, url, CAP_ITEM, &root);
    if (e != ABS_OK) return e;
    int n = 0;
    const cJSON *book;
    cJSON_ArrayForEach(book, cJSON_GetObjectItemCaseSensitive(root, "book"))
    {
        if (n >= max) break;
        if (parse_item(cJSON_GetObjectItemCaseSensitive(book, "libraryItem"), &out[n]) &&
            out[n].ebook_format[0]) {
            n++;
        }
    }
    cJSON_Delete(root);
    return n;
}

int abs_search_all(abs_client_t *c, const char *query, int limit, abs_item_t *out, int max)
{
    abs_library_t *libs = calloc(ABS_SEARCH_LIBS, sizeof(*libs));
    if (!libs) return ABS_ERR_NOMEM;
    const int nl = abs_libraries(c, libs, ABS_SEARCH_LIBS);
    if (nl < 0) {
        free(libs);
        return nl;
    }
    int n = 0;
    for (int i = 0; i < nl && n < max; i++) {
        if (!libs[i].is_book) continue; /* podcasts have no ebooks */
        const int k = abs_search(c, libs[i].id, query, limit, out + n, max - n);
        if (k < 0) {
            free(libs);
            return k;
        }
        n += k;
    }
    free(libs);
    return n;
}

abs_err_t abs_item(abs_client_t *c, const char *item_id, abs_item_t *out)
{
    char id[ABS_ID_LEN * 3];
    url_encode(item_id, id, sizeof(id));
    char url[URL_MAX];
    if (!make_url(c, url, "/api/items/%s?expanded=1", id)) return ABS_ERR_HTTP;
    cJSON *root;
    abs_err_t e = authed_json(c, url, CAP_ITEM, &root);
    if (e != ABS_OK) return e;
    bool ok = parse_item(root, out);
    cJSON_Delete(root);
    if (!ok) {
        set_error(c, "Item without an id");
        return ABS_ERR_PARSE;
    }
    return ABS_OK;
}

/* AbsMediaProgress -> abs_progress_t. */
static bool parse_progress(const cJSON *o, abs_progress_t *p)
{
    const char *item = jstr(o, "libraryItemId");
    if (!item) return false;
    memset(p, 0, sizeof(*p));
    copy_utf8(p->id, sizeof(p->id), jstr(o, "id"));
    copy_utf8(p->item_id, sizeof(p->item_id), item);
    p->has_episode = jstr(o, "episodeId") != NULL;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, "progress");
    p->progress = cJSON_IsNumber(v) ? v->valuedouble : 0.0;
    p->is_finished = jbool(o, "isFinished");
    p->hide_from_continue = jbool(o, "hideFromContinueListening");
    /* A CFI that doesn't fit is dropped rather than cut: a cut CFI would point elsewhere.
     * The merge then works from ebookProgress alone. */
    const char *loc = jstr(o, "ebookLocation");
    if (loc && strlen(loc) < sizeof(p->ebook_location)) copy_utf8(p->ebook_location, sizeof(p->ebook_location), loc);
    v = cJSON_GetObjectItemCaseSensitive(o, "ebookProgress");
    p->has_ebook_progress = cJSON_IsNumber(v);
    p->ebook_progress = p->has_ebook_progress ? v->valuedouble : 0.0;
    p->last_update = jint(o, "lastUpdate", 0);
    p->started_at = jint(o, "startedAt", 0);
    p->finished_at = jint(o, "finishedAt", 0);
    return true;
}

abs_err_t abs_get_progress(abs_client_t *c, const char *item_id, abs_progress_t *out)
{
    char id[ABS_ID_LEN * 3];
    url_encode(item_id, id, sizeof(id));
    char url[URL_MAX];
    if (!make_url(c, url, "/api/me/progress/%s", id)) return ABS_ERR_HTTP;
    cJSON *root;
    abs_err_t e = authed_json(c, url, CAP_SMALL, &root);
    if (e != ABS_OK) return e;
    bool ok = parse_progress(root, out);
    cJSON_Delete(root);
    if (!ok) {
        set_error(c, "Progress without libraryItemId");
        return ABS_ERR_PARSE;
    }
    return ABS_OK;
}

abs_err_t abs_update_progress(abs_client_t *c, const char *item_id, const abs_progress_update_t *u)
{
    char id[ABS_ID_LEN * 3];
    url_encode(item_id, id, sizeof(id));
    char url[URL_MAX];
    if (!make_url(c, url, "/api/me/progress/%s", id)) return ABS_ERR_HTTP;
    cJSON *body = cJSON_CreateObject();
    if (!body) return ABS_ERR_NOMEM;
    if (u->ebook_location) {
        cJSON_AddStringToObject(body, "ebookLocation", u->ebook_location);
    } else {
        cJSON_AddNullToObject(body, "ebookLocation");
    }
    cJSON_AddNumberToObject(body, "ebookProgress", u->ebook_progress);
    cJSON_AddBoolToObject(body, "isFinished", u->is_finished);
    /* The server applies this as sent, so it both hides and unhides. */
    cJSON_AddBoolToObject(body, "hideFromContinueListening", u->hide_from_continue);
    char *text = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!text) return ABS_ERR_NOMEM;
    rd_http_resp_t resp;
    abs_err_t e = authed(c, "PATCH", url, text, CAP_SMALL, &resp);
    free(text);
    if (e == ABS_OK) rd_http_resp_free(&resp);
    return e;
}

abs_err_t abs_delete_progress(abs_client_t *c, const char *progress_id)
{
    char id[ABS_ID_LEN * 3];
    url_encode(progress_id, id, sizeof(id));
    char url[URL_MAX];
    if (!make_url(c, url, "/api/me/progress/%s", id)) return ABS_ERR_HTTP;
    rd_http_resp_t resp;
    abs_err_t e = authed(c, "DELETE", url, NULL, CAP_SMALL, &resp);
    if (e == ABS_OK) rd_http_resp_free(&resp);
    return e;
}

int abs_me_progress(abs_client_t *c, abs_progress_fn fn, void *arg)
{
    char url[URL_MAX];
    if (!make_url(c, url, "/api/me")) return ABS_ERR_HTTP;
    rd_http_resp_t resp;
    abs_err_t e = authed(c, "GET", url, NULL, CAP_ME, &resp);
    if (e != ABS_OK) return e;
    size_t a, b;
    if (!resp.body || !json_find_array(resp.body, resp.body_len, "mediaProgress", &a, &b)) {
        const bool json = resp.body && resp.body_len && (resp.body[0] == '{' || isspace((unsigned char)resp.body[0]));
        rd_http_resp_free(&resp);
        set_error(c, json ? "No \"mediaProgress\" in /api/me" : "Unexpected (not JSON) response");
        return ABS_ERR_PARSE;
    }
    /* One record at a time on the heap: abs_progress_t is ~800 bytes. */
    abs_progress_t *p = malloc(sizeof(*p));
    if (!p) {
        rd_http_resp_free(&resp);
        return ABS_ERR_NOMEM;
    }
    int n = 0;
    for (size_t i = a + 1; i < b - 1; i++) {
        if (resp.body[i] != '{') continue;
        const size_t end = json_skip(resp.body, b, i);
        if (!end) break;
        cJSON *o = cJSON_ParseWithLength(resp.body + i, end - i);
        if (!o) { /* out of memory, or damaged: a skipped record would read as deleted */
            n = ABS_ERR_PARSE;
            set_error(c, "Unreadable progress record in /api/me");
            break;
        }
        if (parse_progress(o, p)) {
            n++;
            if (fn) fn(p, arg);
        }
        cJSON_Delete(o);
        i = end - 1;
    }
    free(p);
    rd_http_resp_free(&resp);
    return n;
}

/* GET url to dest_path through the transport's download(), with one refresh on 401. */
static abs_err_t authed_download(abs_client_t *c, const char *url, const char *dest_path, bool resume,
                                 rd_http_progress_fn progress, void *arg)
{
    if (!c->tokens.access[0]) {
        set_error(c, "Not signed in");
        return ABS_ERR_UNAUTHORIZED;
    }
    char auth[ABS_TOKEN_LEN + 8];
    for (int attempt = 0; attempt < 2; attempt++) {
        rd_http_req_t req;
        init_req(c, &req, "GET", url, auth, sizeof(auth));
        req.timeout_ms = 60000; /* per-read timeout for slow servers; the transfer can take longer */
        req.resume = resume;
        rd_http_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        int64_t t0 = c->now_ms ? c->now_ms() : 0;
        int rc = c->http->download(c->http->ctx, &req, dest_path, progress, arg, &resp);
        c->last_status = resp.status;
        if (rc == -2) {
            rd_http_resp_free(&resp);
            set_error(c, "Download cancelled");
            return ABS_ERR_CANCELLED;
        }
        if (rc != 0) {
            set_error(c, "%s", resp.error[0] ? resp.error : "download failed");
            bool storage = resp.storage_error;
            rd_http_resp_free(&resp);
            return storage ? ABS_ERR_STORAGE : ABS_ERR_NETWORK;
        }
        report_date(c, &resp, t0);
        if (resp.status == 401 && attempt == 0 && c->tokens.refresh[0]) {
            rd_http_resp_free(&resp);
            abs_err_t e = abs_refresh(c);
            if (e != ABS_OK) return e;
            continue;
        }
        abs_err_t e = status_err(c, &resp);
        rd_http_resp_free(&resp);
        return e;
    }
    return ABS_ERR_UNAUTHORIZED; /* not reached */
}

abs_err_t abs_download_ebook(abs_client_t *c, const char *item_id, const char *dest_path,
                             rd_http_progress_fn progress, void *arg)
{
    char id[ABS_ID_LEN * 3];
    url_encode(item_id, id, sizeof(id));
    char url[URL_MAX];
    if (!make_url(c, url, "/api/items/%s/ebook", id)) return ABS_ERR_HTTP;
    return authed_download(c, url, dest_path, true, progress, arg);
}

abs_err_t abs_download_cover(abs_client_t *c, const char *item_id, int width, const char *dest_path)
{
    char id[ABS_ID_LEN * 3];
    url_encode(item_id, id, sizeof(id));
    char url[URL_MAX];
    if (!make_url(c, url, "/api/items/%s/cover?width=%d&format=jpeg", id, width)) return ABS_ERR_HTTP;
    return authed_download(c, url, dest_path, false, NULL, NULL);
}
