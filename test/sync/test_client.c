/* abs_client against a fake transport: the cases of abs-reader's AbsClientTest.kt plus the C
 * specifics (body caps, int64 numbers, both item shapes, .part downloads). */
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "abs_client.h"
#include "check.h"
#include "fake_http.h"

static char dir[256];
static int token_changes;
static abs_tokens_t last_tokens;
static int64_t seen_date, seen_local;
static int64_t fake_ms = 1700000000000LL;

static void on_tokens(const abs_tokens_t *t, void *arg)
{
    (void)arg;
    token_changes++;
    last_tokens = *t;
}

static void on_date(int64_t server, int64_t local, void *arg)
{
    (void)arg;
    seen_date = server;
    seen_local = local;
}

static int64_t now_ms(void)
{
    return fake_ms += 10;
}

static void setup(abs_client_t *c, fake_http_t *f, fake_handler_fn h, const char *access, const char *refresh)
{
    fake_http_init(f, h, NULL);
    abs_client_init(c, "https://abs.test", &f->ops);
    snprintf(c->tokens.access, sizeof(c->tokens.access), "%s", access);
    snprintf(c->tokens.refresh, sizeof(c->tokens.refresh), "%s", refresh);
    c->on_tokens = on_tokens;
    c->on_date = on_date;
    c->now_ms = now_ms;
    token_changes = 0;
    memset(&last_tokens, 0, sizeof(last_tokens));
}

static void normalizes_server_urls(void)
{
    char out[ABS_URL_LEN];
    abs_normalize_url(" abs.example.com/ ", out, sizeof(out));
    CHECK_EQ_STR(out, "https://abs.example.com");
    abs_normalize_url("http://192.168.1.5:13378//", out, sizeof(out));
    CHECK_EQ_STR(out, "http://192.168.1.5:13378");
    abs_normalize_url("https://host/abs/\n", out, sizeof(out));
    CHECK_EQ_STR(out, "https://host/abs"); /* sub-path kept */
    abs_client_t c;
    abs_client_init(&c, "host:13378/", NULL);
    CHECK_EQ_STR(c.base_url, "https://host:13378");
}

/* ---- status / login ---- */

static void h_status(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    CHECK_EQ_STR(fake_path(req), "/status");
    CHECK(fake_header(req, "Authorization") == NULL);
    fake_respond(resp, 200, "{\"app\":\"audiobookshelf\",\"serverVersion\":\"2.39.0\",\"isInit\":true}");
}

static void h_not_abs(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    fake_respond(resp, 200, "<html>router login</html>");
}

static void status_checks_the_app(void)
{
    abs_client_t c;
    fake_http_t f;
    char ver[32];
    setup(&c, &f, h_status, "", "");
    CHECK_EQ_INT(abs_status(&c, ver, sizeof(ver)), ABS_OK);
    CHECK_EQ_STR(ver, "2.39.0");
    setup(&c, &f, h_not_abs, "", "");
    CHECK_EQ_INT(abs_status(&c, ver, sizeof(ver)), ABS_ERR_NOT_ABS);
    CHECK_CONTAINS(c.last_error, "sign-in page"); /* a captive portal's page */
    f.down = true;
    CHECK_EQ_INT(abs_status(&c, ver, sizeof(ver)), ABS_ERR_NETWORK);
    CHECK_CONTAINS(c.last_error, "connection refused");
}

static void h_login(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    CHECK_EQ_STR(req->method, "POST");
    CHECK_EQ_STR(fake_path(req), "/login");
    CHECK_EQ_STR(fake_header(req, "x-return-tokens"), "true");
    CHECK_EQ_STR(req->content_type, "application/json");
    CHECK_CONTAINS(f->last_body, "\"username\":\"sam\"");
    CHECK_CONTAINS(f->last_body, "\"password\":\"p\\\"w\""); /* JSON-escaped */
    CHECK(fake_header(req, "Authorization") == NULL);
    fake_respond(resp, 200,
                 "{\"user\":{\"id\":\"u1\",\"username\":\"sam\",\"token\":\"legacy\",\"accessToken\":\"jwt\","
                 "\"refreshToken\":\"r1\",\"mediaProgress\":[{\"id\":\"p\",\"title\":\"]}\"}]},\"userDefaultLibraryId\":\"lib1\","
                 "\"serverSettings\":{\"version\":\"2.30.0\"}}");
}

static void h_login_legacy(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    fake_respond(resp, 200, "{\"user\":{\"id\":\"u2\",\"username\":\"old\",\"token\":\"legacy\"},\"userDefaultLibraryId\":null}");
}

static void h_login_401(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    fake_respond(resp, 401, "Unauthorized");
}

static void login_asks_for_refresh_tokens_and_parses_both_token_styles(void)
{
    abs_client_t c;
    fake_http_t f;
    char uid[ABS_ID_LEN], lib[ABS_ID_LEN];
    setup(&c, &f, h_login, "", "");
    CHECK_EQ_INT(abs_login(&c, "sam", "p\"w", uid, sizeof(uid), lib, sizeof(lib)), ABS_OK);
    CHECK_EQ_STR(c.tokens.access, "jwt");
    CHECK_EQ_STR(c.tokens.refresh, "r1");
    CHECK_EQ_STR(uid, "u1");
    CHECK_EQ_STR(lib, "lib1");
    CHECK_EQ_INT(token_changes, 1);
    CHECK_EQ_STR(last_tokens.access, "jwt");
    CHECK_EQ_INT(f.last_max_body, 4 * 1024 * 1024); /* the login answer carries the progress list */

    setup(&c, &f, h_login_legacy, "", "");
    CHECK_EQ_INT(abs_login(&c, "old", "pw", uid, sizeof(uid), lib, sizeof(lib)), ABS_OK);
    CHECK_EQ_STR(c.tokens.access, "legacy");
    CHECK_EQ_STR(c.tokens.refresh, "");
    CHECK_EQ_STR(lib, "");

    setup(&c, &f, h_login_401, "", "");
    CHECK_EQ_INT(abs_login(&c, "sam", "bad", NULL, 0, NULL, 0), ABS_ERR_BAD_LOGIN);
    CHECK_EQ_INT(token_changes, 0);
}

/* A refresh token longer than the reader keeps: the sign-in fails with a reason instead of
 * storing an empty refresh token that signs the reader out for good later. */
static char long_token[ABS_TOKEN_LEN + 200];

static void h_login_long_refresh(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    char *body = malloc(sizeof(long_token) + 200);
    snprintf(body, sizeof(long_token) + 200,
             "{\"user\":{\"id\":\"u1\",\"accessToken\":\"jwt\",\"refreshToken\":\"%s\"}}", long_token);
    fake_respond(resp, 200, body);
    free(body);
}

static void h_refresh_long(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    char *body = malloc(sizeof(long_token) + 200);
    snprintf(body, sizeof(long_token) + 200,
             "{\"user\":{\"id\":\"u1\",\"accessToken\":\"new\",\"refreshToken\":\"%s\"}}", long_token);
    fake_respond(resp, 200, body);
    free(body);
}

static void too_long_tokens_fail_loudly(void)
{
    memset(long_token, 'x', sizeof(long_token) - 1);
    long_token[sizeof(long_token) - 1] = '\0';
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_login_long_refresh, "", "");
    CHECK_EQ_INT(abs_login(&c, "sam", "pw", NULL, 0, NULL, 0), ABS_ERR_PARSE);
    CHECK_CONTAINS(c.last_error, "too long");
    CHECK_EQ_INT(token_changes, 0);
    CHECK_EQ_STR(c.tokens.access, "");

    /* A refresh answered with a token too long: the old refresh token is already spent, so
     * the session is dropped (and saved as dropped) with the reason. */
    setup(&c, &f, h_refresh_long, "old", "refresh-1");
    CHECK_EQ_INT(abs_refresh(&c), ABS_ERR_UNAUTHORIZED);
    CHECK_CONTAINS(c.last_error, "too long");
    CHECK_EQ_INT(token_changes, 1);
    CHECK_EQ_STR(last_tokens.refresh, "");
    CHECK_EQ_STR(c.tokens.access, "");
}

/* ---- API key sign-in ---- */

static int me_calls;
static int me_status = 200;

/* GET /api/me answers only for "Bearer key-123"; the user is the top-level object. */
static void h_me_key(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    me_calls++;
    CHECK_EQ_STR(req->method, "GET");
    CHECK_EQ_STR(fake_path(req), "/api/me");
    const char *auth = fake_header(req, "Authorization");
    if (me_status != 200) {
        fake_respond(resp, me_status, "Bad Gateway");
    } else if (!auth || strcmp(auth, "Bearer key-123") != 0) {
        fake_respond(resp, 401, "{\"error\":\"Unauthorized\"}");
    } else {
        fake_respond(resp, 200,
                     "{\"id\":\"u1\",\"username\":\"sam\",\"type\":\"user\","
                     "\"mediaProgress\":[{\"id\":\"p\",\"title\":\"]}\"}]}");
    }
}

static void api_key_signs_in_with_a_bearer_and_names_the_user(void)
{
    abs_client_t c;
    fake_http_t f;
    char uid[ABS_ID_LEN] = "", name[64] = "";
    setup(&c, &f, h_me_key, "", "");
    me_calls = 0;
    me_status = 200;
    CHECK_EQ_INT(abs_sign_in_key(&c, "key-123", uid, sizeof(uid), name, sizeof(name)), ABS_OK);
    CHECK_EQ_STR(uid, "u1");
    CHECK_EQ_STR(name, "sam");
    CHECK_EQ_STR(c.tokens.access, "key-123");
    CHECK_EQ_STR(c.tokens.refresh, ""); /* a key has no refresh token */
    CHECK_EQ_INT(me_calls, 1);
    CHECK_EQ_INT(token_changes, 0); /* nothing to store: the key was set over the console */
    CHECK_EQ_INT(f.last_max_body, 4 * 1024 * 1024); /* /api/me carries the progress list */
    /* the key's client carries on with ordinary calls using the same Bearer */
    CHECK(fake_logged(&f, "GET /api/me"));
}

static void a_rejected_key_is_a_bad_login_and_is_not_kept(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_me_key, "", "");
    me_calls = 0;
    me_status = 200;
    CHECK_EQ_INT(abs_sign_in_key(&c, "revoked", NULL, 0, NULL, 0), ABS_ERR_BAD_LOGIN);
    CHECK_EQ_INT(me_calls, 1); /* a 401 is not retried: there is no refresh token */
    CHECK_EQ_STR(c.tokens.access, "");
    CHECK_CONTAINS(c.last_error, "doesn't accept this sign-in key");
}

static void a_server_outage_is_not_a_bad_key(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_me_key, "", "");
    me_status = 502;
    CHECK_EQ_INT(abs_sign_in_key(&c, "key-123", NULL, 0, NULL, 0), ABS_ERR_HTTP);
    me_status = 200;
    setup(&c, &f, h_me_key, "", "");
    f.down = true;
    CHECK_EQ_INT(abs_sign_in_key(&c, "key-123", NULL, 0, NULL, 0), ABS_ERR_NETWORK);
}

static void missing_or_oversized_keys_are_refused_before_asking_the_server(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_me_key, "", "");
    me_calls = 0;
    CHECK_EQ_INT(abs_sign_in_key(&c, "", NULL, 0, NULL, 0), ABS_ERR_BAD_LOGIN);
    CHECK_EQ_INT(abs_sign_in_key(&c, NULL, NULL, 0, NULL, 0), ABS_ERR_BAD_LOGIN);
    memset(long_token, 'x', sizeof(long_token) - 1);
    long_token[sizeof(long_token) - 1] = '\0';
    CHECK_EQ_INT(abs_sign_in_key(&c, long_token, NULL, 0, NULL, 0), ABS_ERR_PARSE);
    CHECK_CONTAINS(c.last_error, "too long");
    CHECK_EQ_INT(me_calls, 0);
}

/* A key that stops working later (revoked) is an ordinary 401 on a call: no refresh attempt,
 * the caller sees ABS_ERR_UNAUTHORIZED. */
static void a_revoked_key_surfaces_unauthorized_without_a_refresh(void)
{
    abs_client_t c;
    fake_http_t f;
    abs_library_t libs[4];
    setup(&c, &f, h_login_401, "revoked", ""); /* answers 401 to everything */
    CHECK_EQ_INT(abs_libraries(&c, libs, 4), ABS_ERR_UNAUTHORIZED);
    CHECK(!fake_logged(&f, "POST /auth/refresh"));
}

/* ---- refresh ---- */

static int library_calls, refresh_calls;
static int refresh_status;

/* Libraries answer 401 until called with "Bearer new"; refresh answers per refresh_status. */
static void h_refresh(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    strcpy(resp->date, "Sun, 06 Nov 1994 08:49:37 GMT");
    if (strcmp(fake_path(req), "/api/libraries") == 0) {
        library_calls++;
        const char *auth = fake_header(req, "Authorization");
        if (auth && strcmp(auth, "Bearer new") == 0) {
            fake_respond(resp, 200,
                         "{\"libraries\":[{\"id\":\"b\",\"name\":\"Books\",\"displayOrder\":2,\"mediaType\":\"book\"},"
                         "{\"id\":\"a\",\"name\":\"Pods\",\"displayOrder\":1,\"mediaType\":\"podcast\"},"
                         "{\"id\":\"c\",\"name\":\"More\",\"displayOrder\":2}]}");
        } else {
            fake_respond(resp, 401, "Unauthorized");
        }
    } else if (strcmp(fake_path(req), "/auth/refresh") == 0) {
        refresh_calls++;
        CHECK_EQ_STR(req->method, "POST");
        CHECK_EQ_STR(fake_header(req, "x-refresh-token"), "refresh-1");
        CHECK(fake_header(req, "Authorization") == NULL);
        if (refresh_status == 200) {
            fake_respond(resp, 200, "{\"user\":{\"id\":\"u\",\"username\":\"s\",\"accessToken\":\"new\",\"refreshToken\":\"refresh-2\"}}");
        } else if (refresh_status == 401) {
            fake_respond(resp, 401, "{\"error\":\"Invalid refresh token\"}");
        } else {
            fake_respond(resp, refresh_status, "Bad Gateway");
        }
    } else {
        CHECK(!"unexpected path");
        fake_respond(resp, 500, "unexpected");
    }
}

static void refreshes_once_on_401_and_retries(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_refresh, "old", "refresh-1");
    library_calls = refresh_calls = 0;
    refresh_status = 200;
    abs_library_t libs[4];
    int n = abs_libraries(&c, libs, 4);
    CHECK_EQ_INT(n, 3);
    /* Sorted by displayOrder, stable for equal orders. */
    CHECK_EQ_STR(libs[0].id, "a");
    CHECK_EQ_STR(libs[1].id, "b");
    CHECK_EQ_STR(libs[2].id, "c");
    CHECK(!libs[0].is_book && libs[1].is_book && libs[2].is_book);
    CHECK_EQ_INT(library_calls, 2);
    CHECK_EQ_INT(refresh_calls, 1);
    CHECK_EQ_STR(c.tokens.access, "new");
    CHECK_EQ_STR(c.tokens.refresh, "refresh-2");
    /* The rotated pair reached the token store. */
    CHECK_EQ_INT(token_changes, 1);
    CHECK_EQ_STR(last_tokens.refresh, "refresh-2");
    CHECK(fake_logged(&f, "POST /auth/refresh"));
}

static void rejected_refresh_token_surfaces_unauthorized(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_refresh, "old", "refresh-1");
    library_calls = refresh_calls = 0;
    refresh_status = 401;
    abs_library_t libs[4];
    CHECK_EQ_INT(abs_libraries(&c, libs, 4), ABS_ERR_UNAUTHORIZED);
    CHECK_EQ_INT(library_calls, 1);
    CHECK_EQ_INT(token_changes, 0);
}

static void server_error_while_refreshing_is_not_an_expired_session(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_refresh, "old", "refresh-1");
    refresh_status = 502;
    abs_library_t libs[4];
    CHECK_EQ_INT(abs_libraries(&c, libs, 4), ABS_ERR_HTTP);
    CHECK_EQ_INT(c.last_status, 502);
    CHECK_EQ_STR(c.tokens.refresh, "refresh-1");
    CHECK_EQ_INT(token_changes, 0);
}

static void legacy_token_without_refresh_surfaces_unauthorized(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_refresh, "legacy", "");
    library_calls = refresh_calls = 0;
    abs_library_t libs[4];
    CHECK_EQ_INT(abs_libraries(&c, libs, 4), ABS_ERR_UNAUTHORIZED);
    CHECK_EQ_INT(refresh_calls, 0);
    CHECK_EQ_INT(library_calls, 1);
    /* No token at all: nothing is sent. */
    setup(&c, &f, h_refresh, "", "");
    CHECK_EQ_INT(abs_libraries(&c, libs, 4), ABS_ERR_UNAUTHORIZED);
    CHECK_EQ_INT(f.nreq, 0);
}

static void explicit_refresh(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_refresh, "old", "refresh-1");
    refresh_status = 200;
    CHECK_EQ_INT(abs_refresh(&c), ABS_OK);
    CHECK_EQ_STR(c.tokens.access, "new");
    CHECK_EQ_INT(token_changes, 1);
    setup(&c, &f, h_refresh, "old", "");
    CHECK_EQ_INT(abs_refresh(&c), ABS_ERR_UNAUTHORIZED);
}

static void reports_the_servers_date_header_for_clock_skew(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_refresh, "new", "");
    seen_date = seen_local = 0;
    abs_library_t libs[4];
    int64_t before = fake_ms;
    CHECK_EQ_INT(abs_libraries(&c, libs, 4), 3);
    CHECK_EQ_INT(seen_date, 784111777000LL);
    CHECK(seen_local > before && seen_local < fake_ms); /* midpoint of send and receive */

    /* room for two: the book libraries win over the podcast one */
    CHECK_EQ_INT(abs_libraries(&c, libs, 2), 2);
    CHECK(libs[0].is_book && libs[1].is_book);
    CHECK_EQ_STR(libs[0].id, "b");
    CHECK_EQ_STR(libs[1].id, "c");
}

/* ---- items ---- */

static void h_items(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    CHECK_EQ_STR(fake_path(req), "/abs/api/libraries/lib1/items?limit=50&page=2&minified=1"
                                 "&sort=media.metadata.authorName&desc=1&filter=ebooks.ZWJvb2s%3D");
    CHECK_EQ_STR(fake_header(req, "Authorization"), "Bearer t");
    CHECK_EQ_STR(fake_header(req, "CF-Access-Client-Id"), "cf-id");
    fake_respond(resp, 200,
                 "{\"results\":["
                 "{\"id\":\"i1\",\"libraryId\":\"lib1\",\"addedAt\":1797529775630,\"media\":{\"metadata\":"
                 "{\"title\":\"Dune\",\"authorName\":\"Frank Herbert\",\"seriesName\":\"Dune #1\"},"
                 "\"numTracks\":0,\"numAudioFiles\":0,\"size\":3000000000,\"ebookFormat\":\"epub\"}},"
                 "{\"id\":\"i2\",\"media\":{\"metadata\":{\"title\":\"Both\",\"authorName\":\"A\"},"
                 "\"numTracks\":12,\"numAudioFiles\":12,\"size\":900000000,\"ebookFormat\":\"pdf\"}},"
                 "{\"id\":\"i3\",\"media\":{\"metadata\":{\"title\":\"Audio only\"},\"ebookFormat\":null}},"
                 "{\"noid\":true}"
                 "],\"total\":101,\"limit\":50,\"page\":2}");
}

static void items_request_filters_to_ebooks(void)
{
    abs_client_t c;
    fake_http_t f;
    fake_http_init(&f, h_items, NULL);
    abs_client_init(&c, "https://abs.test/abs/", &f.ops);
    strcpy(c.tokens.access, "t");
    c.extra_headers[0].name = "CF-Access-Client-Id";
    c.extra_headers[0].value = "cf-id";
    c.nextra = 1;
    abs_item_t items[8];
    int total = 0;
    int n = abs_library_items(&c, "lib1", 2, 50, ABS_SORT_AUTHOR, true, items, 8, &total);
    CHECK_EQ_INT(n, 3);
    CHECK_EQ_INT(total, 101);
    CHECK_EQ_INT(f.last_max_body, 512 * 1024);
    CHECK_EQ_STR(items[0].id, "i1");
    CHECK_EQ_STR(items[0].title, "Dune");
    CHECK_EQ_STR(items[0].author, "Frank Herbert");
    CHECK_EQ_STR(items[0].ebook_format, "epub");
    CHECK_EQ_INT(items[0].ebook_size, 3000000000LL); /* > 2^31 */
    CHECK_EQ_INT(items[0].added_at, 1797529775630LL);
    CHECK_EQ_STR(items[1].ebook_format, "pdf");
    CHECK_EQ_INT(items[1].ebook_size, -1); /* media size includes the audio */
    CHECK_EQ_STR(items[2].ebook_format, "");
    CHECK_EQ_INT(items[2].ebook_size, -1);
    CHECK_EQ_STR(items[2].author, "");
    /* max caps the count. */
    CHECK_EQ_INT(abs_library_items(&c, "lib1", 2, 50, ABS_SORT_AUTHOR, true, items, 1, NULL), 1);
}

static void h_item(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    if (strncmp(fake_path(req), "/api/items/", 11) == 0) {
        CHECK_EQ_STR(fake_path(req), "/api/items/i%2F9?expanded=1");
        fake_respond(resp, 200,
                     "{\"id\":\"i/9\",\"libraryId\":\"lib1\",\"media\":{\"metadata\":{\"title\":\"T\\u00e9st\","
                     "\"authors\":[{\"id\":\"a1\",\"name\":\"Ann\"},{\"id\":\"a2\",\"name\":\"Bo\"}]},"
                     "\"ebookFile\":{\"ino\":\"1\",\"ebookFormat\":\"epub\",\"metadata\":{\"filename\":\"b.epub\","
                     "\"size\":4294967297}}}}");
    } else {
        CHECK_EQ_STR(fake_path(req), "/api/libraries/lib1/search?q=dune%20%26%20more&limit=8");
        /* an audiobook without an ebook between two ebooks, a PDF, a result without an item */
        fake_respond(resp, 200,
                     "{\"book\":[{\"libraryItem\":{\"id\":\"i1\",\"media\":{\"metadata\":{\"title\":\"Dune\","
                     "\"authorName\":\"Frank Herbert\"},\"ebookFile\":{\"ino\":\"2\",\"ebookFormat\":\"epub\","
                     "\"metadata\":{\"size\":1234}}}},\"matchKey\":\"title\",\"matchText\":\"Dune\"},"
                     "{\"libraryItem\":{\"id\":\"a1\",\"media\":{\"metadata\":{\"title\":\"Dune (audio)\"},"
                     "\"ebookFile\":null,\"audioFiles\":[{\"ino\":\"3\"}]}}},"
                     "{\"matchKey\":\"title\"},"
                     "{\"libraryItem\":{\"id\":\"i2\",\"media\":{\"metadata\":{\"title\":\"Dune Messiah\","
                     "\"authors\":[{\"name\":\"Frank Herbert\"}]},\"ebookFile\":{\"ebookFormat\":\"pdf\"}}}}],"
                     "\"authors\":[],\"series\":[]}");
    }
}

static void expanded_item_and_search(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_item, "t", "");
    abs_item_t it;
    CHECK_EQ_INT(abs_item(&c, "i/9", &it), ABS_OK);
    CHECK_EQ_STR(it.id, "i/9");
    CHECK_EQ_STR(it.title, "T\xc3\xa9st");
    CHECK_EQ_STR(it.author, "Ann, Bo");
    CHECK_EQ_STR(it.ebook_format, "epub");
    CHECK_EQ_INT(it.ebook_size, 4294967297LL);
    abs_item_t found[5];
    CHECK_EQ_INT(abs_search(&c, "lib1", "dune & more", 8, found, 5), 2); /* ebooks only */
    CHECK_EQ_STR(found[0].title, "Dune");
    CHECK_EQ_STR(found[0].id, "i1");
    CHECK_EQ_INT(found[0].ebook_size, 1234);
    CHECK_EQ_STR(found[1].id, "i2");
    CHECK_EQ_STR(found[1].ebook_format, "pdf"); /* listed, marked "can't open" by the screen */
    CHECK_EQ_STR(found[1].author, "Frank Herbert");
    CHECK_EQ_INT(f.last_max_body, 1024 * 1024);
    /* max caps what is kept */
    CHECK_EQ_INT(abs_search(&c, "lib1", "dune & more", 8, found, 1), 1);
    CHECK_EQ_STR(found[0].id, "i1");
}

/* Search everywhere: a podcast library (never searched) and two book libraries. */
static int search_calls_b, search_calls_s, search_fail_s;

static void h_search_all(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    const char *path = fake_path(req);
    if (strcmp(path, "/api/libraries") == 0) {
        fake_respond(resp, 200,
                     "{\"libraries\":[{\"id\":\"s\",\"name\":\"Second\",\"displayOrder\":3,\"mediaType\":\"book\"},"
                     "{\"id\":\"p\",\"name\":\"Pods\",\"displayOrder\":1,\"mediaType\":\"podcast\"},"
                     "{\"id\":\"b\",\"name\":\"Books\",\"displayOrder\":2,\"mediaType\":\"book\"}]}");
    } else if (strcmp(path, "/api/libraries/b/search?q=sea&limit=25") == 0) {
        search_calls_b++;
        fake_respond(resp, 200,
                     "{\"book\":[{\"libraryItem\":{\"id\":\"b1\",\"media\":{\"metadata\":{\"title\":\"Sea One\"},"
                     "\"ebookFile\":{\"ebookFormat\":\"epub\"}}}},"
                     "{\"libraryItem\":{\"id\":\"b2\",\"media\":{\"metadata\":{\"title\":\"Sea Two\"},"
                     "\"ebookFile\":{\"ebookFormat\":\"epub\"}}}}]}");
    } else if (strcmp(path, "/api/libraries/s/search?q=sea&limit=25") == 0) {
        search_calls_s++;
        if (search_fail_s) {
            fake_respond(resp, 500, "boom");
        } else {
            fake_respond(resp, 200,
                         "{\"book\":[{\"libraryItem\":{\"id\":\"s1\",\"media\":{\"metadata\":{\"title\":\"Sea Three\"},"
                         "\"ebookFile\":{\"ebookFormat\":\"epub\"}}}}]}");
        }
    } else {
        CHECK(!"unexpected path (a podcast library searched?)");
        fake_respond(resp, 500, "unexpected");
    }
}

static void search_all_looks_in_every_book_library(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_search_all, "t", "");
    abs_item_t found[5];
    search_calls_b = search_calls_s = search_fail_s = 0;
    /* both book libraries, in display order; the podcast library isn't asked */
    CHECK_EQ_INT(abs_search_all(&c, "sea", 25, found, 5), 3);
    CHECK_EQ_STR(found[0].id, "b1");
    CHECK_EQ_STR(found[1].id, "b2");
    CHECK_EQ_STR(found[2].id, "s1");
    CHECK_EQ_INT(search_calls_b, 1);
    CHECK_EQ_INT(search_calls_s, 1);
    /* full after the first library: the second isn't asked */
    CHECK_EQ_INT(abs_search_all(&c, "sea", 25, found, 2), 2);
    CHECK_EQ_INT(search_calls_s, 1);
    /* an error in any library is the answer (no half list shown as complete) */
    search_fail_s = 1;
    CHECK(abs_search_all(&c, "sea", 25, found, 5) < 0);
}

/* ---- progress ---- */

static void h_progress(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    const char *path = fake_path(req);
    if (strcmp(req->method, "GET") == 0 && strcmp(path, "/api/me/progress/item1") == 0) {
        fake_respond(resp, 200,
                     "{\"id\":\"prog-77\",\"libraryItemId\":\"item1\",\"episodeId\":null,\"progress\":0,"
                     "\"isFinished\":false,\"hideFromContinueListening\":true,"
                     "\"ebookLocation\":\"epubcfi(/6/4!/4/2/6)\",\"ebookProgress\":0.4321,"
                     "\"lastUpdate\":1797529775630,\"startedAt\":1797529000000,\"finishedAt\":null}");
    } else if (strcmp(req->method, "GET") == 0 && strcmp(path, "/api/me/progress/pod") == 0) {
        fake_respond(resp, 200,
                     "{\"id\":\"p2\",\"libraryItemId\":\"pod\",\"episodeId\":\"ep1\",\"progress\":0.5,"
                     "\"ebookLocation\":null,\"lastUpdate\":5,\"finishedAt\":1797529775999}");
    } else if (strcmp(req->method, "GET") == 0) {
        fake_respond(resp, 404, "Not Found");
    } else if (strcmp(req->method, "PATCH") == 0) {
        CHECK_EQ_STR(path, "/api/me/progress/item1");
        CHECK_EQ_STR(req->content_type, "application/json");
        CHECK(req->body_len == strlen(f->last_body));
        fake_respond(resp, 200, "");
    } else if (strcmp(req->method, "DELETE") == 0) {
        CHECK_EQ_STR(path, "/api/me/progress/prog-77");
        CHECK(req->body == NULL);
        fake_respond(resp, 200, "OK");
    }
}

static void progress_get_update_delete(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_progress, "t", "");
    abs_progress_t p;
    CHECK_EQ_INT(abs_get_progress(&c, "item1", &p), ABS_OK);
    CHECK_EQ_STR(p.id, "prog-77");
    CHECK_EQ_STR(p.item_id, "item1");
    CHECK(!p.has_episode && !p.is_finished && p.hide_from_continue);
    CHECK_EQ_STR(p.ebook_location, "epubcfi(/6/4!/4/2/6)");
    CHECK(p.has_ebook_progress);
    CHECK_NEAR(p.ebook_progress, 0.4321, 1e-12);
    CHECK_EQ_INT(p.last_update, 1797529775630LL);
    CHECK_EQ_INT(p.started_at, 1797529000000LL);
    CHECK_EQ_INT(p.finished_at, 0);

    CHECK_EQ_INT(abs_get_progress(&c, "pod", &p), ABS_OK);
    CHECK(p.has_episode && !p.has_ebook_progress);
    CHECK_EQ_STR(p.ebook_location, "");
    CHECK_EQ_INT(p.finished_at, 1797529775999LL);

    /* Missing progress (never opened) is NOT_FOUND. */
    CHECK_EQ_INT(abs_get_progress(&c, "x", &p), ABS_ERR_NOT_FOUND);
    CHECK_EQ_INT(c.last_status, 404);

    abs_progress_update_t u = {.ebook_location = "epubcfi(/6/4!/4)", .ebook_progress = 0.25};
    CHECK_EQ_INT(abs_update_progress(&c, "item1", &u), ABS_OK);
    CHECK_CONTAINS(f.last_body, "\"ebookLocation\":\"epubcfi(/6/4!/4)\"");
    CHECK_CONTAINS(f.last_body, "\"ebookProgress\":0.25");
    CHECK_CONTAINS(f.last_body, "\"isFinished\":false");
    CHECK_CONTAINS(f.last_body, "\"hideFromContinueListening\":false");
    abs_progress_update_t u2 = {.ebook_location = NULL, .ebook_progress = 1.0, .is_finished = true, .hide_from_continue = true};
    CHECK_EQ_INT(abs_update_progress(&c, "item1", &u2), ABS_OK);
    CHECK_CONTAINS(f.last_body, "\"ebookLocation\":null");
    CHECK_CONTAINS(f.last_body, "\"isFinished\":true");
    CHECK_CONTAINS(f.last_body, "\"hideFromContinueListening\":true");

    CHECK_EQ_INT(abs_delete_progress(&c, "prog-77"), ABS_OK);
    CHECK(fake_logged(&f, "DELETE /api/me/progress/prog-77"));
}

static void h_me(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    CHECK_EQ_STR(fake_path(req), "/api/me");
    fake_respond(resp, 200,
                 "{\"id\":\"u\",\"username\":\"u\",\"mediaProgress\":["
                 "{\"id\":\"p1\",\"libraryItemId\":\"kept\",\"ebookProgress\":0.5,\"lastUpdate\":2000},"
                 "{\"id\":\"p2\",\"libraryItemId\":\"audio\",\"progress\":0.5,\"lastUpdate\":9000},"
                 "{\"id\":\"bad\"}]}");
}

static void h_me_tricky(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    fake_respond(resp, 200,
                 "{\"id\":\"u\",\"bookmarks\":[{\"title\":\"\\\"mediaProgress\\\": [ { ]\"}],"
                 "\"mediaProgress\" : [ "
                 "{\"id\":\"p1\",\"libraryItemId\":\"kept\",\"ebookProgress\":0.5,\"lastUpdate\":2000,"
                 "\"ebookLocation\":\"epubcfi(/6/4!/4/2[a{b}]/1:0)\"},"
                 "{\"id\":\"p2\",\"libraryItemId\":\"x\\\"}{\",\"progress\":0.5,\"lastUpdate\":9000,"
                 "\"extra\":{\"nested\":[1,{\"a\":\"]\"}]}},"
                 "{\"id\":\"p3\",\"libraryItemId\":\"third\",\"progress\":0.1,\"lastUpdate\":1}],"
                 "\"after\":{\"mediaProgress\":[{\"id\":\"no\",\"libraryItemId\":\"no\",\"lastUpdate\":1}]}}");
}

static int me_count;
static void on_me(const abs_progress_t *p, void *arg)
{
    CHECK(arg == &me_count);
    if (me_count == 0) {
        CHECK_EQ_STR(p->item_id, "kept");
        CHECK_NEAR(p->ebook_progress, 0.5, 0);
    }
    me_count++;
}

static void me_progress_streams_records(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_me, "t", "");
    me_count = 0;
    CHECK_EQ_INT(abs_me_progress(&c, on_me, &me_count), 2);
    CHECK_EQ_INT(me_count, 2);
    CHECK_EQ_INT(f.last_max_body, 4 * 1024 * 1024);

    /* the list is walked object by object: strings with brackets, braces, quotes and a key
     * named like the list inside a title don't confuse it */
    setup(&c, &f, h_me_tricky, "t", "");
    me_count = 0;
    CHECK_EQ_INT(abs_me_progress(&c, on_me, &me_count), 3);
    CHECK_EQ_INT(me_count, 3);
}

static void h_garbage(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    (void)req;
    fake_respond(resp, 200, "<html>captive portal</html>");
}

static void unexpected_bodies_are_parse_errors(void)
{
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_garbage, "t", "");
    abs_library_t libs[2];
    CHECK_EQ_INT(abs_libraries(&c, libs, 2), ABS_ERR_PARSE);
    CHECK_EQ_INT(abs_me_progress(&c, NULL, NULL), ABS_ERR_PARSE);
    abs_progress_t p;
    CHECK_EQ_INT(abs_get_progress(&c, "x", &p), ABS_ERR_PARSE);
    CHECK(strcmp(abs_err_str(ABS_ERR_PARSE), "Unknown error") != 0);
}

/* ---- download ---- */

static char *payload;
static size_t payload_len;
static int dl_status = 200;
static int dl_calls;

static void h_download(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    (void)f;
    dl_calls++;
    const char *auth = fake_header(req, "Authorization");
    if (strcmp(fake_path(req), "/auth/refresh") == 0) {
        fake_respond(resp, 200, "{\"user\":{\"accessToken\":\"new\",\"refreshToken\":\"r2\"}}");
        return;
    }
    if (!auth || strcmp(auth, "Bearer new") != 0) {
        fake_respond(resp, 401, "Unauthorized");
        return;
    }
    CHECK(strncmp(fake_path(req), "/api/items/i/", 13) == 0); /* the ebook, or a cover */
    if (dl_status != 200) {
        fake_respond(resp, dl_status, "Not Found");
        return;
    }
    resp->status = 200;
    resp->body = malloc(payload_len);
    memcpy(resp->body, payload, payload_len);
    resp->body_len = payload_len;
}

static int64_t last_done;
static bool on_progress(int64_t done, int64_t total, void *arg)
{
    (void)arg;
    CHECK_EQ_INT(total, (int64_t)payload_len);
    last_done = done;
    return true;
}

static bool cancel_at_half(int64_t done, int64_t total, void *arg)
{
    (void)arg;
    return done < total / 2;
}

static bool exists(const char *path)
{
    return access(path, F_OK) == 0;
}

static void downloads(void)
{
    payload_len = 200000;
    payload = malloc(payload_len);
    for (size_t i = 0; i < payload_len; i++) payload[i] = (char)(i % 251);
    char dest[320], part[340];
    snprintf(dest, sizeof(dest), "%s/book.epub", dir);
    snprintf(part, sizeof(part), "%s.part", dest);

    /* Writes the file atomically, refreshing the token on the way. */
    abs_client_t c;
    fake_http_t f;
    setup(&c, &f, h_download, "old", "r1");
    dl_status = 200;
    dl_calls = 0;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, on_progress, NULL), ABS_OK);
    CHECK_EQ_INT(dl_calls, 3); /* 401, refresh, retry */
    CHECK_EQ_STR(c.tokens.access, "new");
    struct stat st;
    CHECK(stat(dest, &st) == 0 && st.st_size == (off_t)payload_len);
    CHECK_EQ_INT(last_done, (int64_t)payload_len);
    CHECK(!exists(part));
    FILE *fp = fopen(dest, "rb");
    char *back = malloc(payload_len);
    CHECK(fread(back, 1, payload_len, fp) == payload_len);
    fclose(fp);
    CHECK(memcmp(back, payload, payload_len) == 0);
    free(back);
    remove(dest);

    /* The connection drops halfway: a network error, and what arrived is kept... */
    f.fail_after = 100000;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, NULL, NULL), ABS_ERR_NETWORK);
    CHECK(stat(part, &st) == 0 && st.st_size == 100000 && !exists(dest));
    f.fail_after = 0;
    /* ...so the next attempt continues from there and the file comes out whole */
    last_done = 0;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, on_progress, NULL), ABS_OK);
    CHECK_EQ_INT(f.last_from, 100000);
    CHECK_EQ_INT(last_done, (int64_t)payload_len);
    CHECK(!exists(part));
    fp = fopen(dest, "rb");
    back = malloc(payload_len);
    CHECK(fp && fread(back, 1, payload_len, fp) == payload_len);
    if (fp) fclose(fp);
    CHECK(memcmp(back, payload, payload_len) == 0);
    free(back);
    remove(dest);
    /* a server that ignores the Range sends it all again: the .part starts over */
    f.fail_after = 50000;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, NULL, NULL), ABS_ERR_NETWORK);
    f.fail_after = 0;
    f.ignore_range = true;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, NULL, NULL), ABS_OK);
    CHECK_EQ_INT(f.last_from, 0);
    CHECK(stat(dest, &st) == 0 && st.st_size == (off_t)payload_len);
    f.ignore_range = false;
    remove(dest);
    /* a cover is never continued: a drop leaves nothing */
    f.fail_after = 100000;
    CHECK_EQ_INT(abs_download_cover(&c, "i", 100, dest), ABS_ERR_NETWORK);
    CHECK(!exists(part));
    f.fail_after = 0;

    /* Cancelled from the progress callback. */
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, cancel_at_half, NULL), ABS_ERR_CANCELLED);
    CHECK(!exists(part) && !exists(dest));

    /* Not on the server. */
    dl_status = 404;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, NULL, NULL), ABS_ERR_NOT_FOUND);
    CHECK(!exists(dest));
    dl_status = 200;

    /* An unwritable destination is a storage error, not a network error. */
    char bad[340];
    snprintf(bad, sizeof(bad), "%s/missing-dir/book.epub", dir);
    CHECK_EQ_INT(abs_download_ebook(&c, "i", bad, NULL, NULL), ABS_ERR_STORAGE);

    /* Wi-Fi down. */
    f.down = true;
    CHECK_EQ_INT(abs_download_ebook(&c, "i", dest, NULL, NULL), ABS_ERR_NETWORK);
    free(payload);
}

int main(void)
{
    snprintf(dir, sizeof(dir), "/tmp/rd_client_XXXXXX");
    if (!mkdtemp(dir)) return 2;
    RUN(normalizes_server_urls);
    RUN(status_checks_the_app);
    RUN(login_asks_for_refresh_tokens_and_parses_both_token_styles);
    RUN(too_long_tokens_fail_loudly);
    RUN(api_key_signs_in_with_a_bearer_and_names_the_user);
    RUN(a_rejected_key_is_a_bad_login_and_is_not_kept);
    RUN(a_server_outage_is_not_a_bad_key);
    RUN(missing_or_oversized_keys_are_refused_before_asking_the_server);
    RUN(a_revoked_key_surfaces_unauthorized_without_a_refresh);
    RUN(refreshes_once_on_401_and_retries);
    RUN(rejected_refresh_token_surfaces_unauthorized);
    RUN(server_error_while_refreshing_is_not_an_expired_session);
    RUN(legacy_token_without_refresh_surfaces_unauthorized);
    RUN(explicit_refresh);
    RUN(reports_the_servers_date_header_for_clock_skew);
    RUN(items_request_filters_to_ebooks);
    RUN(expanded_item_and_search);
    RUN(search_all_looks_in_every_book_library);
    RUN(progress_get_update_delete);
    RUN(me_progress_streams_records);
    RUN(unexpected_bodies_are_parse_errors);
    RUN(downloads);
    rmdir(dir);
    CHECK_DONE();
}
