/* The reading screen (main/ui/ui_reader.c) on a real converted book: the file is compiled into
 * this test with the board, network, settings and other screens replaced by the stand-ins
 * below, so the turns, taps, footer and opening run as on the T5. The book engine (rd_book,
 * rd_layout, rd_reading, rd_pace) is the real one. */
#include <dirent.h>
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>

#include "rd_book.h"
#include "rd_layout.h"
#include "testutil.h"

/* Calls the test watches: every book opened is closed again, and the footer of each drawn page. */
static int s_books_open;
static char s_footer[240];
static int s_renders;

static rd_book_t *test_book_open(const char *cache_dir)
{
    rd_book_t *b = rd_book_open(cache_dir);
    if (b) {
        s_books_open++;
    }
    return b;
}

static void test_book_close(rd_book_t *b)
{
    if (b) {
        s_books_open--;
    }
    rd_book_close(b);
}

static int test_layout_render(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                              const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb,
                              const char *footer)
{
    snprintf(s_footer, sizeof(s_footer), "%s", footer ? footer : "");
    s_renders++;
    return rd_layout_render(b, pages, spine, page, s, g, fb, footer);
}

#define rd_book_open test_book_open
#define rd_book_close test_book_close
#define rd_layout_render test_layout_render
#include "../../main/ui/ui_reader.c"
#undef rd_book_open
#undef rd_book_close
#undef rd_layout_render

/* ---- stand-ins ---- */

static int64_t s_now_us = 1000000;
int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

static rd_app_state_t s_app;
rd_app_state_t *rd_app(void)
{
    return &s_app;
}

static rd_progress_t s_record; /* the open book's progress record */
static bool s_have_record;
void rd_app_book_open(const char *item_id, rd_progress_t *loaded)
{
    (void)item_id;
    (void)loaded;
}
void rd_app_book_close(void) {}
bool rd_app_book_dirty(void)
{
    return false;
}
void rd_app_book_local_change(const char *locator, const char *cfi, double progress, bool finished)
{
    snprintf(s_record.locator, sizeof(s_record.locator), "%s", locator);
    (void)cfi;
    s_record.progress = progress;
    s_record.is_finished = finished;
}
void rd_app_book_replace(const rd_progress_t *p, bool dirty_save)
{
    (void)dirty_save;
    s_record = *p;
}
void rd_app_book_save(bool force)
{
    (void)force;
}
bool rd_app_book_snapshot(const char *item_id, rd_progress_t *out, uint32_t *gen)
{
    (void)item_id;
    (void)gen;
    *out = s_record;
    return s_have_record;
}
void rd_app_files_lock(void) {}
void rd_app_files_unlock(void) {}
/* item ids are the test EPUBs' names: the book is in t_epubs, its cache where t_convert put it */
void rd_app_book_path(const char *item_id, const char *leaf, char *out, size_t len)
{
    if (strcmp(leaf, "cache") == 0) {
        snprintf(out, len, "%s/%s.cache", t_work, item_id);
    } else if (strcmp(leaf, "book.epub") == 0) {
        snprintf(out, len, "%s/%s", t_epubs, item_id);
    } else {
        snprintf(out, len, "%s/%s.%s", t_work, item_id, leaf);
    }
}

static uint8_t s_fb[HOST_FB_W * HOST_FB_H];
uint8_t *rd_epd_fb(void)
{
    return s_fb;
}

bool rd_fs_exists(const char *path)
{
    return access(path, F_OK) == 0;
}
char *rd_fs_read_all(const char *path, size_t max_len, size_t *len_out)
{
    (void)path;
    (void)max_len;
    (void)len_out;
    return NULL;
}

static int s_jobs;
bool rd_net_busy_but_dict(void)
{
    return false;
}
void rd_net_cancel_item(const char *item_id)
{
    (void)item_id;
}
bool rd_net_has_job(const char *item_id, rd_job_kind_t kind)
{
    (void)item_id;
    (void)kind;
    return false;
}
bool rd_net_submit(const rd_job_t *job)
{
    (void)job;
    s_jobs++;
    return true;
}
const char *abs_err_str(abs_err_t e)
{
    (void)e;
    return "error";
}

rd_sd_state_t rd_sd_state(void)
{
    return RD_SD_OK;
}
const char *rd_sd_state_text(rd_sd_state_t st)
{
    (void)st;
    return "";
}

int rd_settings_get_int(const char *key, int def)
{
    (void)key;
    return def;
}
void rd_settings_set_int(const char *key, int value)
{
    (void)key;
    (void)value;
}
void rd_settings_set_str(const char *key, const char *value)
{
    (void)key;
    (void)value;
}
void rd_settings_save_prefs(const rd_prefs_t *p)
{
    (void)p;
}

/* the screen stack */
static const ui_screen_t *s_stack[8];
static int s_depth;
static char s_dialog[320];
static char s_toast[160];
const ui_screen_t *ui_top(void)
{
    return s_depth ? s_stack[s_depth - 1] : NULL;
}
bool ui_in_stack(const ui_screen_t *s)
{
    for (int i = 0; i < s_depth; i++) {
        if (s_stack[i] == s) {
            return true;
        }
    }
    return false;
}
void ui_push(const ui_screen_t *s)
{
    if (s_depth < 8) {
        s_stack[s_depth++] = s;
    }
}
void ui_pop(void)
{
    if (s_depth > 1) {
        s_depth--;
    }
}
void ui_invalidate(void) {}
void ui_invalidate_clean(void) {}
void ui_invalidate_page(void) {}
void ui_invalidate_area(EpdRect area)
{
    (void)area;
}
void ui_toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_toast, sizeof(s_toast), fmt, ap);
    va_end(ap);
}
void ui_dialog(const char *title, const char *text, const char *first, const char *second, ui_dialog_cb_t cb,
               void *ctx)
{
    (void)title;
    (void)first;
    (void)second;
    (void)cb;
    (void)ctx;
    snprintf(s_dialog, sizeof(s_dialog), "%s", text);
}
void ui_header(const char *title, const char *sub)
{
    (void)title;
    (void)sub;
}
void ui_button(EpdRect r, const char *label, int id, int arg, bool inverted)
{
    (void)r;
    (void)label;
    (void)id;
    (void)arg;
    (void)inverted;
}
int ui_paragraph(const EpdFont *f, int y, const char *text, int max_lines)
{
    (void)f;
    (void)text;
    (void)max_lines;
    return y;
}
void ui_progress_bar(EpdRect r, long done, long total)
{
    (void)r;
    (void)done;
    (void)total;
}
int ui_battery_percent(bool *charging)
{
    *charging = false;
    return 80;
}
void ui_define_open(const rd_word_hit_t *hit)
{
    (void)hit;
}
static int s_menus;
void ui_reader_menu_open(void)
{
    s_menus++;
}
void ui_library_card_changed(void) {}
void ui_work(void) {}
void ui_library_show(bool offline)
{
    (void)offline;
}
const EpdFont FiraSans_12;
int gfx_text(const EpdFont *f, int x, int y, const char *s, uint8_t color)
{
    (void)f;
    (void)y;
    (void)s;
    (void)color;
    return x;
}
int gfx_wrap(const EpdFont *f, int x, int y, int w, const char *s, uint8_t color, int skip_lines, int max_lines)
{
    (void)f;
    (void)x;
    (void)y;
    (void)w;
    (void)s;
    (void)color;
    (void)skip_lines;
    (void)max_lines;
    return 1;
}

/* ---- the tests ---- */

static const ui_screen_t ui_library_screen_stub = {.name = "library"};

static void open_book(const char *name)
{
    s_depth = 0;
    s_stack[s_depth++] = &ui_library_screen_stub;
    ui_reader_open(name);
}

/* The page on screen drawn, as ui_main does after each event; its footer is in s_footer. */
static void draw(void)
{
    memset(s_fb, 0xFF, sizeof(s_fb));
    s_footer[0] = '\0';
    rd_draw();
}

/* The footer names the contents entry the page is in, also for a section inside a chapter
 * file (basic.epub's first chapter holds "Second Section" and "An anchor" after its own
 * heading), as the Continue reading panel and the Asleep screen do (rd_bookinfo_chapter). */
static void test_footer_chapter(void)
{
    char cache[300], err[200];
    CHECK_EQ_INT(t_convert("basic.epub", cache, sizeof(cache), err, sizeof(err)), 0);
    open_book("basic.epub");
    CHECK(R.ready);
    const rd_toc_entry_t *toc = NULL;
    const int n = rd_book_toc(R.book, &toc);
    CHECK(n >= 4);
    CHECK_EQ_STR(toc[0].title, "Chapter One");
    CHECK_EQ_INT(toc[1].spine_index, toc[0].spine_index); /* a section in the same file */
    CHECK(toc[1].block > toc[0].block);

    ui_reader_goto_toc(0);
    CHECK_EQ_INT(R.page, 0);
    rd_back_clear(&R.back); /* no "Back to" chip in the footer */
    draw();
    CHECK(strncmp(s_footer, "Chapter One\t", 12) == 0);
    if (strncmp(s_footer, "Chapter One\t", 12) != 0) {
        fprintf(stderr, "footer on Chapter One's first page: \"%s\"\n", s_footer);
    }

    CHECK_EQ_INT(ui_reader_toc_here(), 0); /* Chapters marks it, not the file's last section */

    /* the server's position at that page: the offer names that chapter too */
    rd_progress_t remote = {0};
    const rd_pos_t p0 = cur_pos();
    remote.progress = rd_book_progress_of(R.book, &p0);
    rd_book_cfi_of(R.book, &p0, remote.ebook_location, sizeof(remote.ebook_location));
    offer_jump(&remote);
    CHECK_CONTAINS(s_dialog, "Jump to Chapter One, ");

    ui_reader_close();
    CHECK_EQ_INT(s_books_open, 0);
}

/* Remove a cache's chapter files and page tables, keeping book.idx: every chapter then fails
 * to load (a damaged card). */
static void damage_chapters(const char *cache)
{
    DIR *d = opendir(cache);
    CHECK(d != NULL);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "ch", 2) == 0 || strncmp(e->d_name, "pages-", 6) == 0) {
            char path[600];
            snprintf(path, sizeof(path), "%s/%s", cache, e->d_name);
            CHECK_EQ_INT(unlink(path), 0);
        }
    }
    if (d) {
        closedir(d);
    }
}

/* A book that opens with nothing to show keeps its error and Retry; Retry opens the book
 * again (here after the conversion repaired it) without losing the first one's memory. */
static void test_retry_after_no_text(void)
{
    char cache[300], err[200];
    CHECK_EQ_INT(t_convert("basic.epub", cache, sizeof(cache), err, sizeof(err)), 0);
    damage_chapters(cache);
    s_toast[0] = '\0';
    open_book("basic.epub");
    CHECK(!R.ready);
    CHECK_EQ_STR(R.err, "This book has no text to show.");
    CHECK_CONTAINS(s_toast, "couldn't be read");

    /* the repair: converted again, then Retry */
    CHECK_EQ_INT(t_convert("basic.epub", cache, sizeof(cache), err, sizeof(err)), 0);
    rd_hit(A_RETRY, 0, false);
    CHECK(R.ready);
    CHECK_EQ_INT(s_books_open, 1);
    ui_reader_close();
    CHECK_EQ_INT(s_books_open, 0);

    /* Retry on a book that still has nothing to show, a few times */
    damage_chapters(cache);
    open_book("basic.epub");
    for (int i = 0; i < 3; i++) {
        CHECK_EQ_INT(t_convert("basic.epub", cache, sizeof(cache), err, sizeof(err)), 0);
        damage_chapters(cache);
        rd_hit(A_RETRY, 0, false);
        CHECK(!R.ready);
    }
    CHECK(s_books_open <= 1);
    ui_reader_close();
    CHECK_EQ_INT(s_books_open, 0);
}

/* Every page once, forward to the end and back to the start: no page skipped or shown twice,
 * the end asked about once, nothing past either end. */
static void walk_book(const char *name)
{
    char cache[300], err[200];
    if (t_convert(name, cache, sizeof(cache), err, sizeof(err)) != 0) {
        fprintf(stderr, "%s: %s\n", name, err);
        t_failures++;
        return;
    }
    s_have_record = false;
    memset(&s_record, 0, sizeof(s_record));
    open_book(name);
    CHECK(R.ready);
    if (!R.ready) {
        return;
    }
    enum { MAX_SEEN = 20000 };
    rd_pos_t *seen = malloc(MAX_SEEN * sizeof(*seen));
    int n = 0;
    s_dialog[0] = '\0';
    for (int guard = 0; guard < MAX_SEEN; guard++) {
        const rd_pos_t p = cur_pos();
        if (n > 0 && rd_pos_same(&seen[n - 1], &p)) {
            break; /* the turn didn't move: the end */
        }
        seen[n++] = p;
        s_now_us += 20 * 1000000LL;
        if (n % 2) {
            rd_tick(); /* prepares the next chapter near the end of one: same pages either way */
            const rd_pos_t still = cur_pos();
            CHECK(rd_pos_same(&still, &p));
        }
        turn(1);
    }
    CHECK(n > 1);
    CHECK_CONTAINS(s_dialog, "Mark this book as finished");
    s_dialog[0] = '\0';
    turn(1);
    CHECK_EQ_STR(s_dialog, ""); /* asked once */
    for (int i = 1; i < n; i++) {
        CHECK(seen[i].spine > seen[i - 1].spine ||
              (seen[i].spine == seen[i - 1].spine && (seen[i].block > seen[i - 1].block ||
               (seen[i].block == seen[i - 1].block && seen[i].offset > seen[i - 1].offset))));
    }
    for (int i = n - 1; i >= 0; i--) {
        const rd_pos_t p = cur_pos();
        if (!rd_pos_same(&p, &seen[i])) {
            fprintf(stderr, "%s: back at %d: %d:%d:%u, forward was %d:%d:%u\n", name, i, p.spine, p.block,
                    (unsigned)p.offset, seen[i].spine, seen[i].block, (unsigned)seen[i].offset);
            t_failures++;
            break;
        }
        turn(-1);
    }
    const rd_pos_t first = cur_pos();
    CHECK(rd_pos_same(&first, &seen[0]));
    free(seen);
    ui_reader_close();
    CHECK_EQ_INT(s_books_open, 0);
}

static void test_walk(void)
{
    static const char *const books[] = {"basic.epub", "ncx.epub", "images.epub", "one-bad-chapter.epub",
                                        "one-huge-chapter.epub", "big-chapter.epub"};
    for (size_t i = 0; i < sizeof(books) / sizeof(books[0]); i++) {
        walk_book(books[i]);
    }
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    rd_layout_settings_default(&s_app.layout);
    s_app.prefs.footer = RD_FOOTER_CHAPTER;
    s_app.prefs.clean_every = 10;
    test_footer_chapter();
    test_retry_after_no_text();
    test_walk();
    T_DONE();
}
