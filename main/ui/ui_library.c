/* Library: two tabs. Reading, the home tab: the books in progress, last read first, and Search
 * for anything else. On this reader: the books on the card, which works offline.
 *
 * Reading lists the books that have a position and aren't finished: those on the card (read
 * here, or synced from another device) and, with the server, the ebooks started elsewhere that
 * aren't downloaded yet (RD_JOB_SYNC_ALL, kept in memory, RD_STARTED_SHOW at most, whatever
 * library they are in). It never loads the server's whole library: a book that isn't in
 * progress is found with Search, or under On this reader once it is downloaded. Offline the tab
 * still lists the books on the card that are in progress. A tap on a book that is here opens it
 * at its place; one that isn't here opens its page, which has Download. Refresh syncs every
 * downloaded book's position and asks the server again for the books started elsewhere.
 *
 * Search (top right, with the server) opens the on-screen keyboard and lists the matching
 * ebooks of every book library (RD_JOB_SEARCH) in the same rows, on a screen of its own with
 * Back.
 *
 * On this reader's Sort is the card's own order: "Recent" (its default: the book read last,
 * here or on another device, or downloaded last, comes first), title, author or date added. It
 * needs no server. Swipe up/down pages, left/right switches the tab. Closing a book comes back
 * to the tab it was opened from.
 *
 * Each row has a cover thumbnail from the card. The page draws at once with placeholders for
 * the missing ones; one RD_JOB_COVERS job fetches them, and when it ends with new ones only
 * the thumbnail column is updated (one light partial update per page, not one per cover).
 * Paging on abandons the job, so the list never waits for covers of a page it left. Covers
 * already on the card show without Wi-Fi; after a failed fetch (no Wi-Fi) the list waits a
 * minute before trying again, so paging offline doesn't wake the radio for every page.
 *
 * The card is read on the UI task (it is quick) but only when something changed: a download,
 * a delete, a closed book, a sync. A rescan keeps the meta.json of books it already knows and
 * reads only their progress.json again.
 *
 * Continue reading (as on Kindle and Kobo home screens): the first page of both tabs starts
 * with a panel the height of two rows for the book read last: its cover, title, author, the
 * chapter, "% read" and the time left at the reader's own pace. One tap opens it at its place.
 * On Reading, when no book on the card is in progress, the book started elsewhere that was read
 * last is the panel, and a tap opens its page. The list runs on under it, so paging counts the
 * panel as two rows of the first page (rows keep their height, and every later page is full).
 * Its details are worked out once per rescan (book.idx is read for the chapter and the words
 * left), not per draw.
 *
 * On this reader can also show its books as a grid of covers, three by three, with the title
 * and "% read" under each (KOReader's mosaic, CrossInk's grid); Grid / List beside Sort
 * switches, and the choice is kept (NVS "dl_grid"). The covers are the book screen's covers at
 * half size (ui_cover_draw_medium: made at download, so no network and no JPEG decode), and
 * missing ones arrive in one partial update of the grid, as thumbnails do in the list. The
 * panel takes the grid's first row of the first page. */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_bookinfo.h"
#include "rd_pace.h"
#include "rd_log.h"
#include "rd_sd.h"
#include "ui_cover.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_sleep.h"
#include "ui_widgets.h"

static const char *TAG = "library";

#define MAX_DL 1000      /* books on the card the Downloaded tab lists: ~0.5 MB of PSRAM */
#define TAB_Y TOP
#define TAB_H 56
#define LIST_Y (TAB_Y + TAB_H + 6)
#define ITEM_H 88
#define ROWS ((LIST_BOTTOM - LIST_Y) / ITEM_H)
/* The thumbnail at the left of each row, the text right of it. */
#define THUMB_X MARGIN
#define THUMB_DY ((ITEM_H - RD_THUMB_H) / 2)
#define TEXT_X (THUMB_X + RD_THUMB_W + 14)
#define TEXT_W (W - MARGIN - TEXT_X)
/* The search screen's list: no tabs, so it starts higher, with as many rows. */
#define S_LIST_Y (TOP + 4)
#define SEARCH_BTN ((EpdRect){W - MARGIN - 120, 6, 120, 52})
/* The cover grid of On this reader: three by three cells, each a half-size cover over its
 * title and "% read". */
#define GRID_COLS 3
#define GRID_N (GRID_COLS * 3)
#define CELL_W (LIST_W / GRID_COLS)
#define CELL_H ((LIST_BOTTOM - LIST_Y) / 3)
/* Slots on a page: rows of the list, or cells of the grid. */
#define SLOTS_MAX (GRID_N > ROWS ? GRID_N : ROWS)
/* The Continue reading panel: two rows' height at the top of a tab's first page. */
#define PANEL_SLOTS 2
#define PANEL_BOX ((EpdRect){MARGIN, LIST_Y + 3, LIST_W, PANEL_SLOTS * ITEM_H - 10})
#define PANEL_COVER ((EpdRect){MARGIN + 10, LIST_Y + 11, RD_MEDIUM_W, RD_MEDIUM_H})
#define PANEL_TEXT_X (MARGIN + 10 + RD_MEDIUM_W + 18)
#define PANEL_TEXT_W (W - MARGIN - 14 - PANEL_TEXT_X)
/* After covers failed for the network: no new try for this long (paging doesn't reset it). */
#define COVERS_BACKOFF_MS 60000

_Static_assert((LIST_BOTTOM - S_LIST_Y) / ITEM_H >= ROWS, "the search list has a page's rows");
_Static_assert(RD_MEDIUM_H + 16 <= PANEL_SLOTS * ITEM_H - 10, "the panel's cover fits in it");
_Static_assert(ROWS > PANEL_SLOTS, "the first page has rows under the panel");
_Static_assert(CELL_W >= RD_MEDIUM_W + 8 && CELL_H >= RD_MEDIUM_H + 76, "a grid cell holds its cover and two lines");
_Static_assert(PANEL_SLOTS * ITEM_H + 2 * CELL_H <= LIST_BOTTOM - LIST_Y, "the panel and two grid rows fit");

enum {
    A_TAB = 1, A_SORT, A_ROW, A_PREV, A_NEXT, A_STATUS, A_REFRESH,
    A_SEARCH, A_SEARCH_AGAIN, A_SEARCH_RETRY, A_CONTINUE, A_VIEW,
};

/* The Downloaded tab's own order (NVS "dl_sort"). */
typedef enum { DL_RECENT, DL_TITLE, DL_AUTHOR, DL_ADDED, DL_SORTS } dl_sort_t;

typedef struct {
    abs_item_t it;
    double progress;
    bool finished;
    int64_t recent; /* last read (any device) or downloaded, Unix ms: the Recent order */
    int64_t read_at; /* last read (any device), 0 never: the Continue reading choice */
    bool has_pos;   /* progress.json holds a position (opened here, or synced) */
    bool seen;      /* found again by this scan */
} dl_t;

static struct {
    bool offline;
    int tab; /* 0 Reading, 1 On this reader */
    int page[2];
    /* Reading: the last Refresh (RD_JOB_SYNC_ALL with tag gen) */
    uint32_t gen;
    bool syncing, synced;
    char err[240];
    /* downloaded */
    dl_t *dl;
    int ndl;
    bool dl_stale;
    int dl_sort; /* dl_sort_t */
    bool shown;  /* shown at least once: closing a book keeps the tab */
    /* covers */
    bool covers_pending;     /* an RD_JOB_COVERS job is queued or running */
    int64_t covers_off_until; /* it failed for the network: no new job before this (mono ms) */
    /* rows of the page drawn last whose thumbnail isn't on the card (no file to look for) */
    bool row_missing[SLOTS_MAX];
    int grid; /* On this reader as a cover grid: 1, a list: 0, not read from NVS yet: -1 */
} L = {.dl_stale = true, .dl_sort = -1, .grid = -1};

/* The Continue reading panel's book, chosen at each rescan of the card. */
static struct {
    bool valid;
    char id[ABS_ID_LEN];
    char chapter[96];
    char line[96]; /* "47% read · 5 h 10 min left" */
} C;

/* Ebooks started elsewhere (RD_JOB_SYNC_ALL), last read first; shown: those not on the card. */
static struct {
    rd_started_item_t *v; /* RD_STARTED_SHOW, PSRAM */
    int n;
    int show[RD_STARTED_SHOW], nshow;
} E;

/* The Reading tab's rows (the panel's book not among them), last read first: >= 0 a book on
 * the card (L.dl index), < 0 a book started elsewhere (-1 - E.show index). Built at each draw
 * from L.dl and E, so a sort of the card or a new sync never leaves it stale. */
static struct {
    int *v; /* MAX_DL + RD_STARTED_SHOW */
    int n;
} R;

/* The search screen. */
#define SEARCH_MAX 25
static struct {
    abs_item_t *items;
    int n, page;
    bool more; /* the server may have more matches than it was asked for */
    bool busy;
    uint32_t gen;
    char q[72];
    char err[240];
} S;

extern const ui_screen_t ui_search_screen;
static void covers_page_changed(void);

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* On this reader shown as a cover grid (not the search screen, which is a list). */
static bool grid(void)
{
    if (L.grid < 0) {
        L.grid = rd_settings_get_int("dl_grid", 0) ? 1 : 0;
    }
    return L.tab == 1 && L.grid == 1;
}

static int dl_sort(void)
{
    if (L.dl_sort < 0) {
        const int v = rd_settings_get_int("dl_sort", DL_RECENT);
        L.dl_sort = v >= 0 && v < DL_SORTS ? v : DL_RECENT;
    }
    return L.dl_sort;
}

static bool is_epub(const abs_item_t *it)
{
    return strcasecmp(it->ebook_format, "epub") == 0;
}

static const dl_t *find_dl(const char *id)
{
    for (int i = 0; i < L.ndl; i++) {
        if (strcmp(L.dl[i].it.id, id) == 0) {
            return &L.dl[i];
        }
    }
    return NULL;
}

/* ---- started elsewhere ---- */

static void started_pick(void)
{
    E.nshow = 0;
    for (int i = 0; i < E.n; i++) {
        if (!find_dl(E.v[i].item.id)) {
            E.show[E.nshow++] = i;
        }
    }
    ESP_LOGI(TAG, "started elsewhere: %d", E.nshow); /* the emulator pages by it */
}

static void started_set(const rd_started_item_t *v, int n)
{
    if (!E.v) {
        E.v = heap_caps_calloc(RD_STARTED_SHOW, sizeof(*E.v), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    E.n = !E.v ? 0 : n < RD_STARTED_SHOW ? n : RD_STARTED_SHOW;
    if (E.n > 0) {
        memcpy(E.v, v, (size_t)E.n * sizeof(*E.v));
    }
}

/* Marked finished or unread here: no longer one to continue. */
static void started_drop(const char *id)
{
    int n = 0;
    for (int i = 0; i < E.n; i++) {
        if (strcmp(E.v[i].item.id, id) != 0) {
            if (n != i) {
                E.v[n] = E.v[i];
            }
            n++;
        }
    }
    E.n = n;
}

static const rd_started_item_t *find_started(const char *id)
{
    for (int i = 0; i < E.nshow; i++) {
        if (strcmp(E.v[E.show[i]].item.id, id) == 0) {
            return &E.v[E.show[i]];
        }
    }
    return NULL;
}

/* ---- the card ---- */

static int cmp_dl(const void *a, const void *b)
{
    const dl_t *x = a, *y = b;
    switch (dl_sort()) {
    case DL_RECENT: return rd_progress_cmp_recent(x->recent, x->it.title, y->recent, y->it.title);
    case DL_AUTHOR: {
        const int c = strcasecmp(x->it.author, y->it.author);
        return c ? c : strcasecmp(x->it.title, y->it.title);
    }
    case DL_ADDED:
        return x->it.added_at < y->it.added_at ? 1 : x->it.added_at > y->it.added_at ? -1 : 0;
    default:
        return strcasecmp(x->it.title, y->it.title);
    }
}

/* progress.json: the position, finished, and when it was last read. downloaded_at: meta.json's,
 * kept in recent until the book is first opened. */
static void read_progress(dl_t *d, int64_t downloaded_at)
{
    char path[200];
    rd_progress_t p;
    rd_app_book_path(d->it.id, "progress.json", path, sizeof(path));
    rd_app_files_lock();
    const int rc = rd_progress_load(path, &p);
    rd_app_files_unlock();
    d->progress = 0;
    d->finished = false;
    d->has_pos = false;
    d->read_at = 0;
    int64_t at = 0;
    if (rc == 0 && p.exists) {
        d->progress = p.progress;
        d->finished = p.is_finished;
        at = rd_progress_last_read(&p);
        d->read_at = at;
        /* hidden: "Remove from Continue" on the server; respected here too */
        d->has_pos = !p.hidden && (p.locator[0] || p.ebook_location[0] || p.progress > 0);
    }
    if (downloaded_at > at) {
        at = downloaded_at;
    }
    if (at > d->recent) {
        d->recent = at;
    }
}

static void read_meta(const char *id, dl_t *d)
{
    memset(d, 0, sizeof(*d));
    snprintf(d->it.id, sizeof(d->it.id), "%s", id);
    snprintf(d->it.title, sizeof(d->it.title), "%s", id);
    snprintf(d->it.ebook_format, sizeof(d->it.ebook_format), "epub");
    d->it.ebook_size = -1;
    char path[200];
    rd_app_book_path(id, "meta.json", path, sizeof(path));
    char *txt = rd_fs_read_all(path, 8192, NULL);
    cJSON *o = txt ? cJSON_Parse(txt) : NULL;
    free(txt);
    if (o) {
        const cJSON *v;
        if (cJSON_IsString(v = cJSON_GetObjectItem(o, "title")) && v->valuestring[0]) {
            snprintf(d->it.title, sizeof(d->it.title), "%s", v->valuestring);
        }
        if (cJSON_IsString(v = cJSON_GetObjectItem(o, "author"))) {
            snprintf(d->it.author, sizeof(d->it.author), "%s", v->valuestring);
        }
        if (cJSON_IsString(v = cJSON_GetObjectItem(o, "format")) && v->valuestring[0]) {
            snprintf(d->it.ebook_format, sizeof(d->it.ebook_format), "%s", v->valuestring);
        }
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "size"))) {
            d->it.ebook_size = (int64_t)v->valuedouble;
        }
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "addedAt"))) {
            d->it.added_at = (int64_t)v->valuedouble;
        }
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "downloadedAt"))) {
            d->recent = (int64_t)v->valuedouble; /* read_progress keeps the later of the two */
        }
        cJSON_Delete(o);
    }
    read_progress(d, d->recent);
}

static int find_dl_index(const char *id)
{
    for (int i = 0; i < L.ndl; i++) {
        if (strcmp(L.dl[i].it.id, id) == 0) {
            return i;
        }
    }
    return -1;
}

/* ---- Continue reading ---- */

/* A book's position: the open book's from memory (the page on screen; progress.json may be
 * up to 10 s behind), else progress.json. exists=false when there is none. */
static void load_position(const char *id, rd_progress_t *p)
{
    if (rd_app_book_snapshot(id, p, NULL)) {
        return;
    }
    char path[200];
    rd_app_book_path(id, "progress.json", path, sizeof(path));
    rd_app_files_lock();
    const int rc = rd_progress_load(path, p);
    rd_app_files_unlock();
    if (rc != 0) {
        memset(p, 0, sizeof(*p));
    }
}

/* The panel's book: the one a wake reopens (last_book) when it is on the card, has a position
 * and isn't finished; else the one read last (here or, synced, on another device). */
static const dl_t *continue_book(void)
{
    char last[ABS_ID_LEN];
    rd_settings_get_str("last_book", last, sizeof(last));
    const dl_t *d = last[0] ? find_dl(last) : NULL;
    if (d && d->has_pos && !d->finished && is_epub(&d->it)) {
        return d;
    }
    const dl_t *best = NULL;
    for (int i = 0; i < L.ndl; i++) {
        const dl_t *x = &L.dl[i];
        if (x->has_pos && !x->finished && is_epub(&x->it) && (!best || x->read_at > best->read_at)) {
            best = x;
        }
    }
    return best;
}

/* What the panel says, worked out once per rescan: the chapter and the words left come from
 * book.idx (no chapter file is read), the time from the pace the reader has learnt. */
static void continue_pick(void)
{
    const dl_t *d = continue_book();
    C.valid = d != NULL;
    ESP_LOGI(TAG, "continue reading: %s", d ? d->it.id : "none"); /* the emulator pages by it */
    if (!d) {
        return;
    }
    snprintf(C.id, sizeof(C.id), "%s", d->it.id);
    rd_progress_t p;
    load_position(d->it.id, &p);
    char cache[200];
    rd_app_book_path(d->it.id, "cache", cache, sizeof(cache));
    rd_bookinfo_t info;
    uint32_t secs = 0;
    C.chapter[0] = '\0';
    if (rd_bookinfo_read(cache, p.locator, p.progress, &info)) {
        rd_pace_t pace;
        rd_pace_unpack(rd_settings_get_int("pace", 0), &pace);
        secs = info.words_left ? rd_pace_seconds(&pace, info.words_left) : 0;
        snprintf(C.chapter, sizeof(C.chapter), "%s", info.chapter);
    }
    rd_bookinfo_progress_text(p.progress, false, secs, C.line, sizeof(C.line));
}

/* The books on the card. Books seen by the last scan keep their meta.json (written once, at
 * download) and only read progress.json again; new folders are checked and read whole. */
static void scan_card(void)
{
    L.dl_stale = false;
    C.valid = false;
    E.nshow = 0; /* no card, nowhere to download to */
    ui_cover_forget_misses(); /* a download may have brought a book-screen cover */
    if (rd_sd_state() != RD_SD_OK) {
        L.ndl = 0;
        return;
    }
    if (!L.dl) {
        L.dl = calloc(MAX_DL, sizeof(dl_t));
        if (!L.dl) {
            return;
        }
    }
    DIR *d = opendir(RD_SD_BOOKS_DIR);
    if (!d) {
        L.ndl = 0;
        return;
    }
    const int64_t t0 = mono_ms();
    for (int i = 0; i < L.ndl; i++) {
        L.dl[i].seen = false;
    }
    const int known = L.ndl;
    int added = 0;
    struct dirent *e;
    char path[200];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') {
            continue;
        }
        const int k = find_dl_index(e->d_name);
        if (k >= 0 && k < known) {
            dl_t *b = &L.dl[k];
            b->seen = true;
            int64_t downloaded = b->recent; /* never below what meta.json said */
            read_progress(b, downloaded);
            continue;
        }
        if (L.ndl >= MAX_DL) {
            continue;
        }
        rd_app_book_path(e->d_name, "book.epub", path, sizeof(path));
        if (!rd_fs_exists(path)) {
            continue; /* a failed download, or a folder made for something else */
        }
        read_meta(e->d_name, &L.dl[L.ndl]);
        L.dl[L.ndl++].seen = true;
        added++;
    }
    closedir(d);
    int n = 0; /* drop the books that are gone (deleted, or the card was changed) */
    for (int i = 0; i < L.ndl; i++) {
        if (L.dl[i].seen) {
            if (n != i) {
                L.dl[n] = L.dl[i];
            }
            n++;
        }
    }
    L.ndl = n;
    qsort(L.dl, (size_t)L.ndl, sizeof(dl_t), cmp_dl);
    continue_pick();
    started_pick();
    ESP_LOGI(TAG, "%d book(s) on the card (%d new, %lld ms)", L.ndl, added, (long long)(mono_ms() - t0));
}

void ui_library_card_changed(void)
{
    L.dl_stale = true;
}

/* A rescan only reads progress.json again for a book it knows, so a removed book is forgotten
 * here: its folder may come back before the next rescan without book.epub (Download again on
 * its page, then a dropped connection keeps the .part), and it would still be listed as on
 * the card, and missing from Reading as a book started elsewhere. */
void ui_library_book_removed(const char *item_id)
{
    const int k = find_dl_index(item_id);
    if (k >= 0) {
        memmove(&L.dl[k], &L.dl[k + 1], (size_t)(L.ndl - k - 1) * sizeof(dl_t));
        L.ndl--;
    }
    L.dl_stale = true;
}

void ui_library_sleep_book(const char *item_id, const char *title, ui_sleep_book_t *out)
{
    memset(out, 0, sizeof(*out));
    out->percent = -1;
    snprintf(out->title, sizeof(out->title), "%s", title ? title : "");
    if (!item_id || !item_id[0] || rd_sd_state() != RD_SD_OK) {
        return;
    }
    if (!out->title[0]) {
        static dl_t one; /* off the UI task's stack: an item record is large */
        const dl_t *d = find_dl(item_id);
        if (!d) {
            read_meta(item_id, &one);
            d = &one;
        }
        if (strcmp(d->it.title, item_id) != 0) { /* read_meta's stand-in when meta.json has none */
            snprintf(out->title, sizeof(out->title), "%s", d->it.title);
        }
    }
    rd_progress_t p;
    load_position(item_id, &p);
    if (!p.exists) {
        return; /* never opened: the cover and the title say enough */
    }
    rd_bookinfo_progress_text(p.progress, p.is_finished, 0, out->progress, sizeof(out->progress));
    out->percent = p.is_finished ? 100 : (int)(p.progress * 100.0 + 1e-6);
    char cache[200];
    rd_app_book_path(item_id, "cache", cache, sizeof(cache));
    rd_bookinfo_t info;
    if (!p.is_finished && rd_bookinfo_read(cache, p.locator, p.progress, &info)) {
        snprintf(out->chapter, sizeof(out->chapter), "%s", info.chapter);
    }
}

/* ---- the server ---- */

static bool online(void)
{
    return !L.offline && rd_app()->signed_in;
}

/* Refresh: every downloaded book's position, and the books started elsewhere (Reading's rows),
 * unless a book is open (its record lives in RAM). */
static void refresh_server(void)
{
    if (!online() || ui_reader_is_open()) {
        return;
    }
    L.err[0] = '\0';
    const rd_job_t s = {.kind = RD_JOB_SYNC_ALL, .tag = ++L.gen};
    if (rd_net_submit(&s)) {
        L.syncing = true;
    }
}

/* ---- drawing ---- */

static void draw_cell_text(const EpdFont *f, int x0, int y, const char *s)
{
    const int w = gfx_text_width(f, s);
    if (w <= CELL_W - 8) {
        gfx_text(f, x0 + (CELL_W - w) / 2, y, s, GFX_INK);
    } else {
        gfx_text_fit(f, x0 + 4, y, CELL_W - 8, s, GFX_INK);
    }
}

/* On this reader's order. */
static const char *sort_label(void)
{
    switch (dl_sort()) {
    case DL_RECENT: return "Recent";
    case DL_AUTHOR: return "By author";
    case DL_ADDED: return "Newest";
    default: return "By title";
    }
}

/* Returns false when the row's thumbnail isn't on the card. */
static bool draw_row(int y, const abs_item_t *it, int idx, const dl_t *dl)
{
    const bool ok = is_epub(it);
    const rd_started_item_t *el;
    char right[48];
    if (!ok) {
        char fmt[8];
        snprintf(fmt, sizeof(fmt), "%s", it->ebook_format[0] ? it->ebook_format : "?");
        for (char *p = fmt; *p; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
        snprintf(right, sizeof(right), "%s: can't open", fmt);
    } else if (dl && dl->finished) {
        snprintf(right, sizeof(right), "Finished");
    } else if (dl) {
        char pct[24];
        rd_bookinfo_progress_text(dl->progress, false, 0, pct, sizeof(pct)); /* as the panel says it */
        snprintf(right, sizeof(right), "Downloaded \xc2\xb7 %s", pct);
    } else if ((el = find_started(it->id)) != NULL) {
        char pct[24];
        rd_bookinfo_progress_text(el->progress, false, 0, pct, sizeof(pct));
        snprintf(right, sizeof(right), "Not here yet \xc2\xb7 %s", pct);
    } else {
        right[0] = '\0';
    }
    const bool cover = ui_cover_draw(it->id, RD_COVER_THUMB, (EpdRect){THUMB_X, y + THUMB_DY, RD_THUMB_W, RD_THUMB_H});
    /* Unsupported books: Regular weight (grey doesn't show on this panel) and the note. */
    gfx_text_fit(ok ? TEXT_B : TEXT, TEXT_X, y + 34, TEXT_W, it->title, GFX_INK);
    const int rw = gfx_text_width(ok && dl ? TEXT_B : TEXT, right);
    gfx_text(ok && dl ? TEXT_B : TEXT, W - MARGIN - rw, y + 70, right, GFX_INK);
    gfx_text_fit(TEXT, TEXT_X, y + 70, TEXT_W - rw - 16, it->author, GFX_INK);
    gfx_hline(MARGIN, y + ITEM_H - 1, LIST_W, 0x00);
    ui_hit((EpdRect){0, y, W, ITEM_H}, A_ROW, idx, true);
    return cover;
}

/* Grid / List as a square button with the picture of what a tap switches to (as Kindle's
 * library does): nine small covers, or three lines. A word would not fit beside Sort. */
static void draw_view_button(EpdRect r)
{
    gfx_frame(r, 0x00);
    const int x0 = r.x + (r.width - 22) / 2, y0 = r.y + (r.height - 22) / 2;
    for (int i = 0; i < 3; i++) {
        if (grid()) {
            gfx_fill((EpdRect){x0, y0 + 2 + i * 8, 22, 3}, 0x00); /* list lines */
        } else {
            for (int j = 0; j < 3; j++) {
                gfx_fill((EpdRect){x0 + j * 8, y0 + i * 8, 6, 6}, 0x00); /* covers */
            }
        }
    }
    ui_hit(r, A_VIEW, 0, true);
}

static void draw_tabs(void)
{
    const char *names[2] = {"Reading", "On this reader"};
    int x = MARGIN;
    for (int t = 0; t < 2; t++) {
        const EpdFont *f = t == L.tab ? TEXT_B : TEXT;
        const int tw = gfx_text_width(f, names[t]);
        gfx_text(f, x, TAB_Y + 36, names[t], GFX_INK);
        if (t == L.tab) {
            gfx_fill((EpdRect){x, TAB_Y + 46, tw, 5}, 0x00);
        }
        ui_hit((EpdRect){x - 10, TAB_Y, tw + 20, TAB_H}, A_TAB, t, false);
        x += tw + 34;
    }
    if (L.tab == 1) {
        const char *sl = sort_label();
        const int sw = gfx_text_width(TEXT, sl) + 24;
        ui_button((EpdRect){W - MARGIN - sw, TAB_Y + 6, sw, 44}, sl, A_SORT, 0, false);
        draw_view_button((EpdRect){W - MARGIN - sw - 8 - 44, TAB_Y + 6, 44, 44});
    }
    gfx_hline(0, TAB_Y + TAB_H, W, 0x00);
}

static int pages_of(int n)
{
    return n <= 0 ? 1 : (n + ROWS - 1) / ROWS;
}

/* Slots on a page of the tab shown: rows, or grid cells. */
static int per_page(void)
{
    return grid() ? GRID_N : ROWS;
}

/* Books started elsewhere that this tab shows: Reading, with the server. */
static int started_n(void)
{
    return L.tab == 0 && online() ? E.nshow : 0;
}

/* The panel shows a book started elsewhere (Reading, no book on the card in progress). */
static bool panel_elsewhere(void)
{
    return !C.valid && started_n() > 0;
}

static bool panel_shown(void)
{
    return C.valid || panel_elsewhere();
}

static int64_t entry_read_at(int e)
{
    return e >= 0 ? L.dl[e].read_at : E.v[E.show[-1 - e]].read_at;
}

static const abs_item_t *entry_item(int e)
{
    return e >= 0 ? &L.dl[e].it : &E.v[E.show[-1 - e]].item;
}

static int cmp_entry(const void *a, const void *b)
{
    const int x = *(const int *)a, y = *(const int *)b;
    return rd_progress_cmp_recent(entry_read_at(x), entry_item(x)->title, entry_read_at(y), entry_item(y)->title);
}

/* Reading's rows: the books in progress on the card and the ones started elsewhere (with the
 * server), less the panel's book, last read first. */
static void reading_build(void)
{
    R.n = 0;
    if (!R.v) {
        /* ~4 KB: PSRAM, as plain calloc would take it from internal RAM */
        R.v = heap_caps_calloc(MAX_DL + RD_STARTED_SHOW, sizeof(*R.v), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!R.v) {
            return;
        }
    }
    for (int i = 0; i < L.ndl; i++) {
        const dl_t *d = &L.dl[i];
        if (d->has_pos && !d->finished && is_epub(&d->it) && !(C.valid && strcmp(d->it.id, C.id) == 0)) {
            R.v[R.n++] = i;
        }
    }
    for (int i = panel_elsewhere() ? 1 : 0; i < started_n(); i++) {
        R.v[R.n++] = -1 - i;
    }
    qsort(R.v, (size_t)R.n, sizeof(*R.v), cmp_entry);
}

/* Slots taken at the top of a tab's first page: the Continue reading panel (two rows, or the
 * grid's first row; 0: no panel). The slots count it as items before the first book, so every
 * page but the first is full. */
static int lead(void)
{
    if (!panel_shown()) {
        return 0;
    }
    return grid() ? GRID_COLS : PANEL_SLOTS;
}

/* Books listed under the panel by the tab shown. */
static int tab_count(void)
{
    return L.tab == 0 ? R.n : L.ndl;
}

static int tab_pages(int n)
{
    n += lead();
    return n <= 0 ? 1 : (n + per_page() - 1) / per_page();
}

/* The item index shown in slot i of page `page` of a tab, or < 0 for a panel slot. */
static int slot_item(int page, int i)
{
    return page * per_page() + i - lead();
}

static const dl_t *panel_book(void)
{
    return C.valid ? find_dl(C.id) : NULL;
}

static const rd_started_item_t *panel_started(void)
{
    return panel_elsewhere() ? &E.v[E.show[0]] : NULL;
}

static void draw_message(const char *msg)
{
    const int top = L.page[L.tab] == 0 && lead() ? PANEL_SLOTS : 0;
    const int y = LIST_Y + top * ITEM_H + 50; /* under the panel */
    gfx_wrap(TEXT, MARGIN, y, LIST_W, msg, GFX_INK, 0, 6);
}

/* The panel: cover, "Continue reading" with a bar of the progress, title (two lines at most),
 * author, chapter (when the title left room), "% read" and the time left. For a book started
 * elsewhere the bottom line says that a tap leads to its download. Returns false when its cover
 * isn't on the card. */
static bool draw_panel(void)
{
    const dl_t *d = panel_book();
    const rd_started_item_t *el = panel_started();
    if (!d && !el) {
        return true;
    }
    const abs_item_t *it = d ? &d->it : &el->item;
    const double progress = d ? d->progress : el->progress;
    char line[96];
    if (d) {
        snprintf(line, sizeof(line), "%s", C.line);
    } else {
        char pct[24];
        rd_bookinfo_progress_text(progress, false, 0, pct, sizeof(pct));
        snprintf(line, sizeof(line), "%s \xc2\xb7 tap to download", pct);
    }
    const EpdRect box = PANEL_BOX;
    gfx_frame(box, 0x00);
    const bool cover = ui_cover_draw_medium(it->id, PANEL_COVER);
    const int x = PANEL_TEXT_X, tw = PANEL_TEXT_W;
    const char *label = "Continue reading";
    gfx_text(TEXT_B, x, box.y + 31, label, GFX_INK);
    const int bx = x + gfx_text_width(TEXT_B, label) + 16;
    if (x + tw - bx >= 60) {
        ui_progress_bar((EpdRect){bx, box.y + 15, x + tw - bx, 18}, (long)(progress * 1000), 1000);
    }
    int y = box.y + 63;
    const int lines = gfx_wrap(TEXT_B, x, y, tw, it->title, GFX_INK, 0, 2);
    y += (lines >= 2 ? 2 : 1) * LH;
    const int last = box.y + 153; /* the progress line's baseline: always the bottom one */
    if (it->author[0] && y < last) {
        gfx_text_fit(TEXT, x, y, tw, it->author, GFX_INK);
        y += LH;
    }
    if (d && C.chapter[0] && y < last) {
        gfx_text_fit(TEXT, x, y, tw, C.chapter, GFX_INK);
    }
    gfx_text_fit(TEXT, x, last, tw, line, GFX_INK);
    ui_hit((EpdRect){0, LIST_Y, W, PANEL_SLOTS * ITEM_H}, A_CONTINUE, 0, true);
    return cover;
}

/* Row i of the page shown (the search screen's, or the tab's), or NULL. */
static const abs_item_t *page_item(int i)
{
    if (ui_top() == &ui_search_screen) {
        const int k = S.page * ROWS + i;
        return S.items && k < S.n ? &S.items[k] : NULL;
    }
    const int k = slot_item(L.page[L.tab], i);
    if (k < 0) {
        if (i == 0) { /* the panel's cover counts as row 0's */
            const dl_t *d = panel_book();
            const rd_started_item_t *el = panel_started();
            return d ? &d->it : el ? &el->item : NULL;
        }
        return NULL;
    }
    if (L.tab == 0) {
        return k < R.n ? entry_item(R.v[k]) : NULL;
    }
    return k < L.ndl ? &L.dl[k].it : NULL;
}

/* Ask for the thumbnails the page drawn last lacks (one job at a time; known misses skipped;
 * a row that drew its cover needs nothing). */
static void request_covers(void)
{
    if (!online() || L.covers_pending || mono_ms() < L.covers_off_until || rd_sd_state() != RD_SD_OK) {
        return;
    }
    char (*ids)[ABS_ID_LEN] = NULL;
    int n = 0;
    for (int i = 0; i < SLOTS_MAX; i++) {
        const abs_item_t *it = page_item(i);
        if (!it || !it->id[0] || !L.row_missing[i] || rd_net_no_cover(it->id)) {
            continue;
        }
        if (!ids && !(ids = calloc(SLOTS_MAX, ABS_ID_LEN))) {
            return;
        }
        snprintf(ids[n++], ABS_ID_LEN, "%s", it->id);
    }
    if (!n) {
        return;
    }
    const rd_job_t j = {.kind = RD_JOB_COVERS, .ids = ids, .nids = n};
    if (rd_net_submit(&j)) {
        L.covers_pending = true;
    } else {
        free(ids);
    }
}

/* The page changed: the running cover job is for a page no longer shown. */
static void covers_page_changed(void)
{
    memset(L.row_missing, 0, sizeof(L.row_missing)); /* until the new page is drawn */
    if (L.covers_pending) {
        rd_net_covers_abandon();
    }
}

static void note_row(int i, bool drew_cover)
{
    if (i >= 0 && i < SLOTS_MAX) {
        L.row_missing[i] = !drew_cover;
    }
}

/* Cell i of a grid page (the panel, when shown, is the first row of the first page): the
 * half-size cover, the title and "% read". Returns false when the cover isn't on the card. */
static bool draw_cell(int i, const dl_t *d, int k)
{
    const int r = i / GRID_COLS, c = i % GRID_COLS;
    const bool under_panel = L.page[1] == 0 && lead();
    const int y0 = under_panel ? LIST_Y + PANEL_SLOTS * ITEM_H + (r - 1) * CELL_H : LIST_Y + r * CELL_H;
    const int x0 = MARGIN + c * CELL_W;
    const EpdRect box = {x0 + (CELL_W - RD_MEDIUM_W) / 2, y0 + 10, RD_MEDIUM_W, RD_MEDIUM_H};
    const bool cover = ui_cover_draw_medium(d->it.id, box);
    char line[32];
    if (d->finished) {
        snprintf(line, sizeof(line), "Finished");
    } else if (d->has_pos) {
        rd_bookinfo_progress_text(d->progress, false, 0, line, sizeof(line));
    } else {
        snprintf(line, sizeof(line), "Not started");
    }
    draw_cell_text(TEXT_B, x0, y0 + RD_MEDIUM_H + 40, d->it.title);
    draw_cell_text(TEXT, x0, y0 + RD_MEDIUM_H + 40 + LH, line);
    ui_hit((EpdRect){x0, y0, CELL_W, CELL_H}, A_ROW, k, true);
    return cover;
}

static void lib_draw(void)
{
    if (L.dl_stale) {
        scan_card();
    }
    reading_build();
    char sub[160];
    if (L.tab == 0) {
        const int n = R.n + (panel_shown() ? 1 : 0);
        if (n > 0) {
            snprintf(sub, sizeof(sub), "%d in progress", n);
        } else {
            snprintf(sub, sizeof(sub), "Nothing in progress");
        }
    } else {
        snprintf(sub, sizeof(sub), "%d downloaded", L.ndl);
    }
    ui_header("Books", sub);
    if (online()) {
        ui_button(SEARCH_BTN, "Search", A_SEARCH, 0, false);
    }
    memset(L.row_missing, 0, sizeof(L.row_missing));
    draw_tabs();
    /* The page left last may be past the end now (its books deleted, finished, or moved into
     * the panel): the last page that has books, before anything of it is drawn. */
    const int pages = L.tab == 0 ? (R.n == 0 && !panel_shown() ? 1 : tab_pages(R.n))
                                 : (L.ndl == 0 ? 1 : tab_pages(L.ndl));
    if (L.page[L.tab] >= pages) {
        L.page[L.tab] = pages - 1;
    }
    if (L.page[L.tab] == 0 && lead()) {
        note_row(0, draw_panel());
    }
    if (L.tab == 0) {
        if (R.n == 0 && !panel_shown()) {
            if (!online()) {
                draw_message(L.offline ? "Nothing in progress on this reader. Your downloaded books are under "
                                         "On this reader; Search needs Wi-Fi."
                                       : "Not signed in.");
            } else if (L.syncing) {
                draw_message("Looking for the books you're reading\xe2\x80\xa6");
            } else if (L.err[0]) {
                draw_message(L.err);
            } else {
                draw_message("Nothing in progress. Tap Search to find a book, or open one under On this reader.");
            }
        } else {
            for (int i = 0; i < ROWS; i++) {
                const int k = slot_item(L.page[0], i);
                if (k >= R.n) {
                    break;
                }
                if (k >= 0) {
                    const int e = R.v[k];
                    note_row(i, draw_row(LIST_Y + i * ITEM_H, entry_item(e), k, e >= 0 ? &L.dl[e] : NULL));
                }
            }
        }
    } else {
        if (L.ndl == 0) {
            draw_message(rd_sd_state() == RD_SD_OK
                             ? "Nothing downloaded yet. Search for a book and tap Download on its page."
                             : rd_sd_state_text(rd_sd_state()));
        } else {
            for (int i = 0; i < per_page(); i++) {
                const int k = slot_item(L.page[1], i);
                if (k >= L.ndl) {
                    break;
                }
                if (k >= 0) {
                    note_row(i, grid() ? draw_cell(i, &L.dl[k], k)
                                       : draw_row(LIST_Y + i * ITEM_H, &L.dl[k].it, k, &L.dl[k]));
                }
            }
        }
    }
    const int bw = 140, bh = ROW_H - 8;
    ui_button((EpdRect){MARGIN, ROW_Y, bw, bh}, "Settings", A_STATUS, 0, false);
    if (L.tab == 0 && online()) {
        ui_button((EpdRect){W - MARGIN - bw, ROW_Y, bw, bh}, "Refresh", A_REFRESH, 0, false);
    }
    ui_pager(L.page[L.tab], pages, A_PREV, A_NEXT);
    request_covers();
}

/* ---- input ---- */

static void go_page(int delta)
{
    const int pages = tab_pages(tab_count()); /* as drawn last: R is built at each draw */
    const int p = L.page[L.tab] + delta;
    if (p < 0 || p >= pages) {
        return;
    }
    L.page[L.tab] = p;
    covers_page_changed();
    ui_invalidate();
}

/* Switching tabs draws what is known: the card is read again only when something changed
 * (ui_library_card_changed, a sync), not on every switch. */
static void set_tab(int tab)
{
    if (tab != L.tab) {
        L.tab = tab;
        covers_page_changed();
    }
}

/* On this reader's order: the card's own, no server request, works offline. */
static void sort_pressed(void)
{
    if (L.tab != 1) {
        return;
    }
    L.dl_sort = (dl_sort() + 1) % DL_SORTS;
    rd_settings_set_int("dl_sort", L.dl_sort);
    qsort(L.dl, (size_t)L.ndl, sizeof(dl_t), cmp_dl);
    L.page[1] = 0;
    covers_page_changed();
    ESP_LOGI(TAG, "on this reader: sort %d (%s)", L.dl_sort, sort_label());
}

static void search_typed(const char *text, void *ctx);

static void search_open(void)
{
    ui_text_input("Search", "A word from the title. The server's ebooks that match are listed.",
                  S.q, false, (int)sizeof(S.q) - 1, false, search_typed, NULL);
}

static void lib_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_TAB: set_tab(arg); break;
    case A_SORT: sort_pressed(); break;
    case A_SEARCH: search_open(); return;
    case A_ROW:
        if (L.tab == 0 && arg >= 0 && arg < R.n) {
            const int e = R.v[arg];
            if (e >= 0) {
                ui_reader_open(L.dl[e].it.id); /* in progress: at its place */
            } else {
                ui_detail_open(entry_item(e)); /* not here yet: Download is there */
            }
        } else if (L.tab == 1 && arg >= 0 && arg < L.ndl) {
            ui_detail_open(&L.dl[arg].it);
        }
        break;
    case A_PREV: go_page(-1); break;
    case A_NEXT: go_page(1); break;
    case A_STATUS: ui_status_open(); break;
    case A_REFRESH:
        if (L.syncing) {
            ui_toast("Already refreshing"); /* a second tap queued a whole second sync */
            break;
        }
        refresh_server();
        if (L.syncing && (R.n > 0 || panel_shown())) {
            ui_toast("Refreshing\xe2\x80\xa6"); /* the empty list says it itself */
        }
        break;
    case A_VIEW:
        L.grid = grid() ? 0 : 1;
        rd_settings_set_int("dl_grid", L.grid);
        L.page[1] = 0;
        covers_page_changed();
        ESP_LOGI(TAG, "on this reader: %s", L.grid ? "grid" : "list");
        break;
    case A_CONTINUE:
        if (C.valid) {
            ui_reader_open(C.id); /* at its place: the reader takes progress.json's position */
        } else if (panel_started()) {
            ui_detail_open(&panel_started()->item); /* Download is there */
        }
        break;
    default:
        break;
    }
}

static bool lib_gesture(gesture_kind_t k, int x, int y)
{
    (void)x;
    (void)y;
    switch (k) {
    case GESTURE_SWIPE_UP: go_page(1); return true;
    case GESTURE_SWIPE_DOWN: go_page(-1); return true;
    case GESTURE_SWIPE_LEFT:
    case GESTURE_SWIPE_RIGHT:
        set_tab(1 - L.tab);
        ui_invalidate();
        return true;
    default: return false;
    }
}

/* Covers for the library's page or the search screen's (whichever is on top): the library
 * stays in the stack under the search screen, so it hears every result. */
static void covers_done(const rd_job_result_t *r)
{
    L.covers_pending = false;
    if (r->err != ABS_OK && r->err != ABS_ERR_CANCELLED) {
        L.covers_off_until = mono_ms() + COVERS_BACKOFF_MS; /* offline: placeholders for now */
    }
    const ui_screen_t *top = ui_top();
    if (top != &ui_library_screen && top != &ui_search_screen) {
        return;
    }
    if (r->count > 0) {
        /* Only the thumbnail column: a light partial update that doesn't count towards the
         * clean refresh budget. Its draw asks for anything still missing. */
        const int y = top == &ui_search_screen ? S_LIST_Y : LIST_Y;
        if (top == &ui_library_screen && grid()) {
            ui_invalidate_area((EpdRect){0, LIST_Y, W, LIST_BOTTOM - LIST_Y}); /* every cell's cover */
        } else {
            ui_invalidate_area((EpdRect){0, y, TEXT_X - 4, ROWS * ITEM_H});
        }
        if (top == &ui_library_screen && L.page[L.tab] == 0 && lead()) {
            const EpdRect c = PANEL_COVER; /* the panel's cover: the same update, a little wider */
            ui_invalidate_area((EpdRect){c.x - 2, c.y - 2, c.width + 4, c.height + 4});
        }
    } else if (r->err == ABS_ERR_CANCELLED) {
        request_covers(); /* the page that is shown now */
    }
}

static void lib_job(const rd_job_result_t *r)
{
    if (r->kind == RD_JOB_COVERS) {
        covers_done(r);
        return;
    }
    switch (r->kind) {
    case RD_JOB_SYNC_ALL:
        if (L.syncing && r->tag == L.gen) {
            L.syncing = false; /* the answer to Refresh (or to the first show) */
            if (r->err != ABS_OK) {
                snprintf(L.err, sizeof(L.err), "%s: %s", abs_err_str((abs_err_t)r->err), r->detail);
                if (ui_top() == &ui_library_screen && (R.n > 0 || panel_shown())) {
                    ui_toast("%s", L.err); /* the list stays as it was */
                }
            }
        }
        if (r->err == ABS_OK) {
            L.synced = true;
            L.err[0] = '\0';
            L.covers_off_until = 0; /* the server answers: covers may come again */
            L.dl_stale = true;      /* positions may have moved */
            if (r->started) {
                started_set(r->started, r->nstarted);
            }
        }
        ESP_LOGI(TAG, "home: %s", r->err == ABS_OK ? "synced" : "sync failed"); /* the emulator waits for it */
        break;
    case RD_JOB_MARK_REMOTE:
        if (r->err == ABS_OK) {
            started_drop(r->id);
            started_pick();
        }
        break;
    case RD_JOB_DOWNLOAD:
        L.dl_stale = true;
        break;
    case RD_JOB_COVER:
        /* a book's page fetched its big cover: the panel and the grid had noted it missing
         * (the library hears it whether or not the page is still open) */
        if (r->count <= 0) {
            return;
        }
        ui_cover_forget_misses();
        break;
    case RD_JOB_SIGN_IN:
        /* a background sign-in (woke offline into a book, or the server signed us out) */
        if (r->err == ABS_OK && rd_app()->signed_in && L.offline) {
            L.offline = false;
            refresh_server();
        }
        break;
    default:
        return;
    }
    if (ui_top() == &ui_library_screen) {
        ui_invalidate();
    }
}

static void lib_enter(void)
{
    /* a card pulled out and put back while awake: mounted again here (not under a job). The
     * list is read again when that changed whether there is a card; what happened to the
     * books meanwhile (download, delete, a closed book) has marked it already. */
    if (!rd_net_busy()) {
        const rd_sd_state_t before = rd_sd_state();
        rd_app_files_lock();
        const rd_sd_state_t after = rd_sd_check();
        rd_app_files_unlock();
        if (after != before) {
            L.dl_stale = true;
        }
    }
}

const ui_screen_t ui_library_screen = {
    .name = "library",
    .enter = lib_enter,
    .draw = lib_draw,
    .on_hit = lib_hit,
    .on_gesture = lib_gesture,
    .on_job = lib_job,
};

static void show(bool offline, bool refresh)
{
    const bool was_offline = L.offline;
    L.offline = offline || !rd_app()->signed_in;
    /* The first time, and when going on or offline, the tab follows; otherwise (a book was
     * closed) the list comes back on the tab it was opened from. */
    if (!L.shown || L.offline != was_offline || L.offline) {
        L.tab = L.offline ? 1 : 0;
    }
    L.shown = true;
    L.dl_stale = true;
    ui_reset(&ui_library_screen);
    if (refresh && !L.offline && !L.synced && !L.syncing) {
        refresh_server(); /* the books started elsewhere: once, then Refresh */
    }
    if (rd_log_take_restart_note()) {
        ui_toast("The reader restarted after a problem"); /* once; About says which */
    }
}

void ui_library_show(bool offline)
{
    show(offline, true);
}

void ui_library_show_behind(void)
{
    show(false, false);
}

/* ---- search ---- */

static void search_start(void)
{
    S.err[0] = '\0';
    S.n = 0;
    S.page = 0;
    S.more = false;
    S.busy = false;
    S.gen++;
    covers_page_changed();
    if (!online()) {
        snprintf(S.err, sizeof(S.err), "%s",
                 L.offline ? "Offline: searching needs Wi-Fi and the server. Your downloaded books are "
                             "under On this reader."
                           : "Not signed in.");
        return;
    }
    rd_job_t j = {.kind = RD_JOB_SEARCH, .tag = S.gen};
    snprintf(j.text, sizeof(j.text), "%s", S.q);
    if (rd_net_submit(&j)) {
        S.busy = true;
    } else {
        snprintf(S.err, sizeof(S.err), "The reader is busy. Try again in a moment.");
    }
}

/* The keyboard is gone: text is what was typed, NULL when it was left with Back. */
static void search_typed(const char *text, void *ctx)
{
    (void)ctx;
    if (!text) {
        return; /* back where it was: the library, or the last results */
    }
    /* the server matches the words as typed; spaces around them only miss */
    while (*text == ' ') {
        text++;
    }
    snprintf(S.q, sizeof(S.q), "%s", text);
    for (size_t n = strlen(S.q); n > 0 && S.q[n - 1] == ' '; n--) {
        S.q[n - 1] = '\0';
    }
    if (!S.q[0]) {
        return;
    }
    if (ui_top() != &ui_search_screen) {
        ui_push(&ui_search_screen);
    }
    search_start();
    ui_invalidate();
}

static int search_pages(void)
{
    return pages_of(S.n);
}

static void search_draw(void)
{
    if (L.dl_stale) {
        scan_card(); /* back from a book's screen: its Downloaded mark */
    }
    char sub[160];
    if (S.busy) {
        snprintf(sub, sizeof(sub), "Looking for \"%.60s\"\xe2\x80\xa6", S.q);
    } else if (S.n > 0) {
        snprintf(sub, sizeof(sub), "\"%.60s\" \xc2\xb7 %d%s %s", S.q, S.n, S.more ? "+" : "",
                 S.n == 1 ? "ebook" : "ebooks");
    } else {
        snprintf(sub, sizeof(sub), "\"%.60s\"", S.q);
    }
    ui_header("Search", sub);
    memset(L.row_missing, 0, sizeof(L.row_missing));
    if (S.err[0]) {
        gfx_wrap(TEXT, MARGIN, S_LIST_Y + 50, LIST_W, S.err, GFX_INK, 0, 8);
    } else if (S.busy) {
        gfx_wrap(TEXT, MARGIN, S_LIST_Y + 50, LIST_W, "Searching\xe2\x80\xa6", GFX_INK, 0, 2);
    } else if (S.n == 0) {
        char msg[200];
        snprintf(msg, sizeof(msg),
                 "No ebooks match \"%.60s\". Try fewer letters, or another word from the title.", S.q);
        gfx_wrap(TEXT, MARGIN, S_LIST_Y + 50, LIST_W, msg, GFX_INK, 0, 6);
    } else {
        if (S.page >= search_pages()) {
            S.page = search_pages() - 1;
        }
        const int first = S.page * ROWS;
        for (int i = 0; i < ROWS && first + i < S.n; i++) {
            note_row(i, draw_row(S_LIST_Y + i * ITEM_H, &S.items[first + i], first + i,
                                 find_dl(S.items[first + i].id)));
        }
        if (S.more && S.page == search_pages() - 1 && first + ROWS > S.n) {
            /* room under the last rows: say how to find the rest */
            const int y = S_LIST_Y + (S.n - first) * ITEM_H + 40;
            if (y < LIST_BOTTOM - 20) {
                gfx_wrap(TEXT, MARGIN, y, LIST_W, "There may be more: type more of the title to narrow it.",
                         GFX_INK, 0, 2);
            }
        }
    }
    const int bw = 180, bh = ROW_H - 8;
    ui_button((EpdRect){MARGIN, ROW_Y, bw, bh}, "New search", A_SEARCH_AGAIN, 0, false);
    if (S.err[0] && online()) {
        ui_button((EpdRect){W - MARGIN - 140, ROW_Y, 140, bh}, "Retry", A_SEARCH_RETRY, 0, true);
    }
    ui_pager(S.page, search_pages(), A_PREV, A_NEXT);
    request_covers();
}

static void search_page(int delta)
{
    const int p = S.page + delta;
    if (p < 0 || p >= search_pages()) {
        return;
    }
    S.page = p;
    covers_page_changed();
    ui_invalidate();
}

static void search_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_ROW:
        if (S.items && arg >= 0 && arg < S.n) {
            ui_detail_open(&S.items[arg]);
        }
        break;
    case A_PREV: search_page(-1); break;
    case A_NEXT: search_page(1); break;
    case A_SEARCH_AGAIN: search_open(); break;
    case A_SEARCH_RETRY: search_start(); break;
    default: break;
    }
}

static bool search_gesture(gesture_kind_t k, int x, int y)
{
    (void)x;
    (void)y;
    switch (k) {
    case GESTURE_SWIPE_UP: search_page(1); return true;
    case GESTURE_SWIPE_DOWN: search_page(-1); return true;
    default: return false;
    }
}

static void search_job(const rd_job_result_t *r)
{
    if (r->kind == RD_JOB_DOWNLOAD || r->kind == RD_JOB_SYNC_ALL) {
        if (ui_top() == &ui_search_screen) {
            ui_invalidate(); /* the "Downloaded" marks (the library under this rescans) */
        }
        return;
    }
    if (r->kind != RD_JOB_SEARCH || r->tag != S.gen) {
        return; /* an older search's answer */
    }
    S.busy = false;
    if (r->err != ABS_OK) {
        snprintf(S.err, sizeof(S.err), "%s: %s", abs_err_str((abs_err_t)r->err), r->detail);
    } else {
        if (!S.items) {
            S.items = calloc(SEARCH_MAX, sizeof(abs_item_t));
        }
        S.n = 0;
        for (int i = 0; S.items && i < r->count && i < SEARCH_MAX; i++) {
            S.items[S.n++] = r->items[i];
        }
        S.more = r->count >= r->total && r->total > 0;
        if (!S.items && r->count > 0) {
            snprintf(S.err, sizeof(S.err), "%s", abs_err_str(ABS_ERR_NOMEM));
        }
        ESP_LOGI(TAG, "search: %d ebook(s)%s", S.n, S.more ? ", maybe more" : "");
    }
    if (ui_top() == &ui_search_screen) {
        ui_invalidate();
    }
}

static void search_leave(void)
{
    /* the results are only for this screen: the memory goes back */
    covers_page_changed();
    free(S.items);
    S.items = NULL;
    S.n = 0;
    S.busy = false;
    S.gen++; /* a search still on its way is dropped */
}

const ui_screen_t ui_search_screen = {
    .name = "search",
    .leave = search_leave,
    .draw = search_draw,
    .on_hit = search_hit,
    .on_gesture = search_gesture,
    .on_job = search_job,
};
