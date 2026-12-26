/* The library screens (main/ui/ui_library.c) and the book screen (main/ui/ui_detail.c) on the
 * host: the Reading list, On this reader, Search and a book's page, drawn into the host
 * framebuffer with the real fonts, against a books folder in the work directory with real
 * meta.json and progress.json files. The other screens, the network and the settings are
 * stand-ins below that record what happened: each draw's taps (ui_hit), the pager, and which
 * book a tap opened. */
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_cover.h"
#include "rd_log.h"
#include "rd_sd.h"
#include "rd_sync.h"
#include "ui_cover.h"
#include "ui_screens.h"
#include "ui_widgets.h"

/* ui_library.c's tap ids (its enum: A_TAB = 1, A_SORT, A_ROW, ...). */
enum { A_TAB = 1, A_SORT, A_ROW, A_PREV, A_NEXT, A_STATUS, A_REFRESH, A_SEARCH, A_SEARCH_AGAIN,
       A_SEARCH_RETRY, A_CONTINUE, A_VIEW };

const char *rd_test_books_dir;
static void rm_rf(const char *path);
static char g_books[512];
static uint8_t g_fb[HOST_FB_W * HOST_FB_H];

/* ---- what a draw left: taps, pager, header ---- */

typedef struct {
    EpdRect r;
    int id, arg;
} hit_t;

static hit_t g_hits[128];
static int g_nhits;
static int g_page = -1, g_pages = -1;
static char g_sub[200];

void ui_hit(EpdRect r, int id, int arg, bool feedback)
{
    (void)feedback;
    if (g_nhits < (int)(sizeof(g_hits) / sizeof(g_hits[0]))) {
        g_hits[g_nhits++] = (hit_t){r, id, arg};
    }
}

void ui_header(const char *title, const char *sub)
{
    (void)title;
    snprintf(g_sub, sizeof(g_sub), "%s", sub ? sub : "");
}

void ui_button(EpdRect r, const char *label, int id, int arg, bool inverted)
{
    (void)label;
    (void)inverted;
    ui_hit(r, id, arg, true);
}

void ui_pager(int page, int pages, int id_prev, int id_next)
{
    (void)id_prev;
    (void)id_next;
    g_page = page;
    g_pages = pages;
}

void ui_progress_bar(EpdRect r, long done, long total)
{
    (void)r;
    (void)done;
    (void)total;
}

/* Every string the screens draw (gfx's text calls, wrapped by the linker: -Wl,--wrap), for
 * checks of what a screen says. */
static char g_text[64][200];
static int g_ntext;

static void note_text(const char *s)
{
    if (s && g_ntext < 64) {
        snprintf(g_text[g_ntext++], sizeof(g_text[0]), "%s", s);
    }
}

static bool drew(const char *s)
{
    for (int i = 0; i < g_ntext; i++) {
        if (strcmp(g_text[i], s) == 0) {
            return true;
        }
    }
    return false;
}

int __real_gfx_text(const EpdFont *f, int x, int y, const char *s, uint8_t color);
int __real_gfx_text_fit(const EpdFont *f, int x, int y, int max_w, const char *s, uint8_t color);
int __real_gfx_wrap(const EpdFont *f, int x, int y, int w, const char *s, uint8_t color, int skip_lines,
                    int max_lines);

int __wrap_gfx_text(const EpdFont *f, int x, int y, const char *s, uint8_t color)
{
    note_text(s);
    return __real_gfx_text(f, x, y, s, color);
}

int __wrap_gfx_text_fit(const EpdFont *f, int x, int y, int max_w, const char *s, uint8_t color)
{
    note_text(s);
    return __real_gfx_text_fit(f, x, y, max_w, s, color);
}

int __wrap_gfx_wrap(const EpdFont *f, int x, int y, int w, const char *s, uint8_t color, int skip_lines,
                    int max_lines)
{
    note_text(s);
    return __real_gfx_wrap(f, x, y, w, s, color, skip_lines, max_lines);
}

/* ---- the screen stack (ui_main.c's, reduced) ---- */

static const ui_screen_t *g_stack[8];
static int g_depth;
static int g_invalidated;

const ui_screen_t *ui_top(void)
{
    return g_depth ? g_stack[g_depth - 1] : NULL;
}

static char g_asked_downloading[ABS_ID_LEN]; /* ui_detail_open asks this just before its push */
static char g_opened[160]; /* "reader <id>", "detail <id>", "status" */

void ui_push(const ui_screen_t *s)
{
    if (strcmp(s->name, "detail") == 0) {
        snprintf(g_opened, sizeof(g_opened), "detail %s", g_asked_downloading);
    }
    g_stack[g_depth++] = s;
    if (s->enter) {
        s->enter();
    }
}

void ui_pop(void)
{
    if (g_depth <= 1) {
        return;
    }
    const ui_screen_t *old = g_stack[--g_depth];
    if (old->leave) {
        old->leave();
    }
    if (ui_top()->enter) {
        ui_top()->enter();
    }
}

void ui_reset(const ui_screen_t *s)
{
    while (g_depth > 0) {
        const ui_screen_t *old = g_stack[--g_depth];
        if (old->leave) {
            old->leave();
        }
    }
    ui_push(s);
}

void ui_invalidate(void)
{
    g_invalidated++;
}

void ui_invalidate_area(EpdRect r)
{
    (void)r;
    g_invalidated++;
}

void ui_toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("toast: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

/* ---- the screens the library opens ---- */

static ui_text_cb_t g_text_cb;
static ui_dialog_cb_t g_dialog_cb;
static char g_dialog[80];

void ui_reader_open(const char *item_id)
{
    snprintf(g_opened, sizeof(g_opened), "reader %s", item_id);
}

void ui_status_open(void)
{
    snprintf(g_opened, sizeof(g_opened), "status");
}

bool ui_reader_is_open(void)
{
    return false;
}

void ui_text_input(const char *title, const char *prompt, const char *initial, bool secret, int maxlen,
                   bool allow_empty, ui_text_cb_t cb, void *ctx)
{
    (void)title;
    (void)prompt;
    (void)initial;
    (void)secret;
    (void)maxlen;
    (void)allow_empty;
    (void)ctx;
    g_text_cb = cb;
}

void ui_dialog(const char *title, const char *text, const char *first, const char *second, ui_dialog_cb_t cb,
               void *ctx)
{
    (void)text;
    (void)first;
    (void)second;
    (void)ctx;
    snprintf(g_dialog, sizeof(g_dialog), "%s", title);
    g_dialog_cb = cb;
}

void ui_fmt_size(long long bytes, char *out, size_t len)
{
    snprintf(out, len, "%lld KB", bytes / 1024);
}

/* ---- covers: ui_cover.c's own, from a covers folder in the work directory ---- */

static char g_covers[512];
static int g_image_w[16]; /* widths of the covers drawn, in order */
static int g_nimages;

void rd_app_cover_path(const char *item_id, rd_cover_kind_t kind, char *out, size_t len)
{
    switch (kind) {
    case RD_COVER_THUMB: snprintf(out, len, "%s/%s-t.rdc", g_covers, item_id); break;
    case RD_COVER_DETAIL: snprintf(out, len, "%s/%s-d.rdc", g_covers, item_id); break;
    default: rd_app_book_path(item_id, "sleep.rdc", out, len); break;
    }
}

void __real_gfx_image4(int x, int y, int w, int h, const uint8_t *px);

void __wrap_gfx_image4(int x, int y, int w, int h, const uint8_t *px)
{
    if (g_nimages < 16) {
        g_image_w[g_nimages++] = w;
    }
    __real_gfx_image4(x, y, w, h, px);
}

/* A grey cover of w x h, as the network task leaves it on the card. */
static void add_cover(const char *id, rd_cover_kind_t kind, int w, int h)
{
    rd_cover_img_t img = {.w = w, .h = h, .px = calloc((size_t)(rd_cover_stride(w) * h), 1)};
    memset(img.px, 0x77, (size_t)(rd_cover_stride(w) * h));
    char path[1024];
    rd_app_cover_path(id, kind, path, sizeof(path));
    CHECK_EQ_INT(rd_cover_save(path, &img), 0);
    free(img.px);
}

/* ---- the app, the network, settings, the card ---- */

static rd_app_state_t g_app;
static int g_jobs[64];
static int g_njobs;

rd_app_state_t *rd_app(void)
{
    return &g_app;
}

void rd_app_book_path(const char *item_id, const char *leaf, char *out, size_t len)
{
    snprintf(out, len, "%s/%s%s%s", RD_SD_BOOKS_DIR, item_id, leaf && *leaf ? "/" : "", leaf ? leaf : "");
}

/* The open book's record (rd_app.c's, reduced): loaded from progress.json, saved on close. */
static rd_progress_t g_book;
static bool g_book_open;

static void book_file(const char *id, char *out, size_t len)
{
    rd_app_book_path(id, "progress.json", out, len);
}

void rd_app_book_open(const char *item_id, rd_progress_t *loaded)
{
    char path[1024];
    book_file(item_id, path, sizeof(path));
    if (rd_progress_load(path, &g_book) != 0 || !g_book.exists) {
        memset(&g_book, 0, sizeof(g_book));
    }
    snprintf(g_book.item_id, sizeof(g_book.item_id), "%s", item_id);
    g_book_open = true;
    if (loaded) {
        *loaded = g_book;
    }
}

void rd_app_book_local_change(const char *locator, const char *cfi, double progress, bool finished)
{
    snprintf(g_book.locator, sizeof(g_book.locator), "%s", locator);
    snprintf(g_book.ebook_location, sizeof(g_book.ebook_location), "%s", cfi);
    g_book.progress = progress;
    g_book.is_finished = finished;
    g_book.dirty = true;
    g_book.exists = true;
    g_book.local_updated_at = rd_app_now_ms();
}

void rd_app_book_replace(const rd_progress_t *p, bool dirty_save)
{
    (void)dirty_save;
    g_book = *p;
    g_book.exists = true;
}

void rd_app_book_close(void)
{
    if (g_book_open) {
        char path[1024];
        book_file(g_book.item_id, path, sizeof(path));
        rd_progress_save(path, &g_book);
    }
    g_book_open = false;
}

bool rd_app_book_snapshot(const char *item_id, rd_progress_t *out, uint32_t *gen)
{
    (void)gen;
    if (!g_book_open || strcmp(g_book.item_id, item_id) != 0) {
        return false;
    }
    *out = g_book;
    return true;
}

static int64_t g_now_ms = 1700000000000LL;

int64_t rd_app_now_ms(void)
{
    return g_now_ms;
}

void rd_app_clock_get(rd_clock_t *out)
{
    memset(out, 0, sizeof(*out));
}

void rd_app_files_lock(void)
{
}

void rd_app_files_unlock(void)
{
}

bool rd_net_submit(const rd_job_t *j)
{
    if (g_njobs < (int)(sizeof(g_jobs) / sizeof(g_jobs[0]))) {
        g_jobs[g_njobs++] = j->kind;
    }
    free(j->ids); /* RD_JOB_COVERS hands its list over */
    return true;
}

bool rd_net_busy(void)
{
    return false;
}

bool rd_net_busy_but_dict(void)
{
    return false;
}

bool rd_net_downloading(const char *item_id)
{
    snprintf(g_asked_downloading, sizeof(g_asked_downloading), "%s", item_id);
    return false;
}

void rd_net_cancel_item(const char *item_id)
{
    (void)item_id;
}

bool rd_net_no_cover(const char *item_id)
{
    (void)item_id;
    return true; /* asks for no covers */
}

void rd_net_covers_abandon(void)
{
}

bool rd_log_take_restart_note(void)
{
    return false;
}

int64_t esp_timer_get_time(void)
{
    return 1000000;
}

rd_sd_state_t rd_sd_state(void)
{
    return RD_SD_OK;
}

rd_sd_state_t rd_sd_check(void)
{
    return RD_SD_OK;
}

const char *rd_sd_state_text(rd_sd_state_t st)
{
    (void)st;
    return "No card";
}

bool rd_fs_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

int rd_fs_rmtree(const char *path)
{
    rm_rf(path);
    return rd_fs_exists(path) ? -1 : 0;
}

char *rd_fs_read_all(const char *path, size_t max_len, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    char *buf = malloc(max_len + 1);
    const size_t n = buf ? fread(buf, 1, max_len + 1, f) : 0;
    fclose(f);
    if (!buf || n > max_len) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (len_out) {
        *len_out = n;
    }
    return buf;
}

/* NVS: a few keys. */
static struct {
    char key[16];
    char str[80];
    int num;
} g_nvs[16];

static int nvs_slot(const char *key, bool make)
{
    for (int i = 0; i < 16; i++) {
        if (strcmp(g_nvs[i].key, key) == 0) {
            return i;
        }
    }
    for (int i = 0; make && i < 16; i++) {
        if (!g_nvs[i].key[0]) {
            snprintf(g_nvs[i].key, sizeof(g_nvs[i].key), "%s", key);
            return i;
        }
    }
    return -1;
}

void rd_settings_get_str(const char *key, char *out, size_t len)
{
    const int i = nvs_slot(key, false);
    snprintf(out, len, "%s", i >= 0 ? g_nvs[i].str : "");
}

void rd_settings_set_str(const char *key, const char *value)
{
    const int i = nvs_slot(key, true);
    snprintf(g_nvs[i].str, sizeof(g_nvs[i].str), "%s", value);
}

int rd_settings_get_int(const char *key, int def)
{
    const int i = nvs_slot(key, false);
    return i >= 0 ? g_nvs[i].num : def;
}

void rd_settings_set_int(const char *key, int value)
{
    g_nvs[nvs_slot(key, true)].num = value;
}

/* ---- the books on the "card" ---- */

static void rm_rf(const char *path)
{
    DIR *d = opendir(path);
    if (!d) {
        unlink(path);
        return;
    }
    struct dirent *e;
    char p[1024];
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
            snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
            rm_rf(p);
        }
    }
    closedir(d);
    rmdir(path);
}

/* A downloaded book: book.epub (empty: the library only looks for it), meta.json, and, when
 * read_at > 0, a progress.json at progress (finished: marked so). */
static void add_book(const char *id, const char *title, int64_t downloaded_at, double progress, int64_t read_at,
                     bool finished)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", g_books, id);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/book.epub", g_books, id);
    FILE *f = fopen(path, "wb");
    fclose(f);
    snprintf(path, sizeof(path), "%s/%s/meta.json", g_books, id);
    f = fopen(path, "wb");
    fprintf(f, "{\"id\":\"%s\",\"title\":\"%s\",\"author\":\"A. Writer\",\"format\":\"epub\",\"downloadedAt\":%lld}",
            id, title, (long long)downloaded_at);
    fclose(f);
    if (read_at > 0) {
        rd_progress_t p = {0};
        snprintf(p.item_id, sizeof(p.item_id), "%s", id);
        snprintf(p.locator, sizeof(p.locator), "1:0:0");
        p.progress = progress;
        p.is_finished = finished;
        p.local_updated_at = read_at;
        p.exists = true;
        snprintf(path, sizeof(path), "%s/%s/progress.json", g_books, id);
        CHECK_EQ_INT(rd_progress_save(path, &p), 0);
    }
}

static void remove_book(const char *id)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", g_books, id);
    rm_rf(path);
}

static void clear_card(void)
{
    rm_rf(g_books);
    mkdir(g_books, 0755);
    rm_rf(g_covers);
    mkdir(g_covers, 0755);
}

/* ---- driving the screen ---- */

/* As ui_main's draw_all: the top screen draws, and its taps are the ones that count. */
static void draw(void)
{
    g_nhits = 0;
    g_ntext = 0;
    g_nimages = 0;
    g_page = g_pages = -1;
    gfx_begin(g_fb);
    memset(g_fb, 255, sizeof(g_fb));
    ui_top()->draw();
}

static int count_hits(int id)
{
    int n = 0;
    for (int i = 0; i < g_nhits; i++) {
        n += g_hits[i].id == id;
    }
    return n;
}

/* A tap on the n-th region with this id, as ui_main hands it to the screen. */
static bool tap_stay(int id, int nth)
{
    for (int i = 0; i < g_nhits; i++) {
        if (g_hits[i].id == id && nth-- == 0) {
            g_opened[0] = '\0';
            ui_top()->on_hit(g_hits[i].id, g_hits[i].arg, false);
            return true;
        }
    }
    return false;
}

/* The same, coming straight back (Back) when it opened a book's page. */
static bool tap(int id, int nth)
{
    const ui_screen_t *was = ui_top();
    const bool ok = tap_stay(id, nth);
    if (ui_top() != was && strcmp(ui_top()->name, "detail") == 0) {
        ui_pop();
    }
    return ok;
}

static void swipe(gesture_kind_t k)
{
    ui_top()->on_gesture(k, 270, 480);
}

/* ---- tests ---- */

/* A page that empties (its last book deleted, finished or moved to the panel) is never drawn
 * blank: the list goes back to the last page that has books, with its rows and their taps. */
static void test_page_past_end(void)
{
    clear_card();
    char id[16], title[32];
    for (int i = 0; i < 9; i++) { /* a page of 8 rows, and one on the second page */
        snprintf(id, sizeof(id), "book%02d", i);
        snprintf(title, sizeof(title), "Title %02d", i);
        add_book(id, title, 1000 + i, 0, 0, false);
    }
    g_app.signed_in = false;
    ui_library_show(true); /* On this reader, as a list: no panel (nothing in progress) */
    draw();
    const int rows = count_hits(A_ROW);
    CHECK_EQ_INT(rows, 8);
    CHECK_EQ_INT(g_pages, 2);
    swipe(GESTURE_SWIPE_UP);
    draw();
    CHECK_EQ_INT(g_page, 1);
    CHECK_EQ_INT(count_hits(A_ROW), 1);
    /* Recent order: book00, downloaded first, is the one on the second page */
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail book00");
    remove_book("book00"); /* Remove on its page, then Back */
    ui_library_card_changed();
    draw();
    CHECK_EQ_INT(g_pages, 1);
    CHECK_EQ_INT(g_page, 0);
    CHECK_EQ_INT(count_hits(A_ROW), 8); /* the first page, drawn whole */
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail book08");
}


/* The answer to the library's Refresh: every book in started (last read first) is one that
 * isn't on the card. */
static void sync_answer(const rd_started_item_t *started, int n)
{
    rd_job_result_t r = {.kind = RD_JOB_SYNC_ALL, .err = ABS_OK, .tag = 0};
    /* the library's own Refresh carries its tag; the first show sent tag 1 */
    r.tag = 1;
    r.started = (rd_started_item_t *)started;
    r.nstarted = n;
    for (int i = g_depth - 1; i >= 0; i--) {
        if (g_stack[i]->on_job) {
            g_stack[i]->on_job(&r);
        }
    }
}

static rd_started_item_t elsewhere(const char *id, const char *title, double progress, int64_t read_at)
{
    rd_started_item_t e = {.progress = progress, .read_at = read_at};
    snprintf(e.item.id, sizeof(e.item.id), "%s", id);
    snprintf(e.item.title, sizeof(e.item.title), "%s", title);
    snprintf(e.item.ebook_format, sizeof(e.item.ebook_format), "epub");
    return e;
}

/* Reading: the panel holds the book read last, the rows the others in progress (here and
 * elsewhere), last read first, each once; finished and never-opened books aren't there; a tap
 * opens the book it shows. */
static void test_reading_list(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    add_book("here1", "Here One", 100, 0.25, 5000, false);
    add_book("here2", "Here Two", 100, 0.50, 7000, false);
    add_book("done", "Done Book", 100, 1.0, 9000, true);
    add_book("fresh", "Fresh Book", 100, 0, 0, false);
    g_app.signed_in = true;
    ui_library_show(false);
    const rd_started_item_t st[2] = {elsewhere("far1", "Far One", 0.3, 8000), elsewhere("far2", "Far Two", 0.6, 6000)};
    sync_answer(st, 2);
    draw();
    CHECK_EQ_STR(g_sub, "4 in progress");
    CHECK_EQ_INT(count_hits(A_CONTINUE), 1);
    CHECK(tap(A_CONTINUE, 0));
    CHECK_EQ_STR(g_opened, "reader here2"); /* read last of those on the card */
    CHECK_EQ_INT(count_hits(A_ROW), 3);
    const char *want[3] = {"detail far1", "detail far2", "reader here1"};
    for (int i = 0; i < 3; i++) {
        CHECK(tap(A_ROW, i));
        CHECK_EQ_STR(g_opened, want[i]);
    }
    /* far1 downloaded: on the card now, and listed once, as the panel (read last) */
    add_book("far1", "Far One", 200, 0.3, 8000, false);
    ui_library_card_changed();
    draw();
    CHECK_EQ_STR(g_sub, "4 in progress");
    CHECK(tap(A_CONTINUE, 0));
    CHECK_EQ_STR(g_opened, "reader far1");
    CHECK_EQ_INT(count_hits(A_ROW), 3);
    const char *now[3] = {"reader here2", "detail far2", "reader here1"};
    for (int i = 0; i < 3; i++) {
        CHECK(tap(A_ROW, i));
        CHECK_EQ_STR(g_opened, now[i]);
    }
}

/* Search: 25 matches over pages of 8; a tap on the last page opens that match. */
static void test_search_pages(void)
{
    clear_card();
    g_app.signed_in = true;
    ui_library_show(false);
    draw();
    CHECK(tap(A_SEARCH, 0));
    CHECK(g_text_cb != NULL);
    g_text_cb("  moon  ", NULL);
    CHECK(ui_top() != &ui_library_screen);
    abs_item_t *items = calloc(25, sizeof(abs_item_t));
    for (int i = 0; i < 25; i++) {
        snprintf(items[i].id, sizeof(items[i].id), "m%02d", i);
        snprintf(items[i].title, sizeof(items[i].title), "Moon %02d", i);
        snprintf(items[i].ebook_format, sizeof(items[i].ebook_format), "epub");
    }
    /* the search's tag: the screen's generation, which the test reads back from its answer */
    rd_job_result_t r = {.kind = RD_JOB_SEARCH, .err = ABS_OK, .items = items, .count = 25, .total = 25};
    for (uint32_t tag = 0; tag < 8; tag++) { /* only the current search's answer counts */
        r.tag = tag;
        ui_top()->on_job(&r);
    }
    draw();
    CHECK_EQ_INT(g_pages, 4);
    CHECK_EQ_INT(count_hits(A_ROW), 8);
    for (int i = 0; i < 5; i++) {
        swipe(GESTURE_SWIPE_UP);
    }
    draw();
    CHECK_EQ_INT(g_page, 3);
    CHECK_EQ_INT(count_hits(A_ROW), 1);
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail m24");
    free(items);
    ui_pop();
}

/* The book screen's tap ids (ui_detail.c's enum). */
enum { D_DOWNLOAD = 1, D_CANCEL, D_OPEN, D_DELETE, D_FINISHED, D_UNREAD };

static void send_job(const rd_job_result_t *r)
{
    for (int i = g_depth - 1; i >= 0; i--) {
        if (g_stack[i]->on_job) {
            g_stack[i]->on_job(r);
        }
    }
}

/* Remove, then Download again on the same page, and the download fails part way (the .part
 * kept for the next try, as rd_net leaves it): back on On this reader the book isn't listed
 * as downloaded, since book.epub isn't there. */
static void test_removed_then_download_failed(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    add_book("keep1", "Keep One", 300, 0, 0, false);
    add_book("gone", "Gone Book", 200, 0.4, 900, false);
    add_book("keep2", "Keep Two", 100, 0, 0, false);
    g_app.signed_in = true;
    ui_library_show(false);
    draw();
    CHECK(tap(A_TAB, 1));
    draw();
    CHECK_EQ_STR(g_sub, "3 downloaded");
    CHECK(tap_stay(A_ROW, 0)); /* Recent: gone (read at 900) first */
    CHECK_EQ_STR(g_opened, "detail gone");
    draw();
    CHECK(tap_stay(D_DELETE, 0));
    CHECK(g_dialog_cb != NULL);
    g_dialog_cb(0, NULL);
    draw();
    CHECK(tap_stay(D_DOWNLOAD, 0));
    /* the download made the folder again and got part of the file before Wi-Fi dropped */
    char path[1024];
    snprintf(path, sizeof(path), "%s/gone", g_books);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/gone/book.epub.part", g_books);
    FILE *f = fopen(path, "wb");
    fputs("PK", f);
    fclose(f);
    rd_job_result_t r = {.kind = RD_JOB_DOWNLOAD, .err = ABS_ERR_NETWORK};
    snprintf(r.id, sizeof(r.id), "gone");
    send_job(&r);
    ui_pop(); /* Back */
    CHECK(ui_top() == &ui_library_screen);
    draw();
    CHECK_EQ_STR(g_sub, "2 downloaded");
    CHECK_EQ_INT(count_hits(A_ROW), 2);
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail keep1");
}

/* A book's page says how far it is read as every other place does (rounded down): on the last
 * page of a long book, 99%, never 100% before it is finished. */
static void test_detail_percent(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    add_book("long", "Long Book", 100, 0.997, 900, false);
    g_app.signed_in = false;
    ui_library_show(true);
    draw();
    CHECK(drew("Downloaded \xc2\xb7 99% read"));
    CHECK(tap_stay(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail long");
    draw();
    CHECK(drew("Read: 99%"));
    CHECK(!drew("Read: 100%"));
    ui_pop();
}

/* Titles and authors as long as the records hold, in two-byte letters: every list, the grid,
 * the panel and the search rows cut them on whole characters (no glyph missing). */
static void test_long_utf8_names(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    char title[ABS_TITLE_LEN], author[ABS_AUTHOR_LEN];
    size_t n = 0;
    while (n + 2 < sizeof(title)) {
        memcpy(title + n, "\xc3\xa9", 2); /* é */
        n += 2;
    }
    title[n] = '\0';
    n = 0;
    while (n + 2 < sizeof(author)) {
        memcpy(author + n, "\xc3\xb6", 2); /* ö */
        n += 2;
    }
    author[n] = '\0';
    char path[1024];
    for (int i = 0; i < 3; i++) {
        char id[16];
        snprintf(id, sizeof(id), "u%d", i);
        add_book(id, "x", 100 + i, 0.3, 500 + i, false);
        snprintf(path, sizeof(path), "%s/%s/meta.json", g_books, id);
        FILE *f = fopen(path, "wb");
        fprintf(f, "{\"title\":\"%s\",\"author\":\"%s\",\"format\":\"epub\",\"downloadedAt\":100}", title, author);
        fclose(f);
    }
    g_app.signed_in = false;
    host_glyph_missing = 0;
    host_fb_outside = 0;
    ui_library_show(true); /* On this reader, a list, with the panel */
    draw();
    CHECK_EQ_INT(count_hits(A_CONTINUE), 1);
    CHECK(tap(A_VIEW, 0)); /* the grid */
    draw();
    CHECK(tap(A_VIEW, 0));
    CHECK(tap(A_TAB, 0)); /* Reading */
    draw();
    CHECK_EQ_INT(count_hits(A_ROW), 2);
    CHECK_EQ_INT(host_glyph_missing, 0);
    CHECK_EQ_INT(host_fb_outside, 0);
}

/* Mark finished and Mark unread on a book's page: the book leaves Reading (panel and rows),
 * and the next book read last takes the panel. */
static void test_mark_leaves_reading(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    add_book("a", "Alpha", 100, 0.2, 3000, false);
    add_book("b", "Beta", 100, 0.4, 2000, false);
    add_book("c", "Gamma", 100, 0.6, 1000, false);
    g_app.signed_in = false;
    ui_library_show(true);
    CHECK(tap(A_TAB, 0)); /* Reading */
    draw();
    CHECK_EQ_STR(g_sub, "3 in progress");
    CHECK(tap_stay(A_CONTINUE, 0));
    CHECK_EQ_STR(g_opened, "reader a");
    CHECK(tap_stay(A_ROW, 0)); /* Beta: its page (the rows open the reader; go there by tab) */
    CHECK_EQ_STR(g_opened, "reader b");
    CHECK(tap(A_TAB, 1));
    draw();
    /* On this reader, Recent: Alpha, Beta, Gamma */
    CHECK(tap_stay(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail a");
    draw();
    CHECK(tap_stay(D_FINISHED, 0));
    draw();
    CHECK(drew("Finished"));
    ui_pop();
    draw();
    CHECK(tap(A_TAB, 0));
    draw();
    CHECK_EQ_STR(g_sub, "2 in progress");
    CHECK(tap_stay(A_CONTINUE, 0));
    CHECK_EQ_STR(g_opened, "reader b");
    CHECK(tap(A_TAB, 1));
    draw();
    CHECK(tap_stay(A_ROW, 1));
    draw();
    CHECK_EQ_STR(g_opened, "detail b");
    CHECK(tap_stay(D_UNREAD, 0) == false); /* not finished: Mark finished only */
    CHECK(tap_stay(D_FINISHED, 0));
    ui_pop();
    draw();
    CHECK(tap(A_TAB, 0));
    draw();
    CHECK_EQ_STR(g_sub, "1 in progress");
    CHECK(tap_stay(A_CONTINUE, 0));
    CHECK_EQ_STR(g_opened, "reader c");
    CHECK_EQ_INT(count_hits(A_ROW), 0);
}

/* The panel shows a book started elsewhere with its thumbnail (the card has no book-screen
 * cover for it yet). Its page fetches that cover; back on Reading the panel shows it at half
 * size, as it does for a downloaded book, not the thumbnail until the next rescan. */
static void test_panel_cover_after_page(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    g_app.signed_in = true;
    add_cover("far", RD_COVER_THUMB, RD_THUMB_W, RD_THUMB_H);
    ui_library_show(false);
    const rd_started_item_t st[1] = {elsewhere("far", "Far Book", 0.3, 8000)};
    sync_answer(st, 1);
    draw();
    CHECK_EQ_INT(count_hits(A_CONTINUE), 1);
    CHECK_EQ_INT(g_nimages, 1);
    CHECK_EQ_INT(g_image_w[0], RD_THUMB_W);
    CHECK(tap_stay(A_CONTINUE, 0));
    CHECK_EQ_STR(g_opened, "detail far");
    add_cover("far", RD_COVER_DETAIL, RD_DETAIL_COVER_W, RD_DETAIL_COVER_H); /* RD_JOB_COVER */
    rd_job_result_t r = {.kind = RD_JOB_COVER, .err = ABS_OK, .count = 1};
    snprintf(r.id, sizeof(r.id), "far");
    send_job(&r);
    draw();
    CHECK_EQ_INT(g_nimages, 1);
    CHECK_EQ_INT(g_image_w[0], RD_DETAIL_COVER_W);
    ui_pop(); /* Back */
    draw();
    CHECK_EQ_INT(g_nimages, 1);
    CHECK_EQ_INT(g_image_w[0], RD_MEDIUM_W);

    /* the same when Back comes before the cover does */
    add_cover("far2", RD_COVER_THUMB, RD_THUMB_W, RD_THUMB_H);
    const rd_started_item_t st2[1] = {elsewhere("far2", "Far Two", 0.3, 9000)};
    sync_answer(st2, 1);
    draw();
    CHECK_EQ_INT(g_image_w[0], RD_THUMB_W);
    CHECK(tap(A_CONTINUE, 0)); /* its page, and straight back */
    CHECK_EQ_STR(g_opened, "detail far2");
    draw();
    add_cover("far2", RD_COVER_DETAIL, RD_DETAIL_COVER_W, RD_DETAIL_COVER_H);
    snprintf(r.id, sizeof(r.id), "far2");
    g_invalidated = 0;
    send_job(&r);
    CHECK(g_invalidated > 0);
    draw();
    CHECK_EQ_INT(g_image_w[0], RD_MEDIUM_W);
}

/* The cover grid: the panel takes the first row of the first page, nine cells on each later
 * page, and each cell opens the book under it, in the sort order shown. */
static void test_grid_pages(void)
{
    clear_card();
    memset(g_nvs, 0, sizeof(g_nvs));
    char id[16], title[32];
    for (int i = 0; i < 16; i++) { /* the panel's book and 15 more: 6 + 9 + 1 cells */
        snprintf(id, sizeof(id), "g%02d", i);
        snprintf(title, sizeof(title), "Grid %02d", i);
        add_book(id, title, 100 + i, i == 0 ? 0.5 : 0, i == 0 ? 5000 : 0, false);
    }
    g_app.signed_in = false;
    ui_library_show(true);
    draw();
    CHECK(tap(A_SORT, 0)); /* By title */
    CHECK(tap(A_VIEW, 0)); /* the grid */
    draw();
    CHECK_EQ_INT(count_hits(A_CONTINUE), 1);
    CHECK_EQ_INT(count_hits(A_ROW), 6);
    CHECK_EQ_INT(g_pages, 3);
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail g00"); /* the panel's book is in the grid too */
    swipe(GESTURE_SWIPE_UP);
    draw();
    CHECK_EQ_INT(count_hits(A_ROW), 9);
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail g06");
    CHECK(tap(A_ROW, 8));
    CHECK_EQ_STR(g_opened, "detail g14");
    swipe(GESTURE_SWIPE_UP);
    draw();
    CHECK_EQ_INT(count_hits(A_ROW), 1);
    CHECK(tap(A_ROW, 0));
    CHECK_EQ_STR(g_opened, "detail g15");
    CHECK(tap(A_VIEW, 0)); /* back to the list for the other tests */
}

int main(int argc, char **argv)
{
    const char *work = argc > 1 ? argv[1] : "work";
    mkdir(work, 0755);
    snprintf(g_books, sizeof(g_books), "%s/books", work);
    rd_test_books_dir = g_books;
    snprintf(g_covers, sizeof(g_covers), "%s/covers", work);
    test_page_past_end();
    test_reading_list();
    test_search_pages();
    test_removed_then_download_failed();
    test_detail_percent();
    test_long_utf8_names();
    test_mark_leaves_reading();
    test_panel_cover_after_page();
    test_grid_pages();
    rm_rf(g_books);
    rm_rf(g_covers);
    if (check_failures) {
        fprintf(stderr, "%d check(s) failed\n", check_failures);
    } else {
        printf("ui_library: all checks passed\n");
    }
    return check_failures ? 1 : 0;
}
