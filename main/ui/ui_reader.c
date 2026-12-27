/* Reader: one chapter paginated at a time (rd_layout caches page tables on the card), pages
 * drawn by rd_layout_render. Tap the right two thirds for the next page, the left third for
 * the previous one, the top strip or the centre for the menu; swipe left/right turns too.
 * Every turn is a local change of the shared progress record (saved at most every 10 s,
 * pushed on close, every 5 minutes while dirty, and before deep sleep).
 *
 * The footer shows what Text and font > Page footer chose (chapter and percent, time left and
 * percent, page of the chapter, time left in the chapter or the book, a progress bar, or
 * nothing), and the battery when it runs low; a tap on the footer strip cycles the choice. After
 * a jump (Chapters, Jump to a place, the server's position) the footer offers "Back to 34%"
 * for a few pages (rd_reading.h), as does the menu. The side button turns pages here unless
 * Screen and sleep says Light. The first page of a chapter and pages with a picture get a
 * clean refresh. Time left comes from the reading pace (rd_pace.c), learnt from how long pages stay on
 * screen before a turn forward and kept in NVS. A page turn does only in-memory work before
 * the panel update: the page table is already loaded, the footer is a few numbers, and the
 * progress record is written to the card later by the tick. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_book.h"
#include "rd_layout.h"
#include "rd_pace.h"
#include "rd_reading.h"
#include "rd_sd.h"
#include "rd_sync.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

static const char *TAG = "reader";

#define FOOTER_H 40
/* A tap this close to the bottom is on the footer: it cycles what the footer shows (or takes
 * the Back chip). A little taller than the footer itself, for a fingertip. */
#define FOOTER_TAP 48
#define TOP_STRIP 90
#define PUSH_EVERY_MS (5 * 60 * 1000)
#define PULL_WIFI_MS 15000       /* scan, join and address took 6.5 s at home: 5 s never made it */
#define PULL_ASK_WINDOW_MS 30000 /* a late answer (slow Wi-Fi) doesn't interrupt reading */
#define LOW_BATTERY_PCT 20        /* the footer shows the battery below this, whatever it shows */
#define PACE_SAVE_EVERY 10        /* learnt pages between two saves of the pace to NVS */
#define MAX_MARKS 64              /* chapter ticks on the progress bar footer */

enum { A_RETRY = 1, A_BACK };

static struct {
    bool open;          /* a book is the reader's (record open in rd_app) */
    bool ready;         /* book and chapter loaded */
    bool converting;
    bool relayout;      /* the layout changed while another screen was on top: paginate again */
    char id[ABS_ID_LEN];
    char cache[200];
    char title[160];
    char err[200];
    long conv_done, conv_total;
    rd_book_t *book;
    int nspine;
    int spine, page;
    rd_chapter_pages_t pages;
    bool at_end_asked;
    int64_t opened_ms, pushed_ms;
    int turns;          /* since open */
    bool pull_pending;
    int ahead;          /* 1 + the chapter whose next one was prepared; 0: none yet */
    bool damage_told;   /* a chapter with text failed to load: said once, cache marked */
    int64_t shown_ms;   /* when this page came on screen by a turn forward; 0: not a reading */
    rd_pace_t pace;
    int pace_new;       /* pages learnt since the pace was last saved */
    double marks[MAX_MARKS]; /* where the top-level chapters start (0..1), for the bar footer */
    int nmarks;
    uint64_t text_total; /* the book's text bytes (linear chapters), for the time left in it */
    rd_back_t back;      /* "Back to where I was" after a jump */
    bool picture;        /* the page on screen shows a picture */
} R;

static const rd_page_geom_t GEOM = {.width = W, .height = H, .footer_height = FOOTER_H};

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ---- chapters and positions ---- */

static void relayout_here(void);
static void back_to_reader(void);

/* The contents entry pos is in: the last one starting at or before it (by chapter and block,
 * so a section inside a chapter file is named from its own heading on, as on the Continue
 * reading panel); -1 before the first entry or with no contents. */
static int toc_entry_of(const rd_pos_t *pos)
{
    const rd_toc_entry_t *toc = NULL;
    const int n = rd_book_toc(R.book, &toc);
    int here = -1;
    for (int i = 0; i < n; i++) {
        if (toc[i].spine_index > pos->spine || (toc[i].spine_index == pos->spine && toc[i].block > pos->block)) {
            break; /* the contents are in reading order */
        }
        here = i;
    }
    return here;
}

static const char *chapter_of(const rd_pos_t *pos)
{
    const rd_toc_entry_t *toc = NULL;
    rd_book_toc(R.book, &toc);
    const int i = toc_entry_of(pos);
    return i >= 0 ? toc[i].title : "";
}

/* A chapter that book.idx says has text didn't load (a damaged or missing chapter file):
 * say so once and remove book.idx, so the next open converts the book again (the repair). */
static void chapter_damaged(int spine, bool toast)
{
    ESP_LOGW(TAG, "chapter %d has text but didn't load: cache marked for a fresh conversion", spine);
    if (R.damage_told) {
        return;
    }
    R.damage_told = true;
    char idx[240];
    snprintf(idx, sizeof(idx), "%s/book.idx", R.cache);
    rd_app_files_lock();
    unlink(idx);
    rd_app_files_unlock();
    if (toast) {
        ui_toast("Part of this book couldn't be read. Open it again to repair it.");
    }
}

/* Load (paginate) a chapter; false when it has no pages (empty or non-linear). The pages of
 * the chapter loaded before stay as they are when this one fails, so the caller can stay
 * on its page. */
static bool load_chapter(int spine)
{
    if (spine < 0 || spine >= R.nspine) {
        return false;
    }
    /* a linear chapter without text (an empty file, a missing one): the layout gives it one
     * blank page, which reading skips */
    if (rd_book_spine_linear(R.book, spine) && rd_book_spine_size(R.book, spine) == 0) {
        return false;
    }
    rd_chapter_pages_t pages = {0};
    const int rc = rd_layout_chapter(R.book, R.cache, spine, &rd_app()->layout, &GEOM, &pages);
    if (rc != 0 || pages.npages <= 0) {
        rd_layout_pages_free(&pages);
        if (rc != 0 && rd_book_spine_size(R.book, spine) > 0) {
            chapter_damaged(spine, true);
        }
        return false;
    }
    rd_layout_pages_free(&R.pages);
    R.pages = pages;
    R.spine = spine;
    return true;
}

static bool page_has_picture(void);

/* Near the end of a chapter: read and paginate the next one while the page is being read, so
 * the turn into it doesn't wait for the card (its text stays loaded in the book's second
 * slot, its page table goes to the cache). */
static void prepare_next_chapter(void)
{
    if (R.ahead == R.spine + 1 || R.relayout || R.page + 3 < R.pages.npages) {
        return;
    }
    R.ahead = R.spine + 1;
    int s = R.spine + 1;
    while (s < R.nspine && (!rd_book_spine_linear(R.book, s) || rd_book_spine_size(R.book, s) == 0)) {
        s++;
    }
    if (s >= R.nspine) {
        return;
    }
    ui_work();
    page_has_picture(); /* this page's chapter goes to the first slot, if it isn't there yet */
    const int64_t t0 = mono_ms();
    rd_chapter_pages_t next = {0};
    rd_layout_chapter(R.book, R.cache, s, &rd_app()->layout, &GEOM, &next); /* a failure shows at the turn */
    rd_layout_pages_free(&next);
    ESP_LOGI(TAG, "chapter %d prepared in %lld ms", s, (long long)(mono_ms() - t0));
}

/* Go to a position: its chapter (or the next one with pages) and the page holding it. */
static bool go_to_page(rd_pos_t pos)
{
    R.shown_ms = 0; /* a jump: the next page isn't timed */
    if (pos.spine < 0) {
        pos.spine = 0;
    }
    for (int s = pos.spine; s < R.nspine; s++) {
        if (load_chapter(s)) {
            R.page = s == pos.spine ? rd_layout_page_of(&R.pages, &pos) : 0;
            if (R.page < 0) {
                R.page = 0;
            }
            if (R.page >= R.pages.npages) {
                R.page = R.pages.npages - 1;
            }
            return true;
        }
    }
    /* nothing from there to the end: the last chapter with pages */
    for (int s = pos.spine - 1; s >= 0; s--) {
        if (load_chapter(s)) {
            R.page = R.pages.npages - 1;
            return true;
        }
    }
    return false;
}

static bool go_to(rd_pos_t pos)
{
    const bool ok = go_to_page(pos);
    R.picture = ok && page_has_picture();
    return ok;
}

static rd_pos_t cur_pos(void)
{
    if (!R.pages.starts || R.page < 0 || R.page >= R.pages.npages) {
        return (rd_pos_t){.spine = R.spine};
    }
    return R.pages.starts[R.page];
}

/* The page on screen shows a decoded picture (the chapter's blocks are loaded already for the
 * page's drawing, so this is a walk over a few blocks in memory). */
static bool page_has_picture(void)
{
    if (!R.pages.starts || R.page < 0 || R.page >= R.pages.npages) {
        return false;
    }
    const rd_block_t *blocks = NULL;
    const int n = rd_book_load_chapter(R.book, R.spine, &blocks);
    const rd_pos_t *next = R.page + 1 < R.pages.npages ? &R.pages.starts[R.page + 1] : NULL;
    return rd_page_has_picture(blocks, n, &R.pages.starts[R.page], next);
}

/* A jump from the page at `from` landed here: offer the way back (rd_back_jumped). */
static void jumped_from(rd_pos_t from, double from_progress)
{
    rd_back_jumped(&R.back, from, from_progress, cur_pos());
}

/* The record's position in this book: our exact locator, else ABS's CFI, else percent. */
static rd_pos_t pos_of_record(const rd_progress_t *p)
{
    rd_pos_t pos = {0};
    if (p->locator[0] && rd_pos_parse(p->locator, &pos)) {
        return pos;
    }
    if (p->ebook_location[0] && rd_book_pos_of_cfi(R.book, p->ebook_location, p->progress, &pos)) {
        return pos;
    }
    if (p->progress > 0) {
        return rd_book_pos_at_progress(R.book, p->progress);
    }
    return pos;
}

static void record_position(bool finished)
{
    const rd_pos_t pos = cur_pos();
    char locator[RD_LOCATOR_LEN], cfi[ABS_CFI_LEN];
    rd_pos_format(&pos, locator, sizeof(locator));
    rd_book_cfi_of(R.book, &pos, cfi, sizeof(cfi));
    const double progress = finished ? 1.0 : rd_book_progress_of(R.book, &pos);
    rd_app_book_local_change(locator, cfi, progress, finished);
}

/* ---- opening ---- */

static void push_now(void)
{
    if (!rd_app()->signed_in || !R.open) {
        return;
    }
    rd_job_t j = {.kind = RD_JOB_PUSH};
    snprintf(j.id, sizeof(j.id), "%s", R.id);
    if (rd_net_submit(&j)) {
        R.pushed_ms = mono_ms();
    }
}

/* The top-level chapters' starts as fractions of the book, for the bar footer's ticks. */
static void chapter_marks(void)
{
    const rd_toc_entry_t *toc = NULL;
    const int n = rd_book_toc(R.book, &toc);
    R.nmarks = 0;
    for (int i = 0; i < n && R.nmarks < MAX_MARKS; i++) {
        if (toc[i].level == 0) {
            const rd_pos_t p = {.spine = toc[i].spine_index, .block = toc[i].block, .offset = 0};
            R.marks[R.nmarks++] = rd_book_progress_of(R.book, &p);
        }
    }
}

static void save_pace(void)
{
    if (R.pace_new > 0) {
        rd_settings_set_int("pace", rd_pace_pack(&R.pace));
        R.pace_new = 0;
    }
}

static void close_book_internals(void);

static void finish_open(void)
{
    /* an earlier try that found no text to show left its book open (Retry, a repair) */
    close_book_internals();
    R.book = rd_book_open(R.cache);
    if (!R.book) {
        snprintf(R.err, sizeof(R.err), "This book's prepared pages can't be read. Delete it from the "
                                       "card and download it again.");
        return;
    }
    R.nspine = rd_book_spine_count(R.book);
    R.text_total = 0;
    for (int s = 0; s < R.nspine; s++) {
        if (rd_book_spine_linear(R.book, s)) {
            R.text_total += rd_book_spine_size(R.book, s);
        }
    }
    if (rd_book_title(R.book) && rd_book_title(R.book)[0]) {
        snprintf(R.title, sizeof(R.title), "%s", rd_book_title(R.book));
    }
    rd_progress_t p;
    if (!rd_app_book_snapshot(R.id, &p, NULL)) {
        memset(&p, 0, sizeof(p));
    }
    if (!go_to(pos_of_record(&p))) {
        snprintf(R.err, sizeof(R.err), "This book has no text to show.");
        return;
    }
    R.ready = true;
    R.opened_ms = mono_ms();
    R.pushed_ms = p.dirty ? R.opened_ms - PUSH_EVERY_MS : R.opened_ms; /* unsent pages: soon */
    R.turns = 0;
    R.ahead = 0;
    R.shown_ms = 0;
    rd_pace_unpack(rd_settings_get_int("pace", 0), &R.pace);
    R.pace_new = 0;
    chapter_marks();
    /* Pull: another device may be further on. in the background; offline reading starts at once. */
    if (rd_app()->signed_in) {
        rd_job_t j = {.kind = RD_JOB_PULL, .wifi_ms = PULL_WIFI_MS};
        snprintf(j.id, sizeof(j.id), "%s", R.id);
        R.pull_pending = rd_net_submit(&j);
    }
    ESP_LOGI(TAG, "opened %s at %d:%d", R.id, R.spine, R.page);
}

static void read_title_from_meta(void)
{
    snprintf(R.title, sizeof(R.title), "%s", R.id);
    char path[200];
    rd_app_book_path(R.id, "meta.json", path, sizeof(path));
    char *txt = rd_fs_read_all(path, 8192, NULL);
    if (!txt) {
        return;
    }
    /* "title":"..." without a JSON parse; the book's own title replaces it once open */
    const char *t = strstr(txt, "\"title\"");
    if (t && (t = strchr(t + 7, '"')) != NULL) {
        t++;
        size_t n = 0;
        while (t[n] && t[n] != '"' && n < sizeof(R.title) - 1) {
            n++;
        }
        memcpy(R.title, t, n);
        R.title[n] = '\0';
    }
    free(txt);
}

static void close_book_internals(void)
{
    rd_layout_pages_free(&R.pages);
    memset(&R.pages, 0, sizeof(R.pages));
    if (R.book) {
        rd_book_close(R.book);
        R.book = NULL;
    }
    R.ready = false;
}

void ui_reader_open(const char *item_id)
{
    if (R.open && strcmp(R.id, item_id) != 0) {
        ui_reader_close();
    }
    if (rd_sd_state() != RD_SD_OK) {
        ui_toast("%s", rd_sd_state_text(rd_sd_state()));
        return;
    }
    char epub[200];
    rd_app_book_path(item_id, "book.epub", epub, sizeof(epub));
    if (!rd_fs_exists(epub)) {
        rd_settings_set_str("last_book", "");
        ui_toast("That book isn't on the card any more");
        return;
    }
    if (!R.open) {
        close_book_internals();
        memset(&R, 0, sizeof(R));
        snprintf(R.id, sizeof(R.id), "%s", item_id);
        rd_app_book_path(item_id, "cache", R.cache, sizeof(R.cache));
        read_title_from_meta();
        rd_app_book_open(item_id, NULL);
        R.open = true;
        rd_settings_set_str("last_book", item_id);
    }
    if (R.converting && !rd_net_has_job(R.id, RD_JOB_CONVERT)) {
        /* its result never arrived (an event lost on the way): not converting any more */
        ESP_LOGW(TAG, "%s: no conversion running: starting again", R.id);
        R.converting = false;
    }
    if (!R.ready) {
        R.err[0] = '\0';
        if (rd_book_cache_ok(R.cache)) {
            finish_open();
        } else if (!R.converting) {
            rd_job_t j = {.kind = RD_JOB_CONVERT};
            snprintf(j.id, sizeof(j.id), "%s", item_id);
            R.converting = rd_net_submit(&j);
            R.conv_done = 0;
            R.conv_total = 0;
            if (!R.converting) {
                snprintf(R.err, sizeof(R.err), "Busy: try again in a moment.");
            }
        }
    }
    if (ui_top() != &ui_reader_screen) {
        if (ui_in_stack(&ui_reader_screen)) {
            while (ui_top() != &ui_reader_screen) {
                ui_pop();
            }
        } else {
            ui_push(&ui_reader_screen);
        }
    }
    ui_invalidate_clean();
}

bool ui_reader_is_open(void)
{
    return R.open;
}

const char *ui_reader_title(void)
{
    return R.title;
}

double ui_reader_progress(void)
{
    if (!R.ready) {
        return 0;
    }
    const rd_pos_t pos = cur_pos();
    return rd_book_progress_of(R.book, &pos);
}

void ui_reader_close(void)
{
    if (!R.open) {
        return;
    }
    if (R.converting) {
        rd_net_cancel_item(R.id); /* this book's conversion, not another book's download */
    }
    save_pace();
    close_book_internals();
    rd_app_book_close(); /* saves progress.json */
    const bool dirty_push = rd_app()->signed_in;
    char id[ABS_ID_LEN];
    snprintf(id, sizeof(id), "%s", R.id);
    R.open = false;
    R.converting = false;
    R.relayout = false;
    if (dirty_push) {
        rd_job_t j = {.kind = RD_JOB_PUSH};
        snprintf(j.id, sizeof(j.id), "%s", id);
        rd_net_submit(&j); /* a closed book: pushed from its progress.json, if dirty */
    }
    rd_settings_set_int("resume", 0);
    ui_library_card_changed();
    ui_library_show(false);
}

/* ---- drawing ---- */

static void draw_page(void);

static void rd_draw(void)
{
    if (R.relayout) {
        relayout_here();
    }
    if (!R.ready) {
        ui_header(R.title, R.converting ? "Preparing the book" : "");
        if (R.converting) {
            char line[96];
            snprintf(line, sizeof(line), "Preparing the pages\xe2\x80\xa6 %ld of %ld chapters",
                     R.conv_done, R.conv_total);
            gfx_text(TEXT, MARGIN, 440, line, GFX_INK);
            ui_progress_bar((EpdRect){MARGIN, 460, LIST_W, 36}, R.conv_done, R.conv_total);
            ui_paragraph(TEXT, 560, "This happens once per book (and after an update of the reader).", 3);
            /* stops the conversion; the book starts it again when opened */
            ui_button((EpdRect){MARGIN, ROW_Y, 160, ROW_H - 8}, "Library", A_BACK, 0, false);
        } else {
            ui_paragraph(TEXT, TOP + 60, R.err[0] ? R.err : "Opening\xe2\x80\xa6", 8);
            ui_button((EpdRect){MARGIN, ROW_Y, 160, ROW_H - 8}, "Library", A_BACK, 0, false);
            if (R.err[0]) {
                ui_button((EpdRect){W - MARGIN - 160, ROW_Y, 160, ROW_H - 8}, "Retry", A_RETRY, 0, true);
            }
        }
        return;
    }
    draw_page();
}

/* Text bytes of the current page (to the next page's start, or the chapter's end). */
static uint32_t page_bytes(void)
{
    const rd_pos_t from = cur_pos();
    const uint32_t a = rd_layout_text_offset(R.book, &from);
    uint32_t b = rd_book_spine_size(R.book, R.spine);
    if (R.page + 1 < R.pages.npages) {
        b = rd_layout_text_offset(R.book, &R.pages.starts[R.page + 1]);
    }
    return b > a ? b - a : 0;
}

/* The page and its footer (rd_footer_text): "left\tright" for rd_layout, or the bar drawn after
 * the page. */
static void draw_page(void)
{
    const rd_app_state_t *a = rd_app();
    const rd_pos_t pos = cur_pos();
    const double progress = rd_book_progress_of(R.book, &pos);
    bool charging = false;
    const int batt = ui_battery_percent(&charging);
    const uint32_t at = rd_layout_text_offset(R.book, &pos), size = rd_book_spine_size(R.book, R.spine);
    const uint64_t book_left = (uint64_t)((double)R.text_total * (1.0 - progress));
    const rd_footer_in_t in = {
        .chapter = chapter_of(&pos),
        .page = R.page,
        .npages = R.pages.npages,
        .progress = progress,
        .chapter_secs = rd_pace_seconds(&R.pace, (size > at ? size - at : 0) / RD_PACE_BYTES_PER_WORD),
        .book_secs = rd_pace_seconds(&R.pace, (uint32_t)(book_left / RD_PACE_BYTES_PER_WORD)),
        .low_battery = batt >= 0 && batt < LOW_BATTERY_PCT && !charging ? batt : -1,
        .back_pct = rd_back_live(&R.back) ? R.back.pct : -1,
    };
    char footer[240];
    const bool text = rd_footer_text(a->prefs.footer, &in, footer, sizeof(footer));
    const char *ft = text && footer[0] ? footer : NULL;
    if (rd_layout_render(R.book, &R.pages, R.spine, R.page, &a->layout, &GEOM, rd_epd_fb(), ft) != 0) {
        /* the page table loaded but the chapter's text didn't (a damaged chapter file) */
        gfx_wrap(TEXT, MARGIN, 100, W - 2 * MARGIN,
                 "This page can't be drawn. Close the book and open it again to repair it.", GFX_INK, 0, 3);
        chapter_damaged(R.spine, false);
        return;
    }
    if (!text) {
        rd_layout_footer_bar(&a->layout, &GEOM, rd_epd_fb(), progress, R.marks, R.nmarks,
                             footer[0] ? footer : NULL);
    }
}

/* ---- turning pages ---- */

static void end_of_book(int choice, void *ctx)
{
    (void)ctx;
    if (choice == 0) {
        ui_reader_mark_finished();
    }
}

/* The page on screen is left by a turn forward: learn from how long it was read. */
static void learn_pace(void)
{
    const int64_t now = mono_ms();
    if (R.shown_ms > 0 &&
        rd_pace_page(&R.pace, page_bytes() / RD_PACE_BYTES_PER_WORD, (uint32_t)(now - R.shown_ms)) &&
        ++R.pace_new >= PACE_SAVE_EVERY) {
        save_pace();
    }
}

static void turn(int dir)
{
    if (!R.ready) {
        return;
    }
    if (dir > 0) {
        learn_pace();
    }
    /* only a page reached by a turn forward is timed (back means re-reading) */
    R.shown_ms = dir > 0 ? mono_ms() : 0;
    const int from_spine = R.spine;
    const bool left_picture = R.picture;
    if (dir > 0) {
        if (R.page + 1 < R.pages.npages) {
            R.page++;
        } else {
            int s = R.spine + 1;
            while (s < R.nspine && !load_chapter(s)) {
                s++;
            }
            if (s >= R.nspine) {
                /* the end: the page we were on is still loaded; ask once */
                if (!R.at_end_asked) {
                    R.at_end_asked = true;
                    ui_dialog("The end", "Mark this book as finished? It shows as finished on your "
                              "other devices too.", "Mark finished", "Not now", end_of_book, NULL);
                }
                return;
            }
            R.page = 0;
        }
    } else {
        if (R.page > 0) {
            R.page--;
        } else {
            int s = R.spine - 1;
            while (s >= 0 && !load_chapter(s)) {
                s--;
            }
            if (s < 0) {
                return; /* the first page: still loaded */
            }
            R.page = R.pages.npages - 1;
        }
    }
    R.turns++;
    rd_back_turned(&R.back);
    record_position(false);
    R.picture = page_has_picture();
    const rd_prefs_t *pr = &rd_app()->prefs;
    const bool chapter_start = dir > 0 && R.spine != from_spine;
    ESP_LOGI(TAG, "page %d:%d of %d%s", R.spine, R.page, R.pages.npages, R.picture ? " (picture)" : "");
    if (rd_turn_clean(chapter_start, R.picture, left_picture, pr->fast_turns, pr->clean_every)) {
        ui_invalidate_clean(); /* a new chapter or a picture: one flash, every grey drawn fresh */
    } else {
        ui_invalidate_page();
    }
}

/* The Back chip, or the menu's row: back to the page before the last jump. */
void ui_reader_go_back_place(void)
{
    rd_pos_t pos;
    if (!R.ready || !rd_back_take(&R.back, &pos)) {
        return;
    }
    if (go_to(pos)) {
        record_position(false);
    }
    ESP_LOGI(TAG, "back to where I was: %d:%d:%u", pos.spine, pos.block, (unsigned)pos.offset);
    back_to_reader();
    ui_invalidate_clean();
}

int ui_reader_back_pct(void)
{
    return R.ready && rd_back_live(&R.back) ? R.back.pct : -1;
}

/* A tap on the footer strip: the Back chip when it shows, else the next footer choice, saved,
 * and only the footer redrawn (a quick update of that strip, not a page turn). */
static void footer_tap(void)
{
    if (rd_back_live(&R.back)) {
        ui_reader_go_back_place();
        return;
    }
    rd_app_state_t *a = rd_app();
    a->prefs.footer = (uint8_t)rd_footer_next(a->prefs.footer);
    rd_settings_save_prefs(&a->prefs);
    ESP_LOGI(TAG, "footer: %s", rd_footer_name(a->prefs.footer));
    if (a->prefs.footer == RD_FOOTER_NONE) {
        ui_toast("Footer hidden: tap the bottom edge to bring it back");
    }
    ui_invalidate_area((EpdRect){0, H - FOOTER_TAP, W, FOOTER_TAP});
}

/* The side button on the page (Screen and sleep > Side button: Turn pages): short for the
 * next page, held for the previous one. False: not handled (the light, as elsewhere). */
bool ui_reader_side_button(bool held)
{
    if (!R.ready || ui_top() != &ui_reader_screen || rd_app()->prefs.side_button != RD_SIDE_TURN) {
        return false;
    }
    turn(held ? -1 : 1);
    return true;
}

static void open_menu(void)
{
    R.shown_ms = 0; /* time in the menu isn't reading time */
    ui_reader_menu_open();
}

/* The word under (x, y) on the page on screen, defined; false when there's no word there. */
static bool define_word_at(int x, int y)
{
    if (!R.pages.starts || R.page < 0 || R.page >= R.pages.npages) {
        return false;
    }
    rd_word_hit_t hit;
    if (rd_layout_word_at(R.book, &R.pages, R.spine, R.page, &rd_app()->layout, &GEOM, x, y, &hit) != 1) {
        return false;
    }
    R.shown_ms = 0; /* time over a definition isn't reading time for the pace */
    ui_define_open(&hit);
    return true;
}

static bool rd_gesture(gesture_kind_t k, int x, int y)
{
    if (!R.ready) {
        return false;
    }
    switch (k) {
    case GESTURE_TAP:
        if (y >= H - FOOTER_TAP) {
            footer_tap();
        } else if (y < TOP_STRIP || (x > W / 3 && x < W * 2 / 3 && y > H / 3 && y < H * 2 / 3)) {
            open_menu();
        } else if (x >= W / 3) {
            turn(1);
        } else {
            turn(-1);
        }
        return true;
    case GESTURE_LONG:
        /* a held word: its definition (ui_define.c); held elsewhere: the menu, as before */
        if (y < H - FOOTER_TAP && define_word_at(x, y)) {
            return true;
        }
        open_menu();
        return true;
    case GESTURE_SWIPE_DOWN:
        open_menu();
        return true;
    case GESTURE_SWIPE_LEFT:
    case GESTURE_SWIPE_UP:
        turn(1);
        return true;
    case GESTURE_SWIPE_RIGHT:
        turn(-1);
        return true;
    default:
        return false;
    }
}

static void rd_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    if (id == A_BACK) {
        ui_reader_close();
    } else if (id == A_RETRY) {
        char id_copy[ABS_ID_LEN];
        snprintf(id_copy, sizeof(id_copy), "%s", R.id);
        ui_reader_open(id_copy);
    }
}

static bool rd_back(void)
{
    ui_reader_close(); /* BOOT short: back to the library */
    return true;
}

static void rd_tick(void)
{
    if (!R.open) {
        return;
    }
    rd_app_book_save(false);
    if (R.ready && rd_app_book_dirty() && mono_ms() - R.pushed_ms > PUSH_EVERY_MS && !rd_net_busy_but_dict()) {
        push_now();
    }
    if (R.ready && ui_top() == &ui_reader_screen) {
        prepare_next_chapter();
    }
}

/* ---- sync results ---- */

static rd_progress_t s_remote;

static void jump_answer(int choice, void *ctx)
{
    (void)ctx;
    if (!R.ready) {
        return;
    }
    if (choice == 0) {
        rd_progress_t r = s_remote;
        r.locator[0] = '\0';
        const rd_pos_t pos = pos_of_record(&r), from = cur_pos();
        const double from_progress = rd_book_progress_of(R.book, &from);
        if (go_to(pos)) {
            jumped_from(from, from_progress);
            const rd_pos_t p = cur_pos();
            rd_pos_format(&p, r.locator, sizeof(r.locator));
            r.dirty = false; /* the server's own position: nothing to push */
            rd_app_book_replace(&r, true);
            ui_invalidate_clean();
        }
    } else {
        /* Stay: this page becomes the newest position and is pushed. */
        record_position(false);
        push_now();
    }
}

static void offer_jump(const rd_progress_t *remote)
{
    s_remote = *remote;
    rd_progress_t tmp = *remote;
    tmp.locator[0] = '\0';
    const rd_pos_t pos = pos_of_record(&tmp);
    char where[200] = "";
    const char *chapter = chapter_of(&pos);
    if (chapter[0]) {
        snprintf(where, sizeof(where), "%s, ", chapter);
    }
    char text[320];
    if (remote->is_finished) {
        snprintf(text, sizeof(text), "Another device marked this book as finished. Jump to %s%d%%?",
                 where, (int)(remote->progress * 100 + 0.5));
    } else {
        snprintf(text, sizeof(text), "Jump to %s%d%% from another device?", where,
                 (int)(remote->progress * 100 + 0.5));
    }
    ui_dialog("Further on elsewhere", text, "Jump", "Stay", jump_answer, NULL);
}

static void rd_job(const rd_job_result_t *r)
{
    if (!R.open || strcmp(r->id, R.id) != 0) {
        return;
    }
    switch (r->kind) {
    case RD_JOB_CONVERT:
        if (r->err != ABS_OK && R.converting && rd_net_has_job(R.id, RD_JOB_CONVERT)) {
            break; /* an earlier try, cancelled on leaving: the new one is still to come */
        }
        R.converting = false;
        if (R.ready) {
            break; /* already opened (ui_reader_open found the cache done meanwhile) */
        }
        if (r->err == ABS_OK) {
            finish_open();
            if (r->detail[0]) {
                ui_toast("Part of this book couldn't be read: %s", r->detail);
            }
        } else {
            snprintf(R.err, sizeof(R.err), "Couldn't prepare the book: %s", r->detail);
        }
        if (ui_top() == &ui_reader_screen) {
            ui_invalidate_clean();
        }
        break;
    case RD_JOB_PULL:
    case RD_JOB_SYNC_BOOK: {
        const bool asked = r->kind == RD_JOB_SYNC_BOOK;
        if (r->kind == RD_JOB_PULL) {
            R.pull_pending = false;
        }
        if (r->err != ABS_OK) {
            if (asked) {
                ui_toast("Sync failed: %s", r->detail[0] ? r->detail : abs_err_str((abs_err_t)r->err));
            }
            break;
        }
        if (r->changed && R.ready) {
            if (asked || (mono_ms() - R.opened_ms < PULL_ASK_WINDOW_MS && R.turns <= 3)) {
                offer_jump(&r->remote);
            }
        } else if (asked) {
            ui_toast("In sync");
        }
        break;
    }
    case RD_JOB_PUSH:
        if (r->err != ABS_OK && r->err != ABS_ERR_NETWORK) {
            ESP_LOGW(TAG, "push: %s", abs_err_str((abs_err_t)r->err));
        }
        break;
    default:
        break;
    }
}

static void rd_progress_ev(int kind, int phase, int done, int total)
{
    (void)phase;
    if (kind != RD_JOB_CONVERT || !R.converting) {
        return;
    }
    R.conv_done = done;
    R.conv_total = total;
    if (ui_top() == &ui_reader_screen) {
        ui_invalidate_area((EpdRect){0, 400, W, 110});
    }
}

const ui_screen_t ui_reader_screen = {
    .name = "reader",
    .draw = rd_draw,
    .on_hit = rd_hit,
    .on_gesture = rd_gesture,
    .on_job = rd_job,
    .on_progress = rd_progress_ev,
    .on_tick = rd_tick,
    .on_back = rd_back,
};

/* ---- called by the menu ---- */

static void back_to_reader(void)
{
    if (!ui_in_stack(&ui_reader_screen)) {
        return;
    }
    while (ui_top() != &ui_reader_screen) {
        ui_pop();
    }
}

void ui_reader_goto_progress(double p)
{
    if (!R.ready) {
        return;
    }
    if (p < 0) {
        p = 0;
    }
    if (p > 1) {
        p = 1;
    }
    const rd_pos_t from = cur_pos();
    const double from_progress = rd_book_progress_of(R.book, &from);
    if (go_to(rd_book_pos_at_progress(R.book, p))) {
        jumped_from(from, from_progress);
        record_position(false);
    }
    back_to_reader();
    ui_invalidate_clean();
}

void ui_reader_goto_toc(int index)
{
    if (!R.ready) {
        return;
    }
    const rd_toc_entry_t *toc = NULL;
    const int n = rd_book_toc(R.book, &toc);
    if (index < 0 || index >= n) {
        return;
    }
    const rd_pos_t pos = {.spine = toc[index].spine_index, .block = toc[index].block, .offset = 0};
    const rd_pos_t from = cur_pos();
    const double from_progress = rd_book_progress_of(R.book, &from);
    if (go_to(pos)) {
        jumped_from(from, from_progress);
        record_position(false);
    }
    back_to_reader();
    ui_invalidate_clean();
}

int ui_reader_toc(const rd_toc_entry_t **out)
{
    if (!R.ready) {
        return 0;
    }
    return rd_book_toc(R.book, out);
}

int ui_reader_toc_here(void)
{
    if (!R.ready) {
        return -1;
    }
    const rd_pos_t pos = cur_pos();
    return toc_entry_of(&pos);
}

static void relayout_here(void)
{
    R.relayout = false;
    R.ahead = 0; /* other pages now */
    if (!R.ready) {
        return;
    }
    const rd_pos_t pos = cur_pos(); /* the first word on screen stays on screen */
    if (!go_to(pos)) {
        snprintf(R.err, sizeof(R.err), "This book has no text to show.");
        R.ready = false;
    } else {
        const rd_pos_t now = cur_pos();
        ESP_LOGI(TAG, "relayout: %d:%d:%u now on the page from %d:%d:%u", pos.spine, pos.block,
                 (unsigned)pos.offset, now.spine, now.block, (unsigned)now.offset);
    }
}

void ui_reader_relayout(void)
{
    if (!R.ready) {
        return;
    }
    relayout_here();
    back_to_reader();
    ui_invalidate_clean();
}

void ui_reader_layout_changed(void)
{
    R.relayout = R.ready; /* at the reader's next draw */
}

void ui_reader_mark_finished(void)
{
    if (!R.ready) {
        return;
    }
    record_position(true);
    rd_app_book_save(true);
    push_now();
    back_to_reader();
    ui_toast("Marked as finished");
}

void ui_reader_sync_now(void)
{
    if (!R.open) {
        return;
    }
    if (!rd_app()->signed_in) {
        ui_toast("Not signed in: positions are kept on the card");
        return;
    }
    rd_app_book_save(true);
    rd_job_t j = {.kind = RD_JOB_SYNC_BOOK};
    snprintf(j.id, sizeof(j.id), "%s", R.id);
    if (rd_net_submit(&j)) {
        ui_toast("Syncing\xe2\x80\xa6");
    }
    back_to_reader();
}
