/* The library screens (main/ui/ui_library.c) on the host: the Reading list, On this reader and
 * Search, drawn into the host framebuffer with the real fonts, against a books folder in the
 * work directory with real meta.json and progress.json files. The screens it opens, the
 * network and the settings are stand-ins below that record what happened: each draw's taps
 * (ui_hit), the pager, and which book a tap opened. */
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

/* ---- the screen stack (ui_main.c's, reduced) ---- */

static const ui_screen_t *g_stack[8];
static int g_depth;
static int g_invalidated;

const ui_screen_t *ui_top(void)
{
    return g_depth ? g_stack[g_depth - 1] : NULL;
}

void ui_push(const ui_screen_t *s)
{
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

static char g_opened[160]; /* "reader <id>", "detail <id>", "status" */
static ui_text_cb_t g_text_cb;

void ui_reader_open(const char *item_id)
{
    snprintf(g_opened, sizeof(g_opened), "reader %s", item_id);
}

void ui_detail_open(const abs_item_t *item)
{
    snprintf(g_opened, sizeof(g_opened), "detail %s", item->id);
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

/* ---- covers: none on this card ---- */

bool ui_cover_draw(const char *item_id, rd_cover_kind_t kind, EpdRect box)
{
    (void)item_id;
    (void)kind;
    (void)box;
    return false;
}

bool ui_cover_draw_medium(const char *item_id, EpdRect box)
{
    (void)item_id;
    (void)box;
    return false;
}

void ui_cover_forget_misses(void)
{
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

bool rd_app_book_snapshot(const char *item_id, rd_progress_t *out, uint32_t *gen)
{
    (void)item_id;
    (void)out;
    (void)gen;
    return false; /* no book open */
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
}

/* ---- driving the screen ---- */

/* As ui_main's draw_all: the top screen draws, and its taps are the ones that count. */
static void draw(void)
{
    g_nhits = 0;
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
static bool tap(int id, int nth)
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

int main(int argc, char **argv)
{
    const char *work = argc > 1 ? argv[1] : "work";
    mkdir(work, 0755);
    snprintf(g_books, sizeof(g_books), "%s/books", work);
    rd_test_books_dir = g_books;
    test_page_past_end();
    rm_rf(g_books);
    if (check_failures) {
        fprintf(stderr, "%d check(s) failed\n", check_failures);
    } else {
        printf("ui_library: all checks passed\n");
    }
    return check_failures ? 1 : 0;
}
