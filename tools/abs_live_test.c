/* End-to-end test of the ABS client and the progress sync against a real Audiobookshelf
 * server (host build with libcurl; see docs/TESTING.md). Not a ctest: it needs a server.
 *
 *   abs_live_test <url> <user> [password]     (or ABS_TEST_URL / ABS_TEST_USER / ABS_TEST_PASSWORD)
 *
 * Use a test server: it writes and deletes reading progress for the first EPUB it finds.
 * It also fetches that book's cover the way the T5 does (540 px and 96 px JPEGs) and runs it
 * through the cover pipeline (main/cover), comparing the built-in decoder with libjpeg.
 * "Device A" is the T5 code path (rd_sync_*); "device B" is a second login standing in for
 * the web reader or the Android app. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "abs_client.h"
#include "rd_cover.h"
#include "rd_http_curl.h"
#include "rd_sync.h"

static int passed, failed;

#define EXPECT(cond, ...) expect((cond), #cond, __LINE__, __VA_ARGS__)
static bool expect(bool ok, const char *what, int line, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (ok) {
        passed++;
        printf("  PASS  %s\n", msg);
    } else {
        failed++;
        printf("  FAIL  %s   [line %d: %s]\n", msg, line, what);
    }
    return ok;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static int token_updates;
static void on_tokens(const abs_tokens_t *t, void *arg)
{
    (void)t;
    (void)arg;
    token_updates++;
}

static void on_date(int64_t server, int64_t local, void *arg)
{
    rd_clock_record(arg, server, local);
}

static bool on_dl(int64_t done, int64_t total, void *arg)
{
    *(int64_t *)arg = done;
    (void)total;
    return true;
}

/* A transport wrapper that runs a hook while a PATCH is in flight (before it reaches the
 * server), to reproduce a page turn racing a slow push. */
static rd_http_ops_t curl_ops;
static void (*during_patch)(void);
static int hooked_request(void *ctx, const rd_http_req_t *req, size_t max_body, rd_http_resp_t *resp)
{
    if (during_patch && strcmp(req->method, "PATCH") == 0) {
        void (*hook)(void) = during_patch;
        during_patch = NULL;
        hook();
    }
    return curl_ops.request(ctx, req, max_body, resp);
}

static rd_sync_t *hook_sync;
static rd_progress_t *hook_p;
static void turn_back_during_slow_push(void)
{
    rd_sync_local_change(hook_sync, hook_p, "1:30:0", "epubcfi(/6/8!/4/2/30)", 0.59, false);
    sleep_ms(1500); /* the push of page N is slow: it lands well after the turn back */
}

static void section(const char *name)
{
    printf("\n== %s\n", name);
}

int main(int argc, char **argv)
{
    const char *url = argc > 1 ? argv[1] : getenv("ABS_TEST_URL");
    const char *user = argc > 2 ? argv[2] : getenv("ABS_TEST_USER");
    const char *password = argc > 3 ? argv[3] : getenv("ABS_TEST_PASSWORD");
    if (!url || !user || !password) {
        fprintf(stderr, "usage: %s <url> <user> [password]  (or ABS_TEST_URL/USER/PASSWORD)\n", argv[0]);
        return 2;
    }
    char work[] = "/tmp/abs_live_XXXXXX";
    if (!mkdtemp(work)) return 2;
    char books[300];
    snprintf(books, sizeof(books), "%s/books", work);
    mkdir(books, 0755);

    rd_http_curl_init(&curl_ops, getenv("ABS_TEST_CA"));
    rd_http_ops_t http = curl_ops;
    http.request = hooked_request;
    rd_clock_t clock_a = {0};
    static abs_client_t a, b; /* ~3 KB each */
    abs_client_init(&a, url, &http);
    a.on_tokens = on_tokens;
    a.on_date = on_date;
    a.now_ms = now_ms;
    a.cb_arg = &clock_a;

    section("server and sign-in");
    char version[32] = "";
    if (!EXPECT(abs_status(&a, version, sizeof(version)) == ABS_OK, "GET /status is Audiobookshelf %s", version)) {
        printf("%s\n", a.last_error);
        return 1;
    }
    char uid[ABS_ID_LEN], deflib[ABS_ID_LEN];
    EXPECT(abs_login(&a, user, "wrong-password", NULL, 0, NULL, 0) == ABS_ERR_BAD_LOGIN, "wrong password is BAD_LOGIN");
    abs_err_t e = abs_login(&a, user, password, uid, sizeof(uid), deflib, sizeof(deflib));
    if (!EXPECT(e == ABS_OK, "login as %s (user id %s)", user, uid)) {
        printf("  %s: %s\n", abs_err_str(e), a.last_error);
        return 1;
    }
    EXPECT(a.tokens.refresh[0] != '\0', "login returned a refresh token (x-return-tokens)");
    EXPECT(token_updates == 1, "tokens handed to the token store");

    section("libraries and items");
    abs_library_t libs[16];
    int nlib = abs_libraries(&a, libs, 16);
    EXPECT(nlib > 0, "%d libraries", nlib);
    const abs_library_t *lib = NULL;
    for (int i = 0; i < nlib && !lib; i++) {
        if (libs[i].is_book) lib = &libs[i];
    }
    if (!EXPECT(lib != NULL, "a book library: %s", lib ? lib->name : "-")) return 1;
    static abs_item_t items[50];
    int total = 0;
    int n = abs_library_items(&a, lib->id, 0, 50, ABS_SORT_TITLE, false, items, 50, &total);
    EXPECT(n > 0 && total >= n, "ebooks filter: %d items on page 0, %d in total", n, total);
    const abs_item_t *item = NULL;
    for (int i = 0; i < n && !item; i++) {
        if (strcmp(items[i].ebook_format, "epub") == 0) item = &items[i];
    }
    if (!EXPECT(item != NULL, "an EPUB: \"%s\" by %s (%lld bytes)", item ? item->title : "-",
                item ? item->author : "-", item ? (long long)item->ebook_size : 0LL)) {
        return 1;
    }
    abs_item_t full;
    memset(&full, 0, sizeof(full));
    e = abs_item(&a, item->id, &full);
    EXPECT(e == ABS_OK && strcmp(full.ebook_format, "epub") == 0 && full.ebook_size > 0,
           "expanded item: ebookFile epub, %lld bytes", (long long)full.ebook_size);
    char word[64];
    snprintf(word, sizeof(word), "%.63s", item->title);
    word[strcspn(word, " ")] = '\0';
    abs_item_t found[10];
    int nf = abs_search(&a, lib->id, word, 10, found, 10);
    bool in_search = false;
    for (int i = 0; i < nf; i++) in_search |= strcmp(found[i].id, item->id) == 0;
    EXPECT(in_search, "search \"%s\" finds it", word);

    section("download");
    char bookdir[400], epub[450];
    snprintf(bookdir, sizeof(bookdir), "%s/%s", books, item->id);
    mkdir(bookdir, 0755);
    snprintf(epub, sizeof(epub), "%s/book.epub", bookdir);
    int64_t got = 0;
    e = abs_download_ebook(&a, item->id, epub, on_dl, &got);
    struct stat st;
    bool have = e == ABS_OK && stat(epub, &st) == 0;
    EXPECT(have && st.st_size == full.ebook_size && got == full.ebook_size, "GET /api/items/:id/ebook -> %lld bytes",
           have ? (long long)st.st_size : -1LL);
    char head[64] = {0};
    FILE *f = fopen(epub, "rb");
    if (f) {
        if (fread(head, 1, sizeof(head) - 1, f) == 0) head[0] = '\0';
        fclose(f);
    }
    EXPECT(memcmp(head, "PK\3\4", 4) == 0 && memcmp(head + 30, "mimetypeapplication/epub+zip", 28) == 0,
           "it is an EPUB (zip, mimetype first)");
    char part[470];
    snprintf(part, sizeof(part), "%s.part", epub);
    EXPECT(access(part, F_OK) != 0, "no .part left");
    char missing[470];
    snprintf(missing, sizeof(missing), "%s/nope.epub", bookdir);
    EXPECT(abs_download_ebook(&a, "00000000-0000-0000-0000-000000000000", missing, NULL, NULL) == ABS_ERR_NOT_FOUND &&
               access(missing, F_OK) != 0,
           "unknown item: NOT_FOUND, no file");

    section("cover art");
    char cjpg[480], csleep[480], cdetail[480], cthumb[480], tjpg[480];
    snprintf(cjpg, sizeof(cjpg), "%s/cover.jpg", bookdir);
    snprintf(csleep, sizeof(csleep), "%s/sleep.rdc", bookdir);
    snprintf(cdetail, sizeof(cdetail), "%s/cover-d.rdc", bookdir);
    snprintf(cthumb, sizeof(cthumb), "%s/cover-t.rdc", bookdir);
    snprintf(tjpg, sizeof(tjpg), "%s/thumb.jpg", bookdir);
    e = abs_download_cover(&a, item->id, 540, cjpg);
    EXPECT(e == ABS_OK, "GET /api/items/:id/cover?width=540&format=jpeg (%s)", abs_err_str(e));
    size_t clen = 0;
    uint8_t *cbuf = NULL;
    f = fopen(cjpg, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        clen = (size_t)ftell(f);
        fseek(f, 0, SEEK_SET);
        cbuf = malloc(clen ? clen : 1);
        if (!cbuf || fread(cbuf, 1, clen, f) != clen) clen = 0;
        fclose(f);
    }
    rd_jpeg_info_t ci;
    const int pe = cbuf ? rd_jpeg_probe(cbuf, clen, &ci) : RD_JPEG_E_FORMAT;
    EXPECT(pe == RD_JPEG_OK && !ci.progressive && ci.width == 540,
           "a baseline JPEG, %dx%d, %d components, sampling %02x %02x %02x (%zu bytes)", ci.width, ci.height,
           ci.ncomp, ci.sampling[0], ci.sampling[1], ci.sampling[2], clen);
    printf("        the device decodes it with the %s decoder\n",
           rd_jpeg_rom_compatible(&ci) ? "ROM (TJpgDec)" : "built-in");
    if (cbuf && pe == RD_JPEG_OK) {
        rd_grey_t mine, ref;
        const int e1 = rd_jpeg_decode_builtin(cbuf, clen, 540, 960, &mine);
        const int e2 = rd_jpeg_decode_grey(cbuf, clen, 540, 960, &ref);
        double d = 999;
        if (!e1 && !e2 && mine.w == ref.w && mine.h == ref.h) {
            d = 0;
            for (int i = 0; i < mine.w * mine.h; i++) d += abs((int)mine.px[i] - (int)ref.px[i]);
            d /= (double)mine.w * mine.h;
        }
        EXPECT(d < 0.5, "built-in decoder matches libjpeg on the server's JPEG (mean difference %.3f)", d);
        rd_grey_free(&mine);
        rd_grey_free(&ref);
    }
    free(cbuf);
    const rd_cover_target_t ct[2] = {{cdetail, 200, 300}, {csleep, 540, 960}};
    const int me = rd_cover_make_file(cjpg, ct, 2);
    rd_cover_img_t cimg = {0};
    int le = rd_cover_load(csleep, &cimg);
    EXPECT(me == RD_COVER_OK && le == RD_COVER_OK && cimg.w <= 540 && cimg.h <= 960 && (cimg.w == 540 || cimg.h == 960),
           "Asleep image fitted to the screen: %dx%d (%s)", cimg.w, cimg.h, rd_cover_err_str(me));
    rd_cover_free(&cimg);
    le = rd_cover_load(cdetail, &cimg);
    EXPECT(le == RD_COVER_OK && (cimg.w == 200 || cimg.h == 300),
           "book screen image: %dx%d", cimg.w, cimg.h);
    rd_cover_free(&cimg);
    e = abs_download_cover(&a, item->id, 96, tjpg);
    const rd_cover_target_t tt = {cthumb, 48, 72};
    const int te = e == ABS_OK ? rd_cover_make_file(tjpg, &tt, 1) : -100;
    le = rd_cover_load(cthumb, &cimg);
    EXPECT(te == RD_COVER_OK && le == RD_COVER_OK && (cimg.w == 48 || cimg.h == 72),
           "96 px JPEG -> thumbnail %dx%d", cimg.w, cimg.h);
    rd_cover_free(&cimg);
    char nocover[480];
    snprintf(nocover, sizeof(nocover), "%s/none.jpg", bookdir);
    EXPECT(abs_download_cover(&a, "00000000-0000-0000-0000-000000000000", 96, nocover) == ABS_ERR_NOT_FOUND &&
               access(nocover, F_OK) != 0,
           "unknown item: cover NOT_FOUND, no file");
    remove(cjpg);
    remove(tjpg);
    remove(csleep);
    remove(cdetail);
    remove(cthumb);

    section("push and read back (device A = T5 code)");
    rd_sync_t sa = {.client = &a, .clock = &clock_a, .now_ms = now_ms, .books_dir = books};
    abs_progress_t r;
    if (abs_get_progress(&a, item->id, &r) == ABS_OK && r.id[0]) abs_delete_progress(&a, r.id); /* clean start */
    rd_progress_t p;
    rd_push_log_t log = {0};
    rd_sync_load(&sa, item->id, &p);
    const char *cfi1 = "epubcfi(/6/4!/4/2/10)";
    rd_sync_local_change(&sa, &p, "0:5:0", cfi1, 0.1234, false);
    e = rd_sync_push(&sa, &p, &log);
    EXPECT(e == ABS_OK && !p.dirty, "PATCH /api/me/progress (CFI + ebookProgress)");
    EXPECT(clock_a.known, "server clock offset from Date headers: %lld ms", (long long)clock_a.offset_ms);
    e = abs_get_progress(&a, item->id, &r);
    EXPECT(e == ABS_OK && strcmp(r.ebook_location, cfi1) == 0 && r.has_ebook_progress &&
               r.ebook_progress > 0.12339 && r.ebook_progress < 0.12341,
           "GET /api/me/progress reads it back: %s %.4f", r.ebook_location, r.ebook_progress);
    EXPECT(r.last_update > p.remote_updated_at && r.last_update - p.remote_updated_at < 5000,
           "server lastUpdate is just after what we stored (%lld ms)", (long long)(r.last_update - p.remote_updated_at));
    bool changed = true;
    e = rd_sync_pull(&sa, &p, &log, &changed);
    EXPECT(e == ABS_OK && !changed && p.remote_updated_at == r.last_update && strcmp(p.locator, "0:5:0") == 0,
           "pull of our own echo: acknowledged, exact locator kept");
    rd_progress_t onfile;
    rd_sync_load(&sa, item->id, &onfile);
    EXPECT(onfile.exists && !onfile.dirty && strcmp(onfile.ebook_location, cfi1) == 0, "progress.json saved");

    section("another device reads on (device B)");
    abs_client_init(&b, url, &http);
    e = abs_login(&b, user, password, NULL, 0, NULL, 0);
    EXPECT(e == ABS_OK, "device B signs in (second session)");
    sleep_ms(1100);
    const char *cfi2 = "epubcfi(/6/8!/4/2/4)";
    abs_progress_update_t ub = {.ebook_location = cfi2, .ebook_progress = 0.55};
    EXPECT(abs_update_progress(&b, item->id, &ub) == ABS_OK, "B saves %s 0.55", cfi2);
    e = rd_sync_pull(&sa, &p, &log, &changed);
    EXPECT(e == ABS_OK && changed && strcmp(p.ebook_location, cfi2) == 0 && p.locator[0] == '\0' &&
               p.progress > 0.549 && p.progress < 0.551 && !p.dirty,
           "A's pull takes B's newer position (TakeRemote, locator to re-resolve)");

    section("stale echo");
    const char *page_n = "epubcfi(/6/8!/4/2/40)", *page_back = "epubcfi(/6/8!/4/2/30)";
    rd_sync_local_change(&sa, &p, "1:40:0", page_n, 0.60, false);
    hook_sync = &sa;
    hook_p = &p;
    during_patch = turn_back_during_slow_push;
    e = rd_sync_push(&sa, &p, &log);
    EXPECT(e == ABS_OK && p.dirty && strcmp(p.ebook_location, page_back) == 0,
           "page N pushed while the reader turned back: the turn back stays dirty");
    e = abs_get_progress(&a, item->id, &r);
    rd_merge_t d = rd_merge_decide(&p, &r, &log, rd_clock_to_server(&clock_a, now_ms()));
    EXPECT(e == ABS_OK && strcmp(r.ebook_location, page_n) == 0 && r.last_update > p.local_updated_at &&
               d == RD_MERGE_STALE_ECHO,
           "server holds page N stamped %lld ms after our turn back; decide() says StaleEcho",
           (long long)(r.last_update - p.local_updated_at));
    rd_merge_t without = rd_merge_decide(&p, &r, NULL, rd_clock_to_server(&clock_a, now_ms()));
    EXPECT(without == RD_MERGE_TAKE_REMOTE, "(without the push log it would be taken for another device)");
    e = rd_sync_pull(&sa, &p, &log, &changed);
    EXPECT(e == ABS_OK && !changed && p.dirty && strcmp(p.ebook_location, page_back) == 0 &&
               p.local_updated_at > r.last_update,
           "pull keeps the page we're on and re-marks it dirty");
    EXPECT(rd_sync_push(&sa, &p, &log) == ABS_OK && !p.dirty, "push again");
    e = abs_get_progress(&b, item->id, &r);
    EXPECT(e == ABS_OK && strcmp(r.ebook_location, page_back) == 0, "the server (as B sees it) ends on our page");

    section("sync all (/api/me)");
    sleep_ms(1100);
    const char *cfi3 = "epubcfi(/6/10!/4/2/2)";
    abs_progress_update_t ub3 = {.ebook_location = cfi3, .ebook_progress = 0.7};
    EXPECT(abs_update_progress(&b, item->id, &ub3) == ABS_OK, "B saves %s 0.7", cfi3);
    sa.open_book = &p;
    sa.open_log = &log;
    e = rd_sync_all(&sa);
    EXPECT(e == ABS_OK && sa.open_changed && strcmp(p.ebook_location, cfi3) == 0,
           "rd_sync_all merges B's position into the open book");
    rd_sync_load(&sa, item->id, &onfile);
    EXPECT(strcmp(onfile.ebook_location, cfi3) == 0, "and saves it");
    e = abs_get_progress(&b, item->id, &r);
    EXPECT(e == ABS_OK && abs_delete_progress(&b, r.id) == ABS_OK, "B discards the progress (web app \"Discard\")");
    sleep_ms(2500); /* past resetMissing's grace period */
    e = rd_sync_all(&sa);
    EXPECT(e == ABS_OK && sa.open_changed && p.progress == 0.0 && p.ebook_location[0] == '\0',
           "rd_sync_all resets a book missing from /api/me");

    section("mark unread (DELETE)");
    rd_sync_local_change(&sa, &p, "0:9:0", cfi1, 0.2, false);
    EXPECT(rd_sync_push(&sa, &p, &log) == ABS_OK, "A reads again and pushes");
    sleep_ms(200);
    rd_sync_mark_unread(&sa, &p);
    e = rd_sync_push(&sa, &p, &log);
    EXPECT(e == ABS_OK && !p.dirty && !p.discard_pending, "mark unread: pushed as a DELETE (%s)", abs_err_str(e));
    EXPECT(abs_get_progress(&b, item->id, &r) == ABS_ERR_NOT_FOUND, "the server record is gone");

    section("token refresh");
    char old_refresh[ABS_TOKEN_LEN];
    strcpy(old_refresh, a.tokens.refresh);
    int updates = token_updates;
    strcpy(a.tokens.access, "corrupted.access.token");
    nlib = abs_libraries(&a, libs, 16);
    EXPECT(nlib > 0, "401 with a bad access token -> refresh -> retry succeeds");
    EXPECT(token_updates == updates + 1 && strcmp(a.tokens.refresh, old_refresh) != 0,
           "refresh token rotated and handed to the token store");
    strcpy(old_refresh, a.tokens.refresh);
    EXPECT(abs_refresh(&a) == ABS_OK && strcmp(a.tokens.refresh, old_refresh) != 0, "explicit POST /auth/refresh");
    EXPECT(abs_libraries(&a, libs, 16) > 0, "new access token works");
    strcpy(b.tokens.access, "corrupted");
    strcpy(b.tokens.refresh, "not-a-refresh-token");
    EXPECT(abs_libraries(&b, libs, 16) == ABS_ERR_UNAUTHORIZED, "rejected refresh token: UNAUTHORIZED (sign in again)");

    remove(epub);
    char pj[480];
    snprintf(pj, sizeof(pj), "%s/progress.json", bookdir);
    remove(pj);
    rmdir(bookdir);
    rmdir(books);
    rmdir(work);
    printf("\n%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
