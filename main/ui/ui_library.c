/* Library: the server's ebook items of one library (paged, sorted, "On card" marks,
 * unsupported formats marked), and a Downloaded tab read from the card that works offline.
 * Swipe up/down pages, left/right switches the tab. Refreshing from the server also runs
 * rd_sync_all (positions of every downloaded book). Each tab has its own Sort: the server's
 * list by title, author or date added; the Downloaded tab also "Recent" (its default: the
 * book read last, here or on another device, or downloaded last, comes first), which needs
 * no server. Closing a book comes back to the tab it was opened from.
 *
 * Search (All books tab, top right) opens the on-screen keyboard and lists the library's
 * matching ebooks in the same rows (RD_JOB_SEARCH), on a screen of its own with Back.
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
 * Continue reading (as on Kindle and Kobo home screens): when a book on the card has a saved
 * position, the first page of both tabs starts with a panel the height of two rows: its cover,
 * title, author, the chapter, "% read" and the time left at the reader's own pace. One tap opens
 * it at its place. The list runs on under it, so paging counts the panel as two rows of the
 * first page (rows keep their height, and every later page is full). Its details are worked
 * out once per rescan (book.idx is read for the chapter and the words left), not per draw.
 *
 * Books started elsewhere: ebooks the server has a position for that aren't on the card (from
 * RD_JOB_SYNC_ALL, kept in memory) come first in All books, whatever library they are in. The
 * one read last is the panel when no book on the card is in progress; the others are rows under
 * it, counted as rows of the first page like the panel. A tap opens the book's page, which has
 * Download. Only with the server: offline they couldn't be fetched.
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

#define CHUNK 40         /* items per server request: five screens */
#define MAX_ITEMS 2000   /* PSRAM: ~0.9 MB at most */
#define MAX_DL 1000      /* books on the card the Downloaded tab lists: ~0.5 MB of PSRAM */
#define MAX_LIBS 16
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
_Static_assert(ROWS > PANEL_SLOTS + RD_STARTED_SHOW, "the first page has rows under the panel");
_Static_assert(CELL_W >= RD_MEDIUM_W + 8 && CELL_H >= RD_MEDIUM_H + 76, "a grid cell holds its cover and two lines");
_Static_assert(PANEL_SLOTS * ITEM_H + 2 * CELL_H <= LIST_BOTTOM - LIST_Y, "the panel and two grid rows fit");

enum {
    A_TAB = 1, A_SORT, A_ROW, A_PREV, A_NEXT, A_STATUS, A_REFRESH, A_LIBS, A_PICK,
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
    int tab; /* 0 server, 1 downloaded */
    int page[2];
    /* server */
    abs_library_t libs[MAX_LIBS];
    int nlibs;
    bool libs_loaded, loading, want_sync;
    /* The list's generation: a new sort, library or refresh starts a new one, and answers to
     * requests of an older one are dropped without holding up the new request. */
    uint32_t gen, loading_gen;
    rd_job_kind_t loading_kind;
    char lib_id[ABS_ID_LEN], lib_name[96];
    abs_item_t *items;
    int nitems, total, cap;
    bool capped; /* the list stopped short of total: MAX_ITEMS, or no memory for more */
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

static void request_chunk(int chunk)
{
    if ((L.loading && L.loading_gen == L.gen) || !online() || !L.lib_id[0]) {
        return;
    }
    rd_job_t j = {.kind = RD_JOB_ITEMS, .page = chunk, .limit = CHUNK, .sort = rd_app()->prefs.sort,
                  .desc = rd_app()->prefs.sort == ABS_SORT_ADDED, .tag = L.gen};
    snprintf(j.id, sizeof(j.id), "%s", L.lib_id);
    if (rd_net_submit(&j)) {
        L.loading = true;
        L.loading_gen = L.gen;
        L.loading_kind = RD_JOB_ITEMS;
    }
}

/* The answer to the request that `loading` stands for has come. */
static void loading_done(const rd_job_result_t *r)
{
    if (L.loading && L.loading_gen == r->tag && L.loading_kind == r->kind) {
        L.loading = false;
    }
}

/* The list starts again (sort, library, refresh): what is on its way is for the old one. */
static void new_list(void)
{
    L.gen++;
    L.nitems = 0;
    L.total = 0;
    L.capped = false;
    L.page[0] = 0;
}

static void refresh_server(void)
{
    if (!online()) {
        return;
    }
    L.err[0] = '\0';
    new_list();
    covers_page_changed();
    if (!L.libs_loaded) {
        const rd_job_t j = {.kind = RD_JOB_LIBRARIES, .tag = L.gen};
        if (rd_net_submit(&j)) {
            L.loading = true;
            L.loading_gen = L.gen;
            L.loading_kind = RD_JOB_LIBRARIES;
        }
    } else {
        request_chunk(0);
    }
    /* positions of every downloaded book, unless one is open (its record lives in RAM) */
    if (!ui_reader_is_open()) {
        const rd_job_t s = {.kind = RD_JOB_SYNC_ALL};
        rd_net_submit(&s);
    }
}

static void choose_library(void)
{
    const rd_app_state_t *a = rd_app();
    char want[ABS_ID_LEN];
    rd_settings_get_str("lib_id", want, sizeof(want));
    int pick = -1;
    for (int i = 0; i < L.nlibs && pick < 0; i++) {
        if (strcmp(L.libs[i].id, want) == 0) {
            pick = i;
        }
    }
    for (int i = 0; i < L.nlibs && pick < 0 && a->cfg.library[0]; i++) {
        if (strcasecmp(L.libs[i].name, a->cfg.library) == 0) {
            pick = i;
        }
    }
    if (pick < 0 && L.nlibs > 0) {
        pick = 0;
        /* the library this reader showed (or config.json names) is gone: say which one this is,
         * once (it is saved below, so the next time it is found) */
        if (want[0] || a->cfg.library[0]) {
            ui_toast("Showing the library \"%.60s\"", L.libs[0].name);
        }
    }
    if (pick >= 0) {
        snprintf(L.lib_id, sizeof(L.lib_id), "%s", L.libs[pick].id);
        snprintf(L.lib_name, sizeof(L.lib_name), "%s", L.libs[pick].name);
        rd_settings_set_str("lib_id", L.lib_id);
    } else {
        L.lib_id[0] = '\0';
        snprintf(L.err, sizeof(L.err), "No book library on this server");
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

static const char *sort_label(void)
{
    if (L.tab == 1) {
        switch (dl_sort()) {
        case DL_RECENT: return "Recent";
        case DL_AUTHOR: return "By author";
        case DL_ADDED: return "Newest";
        default: return "By title";
        }
    }
    switch (rd_app()->prefs.sort) {
    case ABS_SORT_AUTHOR: return "By author";
    case ABS_SORT_ADDED: return "Newest";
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
    const char *names[2] = {"All books", "On this reader"};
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
    const char *sl = sort_label();
    const int sw = gfx_text_width(TEXT, sl) + 24;
    ui_button((EpdRect){W - MARGIN - sw, TAB_Y + 6, sw, 44}, sl, A_SORT, 0, false);
    if (L.tab == 1) {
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

/* Books started elsewhere that this tab shows: All books, with the server. */
static int started_n(void)
{
    return L.tab == 0 && online() ? E.nshow : 0;
}

/* Those shown as rows under the panel: all, or all but the first when that is the panel. */
static int started_rows(void)
{
    const int n = started_n();
    return n > 0 && !C.valid ? n - 1 : n;
}

static const rd_started_item_t *started_row(int i)
{
    return &E.v[E.show[i + (C.valid ? 0 : 1)]];
}

/* Slots taken at the top of a tab's first page: the Continue reading panel (two rows, or the
 * grid's first row; 0: no panel) and the rows of books started elsewhere. The slots count
 * them as items before the first book, so every page but the first is full. */
static int lead(void)
{
    if (grid()) {
        return C.valid ? GRID_COLS : 0;
    }
    return (C.valid || started_n() > 0 ? PANEL_SLOTS : 0) + started_rows();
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

/* Server books the list can show: total, but no more than this reader keeps in memory. */
static int list_count(void)
{
    if (L.capped) {
        return L.nitems;
    }
    const int n = L.total > L.nitems ? L.total : L.nitems;
    return n > MAX_ITEMS ? MAX_ITEMS : n;
}

static void draw_message(const char *msg)
{
    const int top = L.page[L.tab] != 0 ? 0 : grid() ? (lead() ? PANEL_SLOTS : 0) : lead();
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
    const rd_started_item_t *el = !C.valid && started_n() > 0 ? &E.v[E.show[0]] : NULL;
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
            return d ? &d->it : started_n() > 0 ? &E.v[E.show[0]].item : NULL;
        }
        const int e = i - PANEL_SLOTS;
        return e >= 0 && e < started_rows() ? &started_row(e)->item : NULL;
    }
    if (L.tab == 0) {
        return online() && k < L.nitems ? &L.items[k] : NULL;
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
    char sub[160];
    if (L.tab == 0) {
        const char *name = L.lib_name[0] ? L.lib_name : "Audiobookshelf";
        if (L.total > 0) {
            snprintf(sub, sizeof(sub), "%.100s \xc2\xb7 %d ebooks", name, L.total);
        } else {
            snprintf(sub, sizeof(sub), "%.100s", name);
        }
    } else {
        snprintf(sub, sizeof(sub), "%d downloaded", L.ndl);
    }
    ui_header("Books", sub);
    if (L.tab == 0 && L.nlibs > 1) {
        ui_hit((EpdRect){0, 60, W / 2, HEADER_H - 60}, A_LIBS, 0, true); /* the library's name */
    }
    if (L.tab == 0 && online() && L.lib_id[0]) {
        ui_button(SEARCH_BTN, "Search", A_SEARCH, 0, false);
    }
    memset(L.row_missing, 0, sizeof(L.row_missing));
    draw_tabs();
    if (L.page[L.tab] == 0 && lead()) {
        note_row(0, draw_panel());
        for (int i = 0; i < started_rows(); i++) {
            /* a negative index: lib_hit takes it from the started books, not the list */
            note_row(PANEL_SLOTS + i, draw_row(LIST_Y + (PANEL_SLOTS + i) * ITEM_H, &started_row(i)->item, -1 - i, NULL));
        }
    }
    int pages = 1;
    if (L.tab == 0) {
        if (!online()) {
            draw_message(L.offline ? "Offline: the server's list needs Wi-Fi. Your downloaded books "
                                     "are under On this reader."
                                   : "Not signed in.");
        } else if (L.err[0] && L.nitems == 0) {
            draw_message(L.err);
        } else if (L.nitems == 0) {
            draw_message(L.loading ? "Loading\xe2\x80\xa6" : "No ebooks in this library.");
        } else {
            pages = tab_pages(list_count());
            for (int i = 0; i < ROWS; i++) {
                const int k = slot_item(L.page[0], i);
                if (k >= L.nitems) {
                    break;
                }
                if (k >= 0) {
                    note_row(i, draw_row(LIST_Y + i * ITEM_H, &L.items[k], k, find_dl(L.items[k].id)));
                }
            }
            if (slot_item(L.page[0], 0) >= L.nitems) {
                draw_message(L.loading ? "Loading\xe2\x80\xa6" : L.err[0] ? L.err : "");
            }
        }
    } else {
        if (L.ndl == 0) {
            draw_message(rd_sd_state() == RD_SD_OK
                             ? "Nothing downloaded yet. Open a book under All books and tap Download."
                             : rd_sd_state_text(rd_sd_state()));
        } else {
            pages = tab_pages(L.ndl);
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
    if (L.page[L.tab] >= pages) {
        L.page[L.tab] = pages - 1;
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
    const int n = L.tab == 0 ? list_count() : L.ndl;
    const int pages = tab_pages(n);
    const int p = L.page[L.tab] + delta;
    if (p < 0 || p >= pages) {
        return;
    }
    L.page[L.tab] = p;
    covers_page_changed();
    if (L.tab == 0 && slot_item(p + 1, 0) > L.nitems && L.nitems < list_count()) {
        request_chunk(L.nitems / CHUNK); /* the next chunk, in order */
    }
    if (L.tab == 0 && p == pages - 1 && L.total > list_count()) {
        ui_toast("This reader lists the first %d books in this order. Change Sort for the rest.", list_count());
    }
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

static void sort_pressed(void)
{
    if (L.tab == 1) {
        /* the card's own order: no server request, works offline */
        L.dl_sort = (dl_sort() + 1) % DL_SORTS;
        rd_settings_set_int("dl_sort", L.dl_sort);
        qsort(L.dl, (size_t)L.ndl, sizeof(dl_t), cmp_dl);
        L.page[1] = 0;
        covers_page_changed();
        ESP_LOGI(TAG, "on this reader: sort %d (%s)", L.dl_sort, sort_label());
        return;
    }
    rd_app_state_t *a = rd_app();
    a->prefs.sort = (uint8_t)((a->prefs.sort + 1) % 3);
    rd_settings_save_prefs(&a->prefs);
    refresh_server();
}

static void search_typed(const char *text, void *ctx);

static void search_open(void)
{
    ui_text_input("Search", "A word from the title. The library's ebooks that match are listed.",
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
        if (arg < 0) {
            if (-1 - arg < started_rows()) {
                ui_detail_open(&started_row(-1 - arg)->item);
            }
        } else if (L.tab == 0 && arg < L.nitems) {
            ui_detail_open(&L.items[arg]);
        } else if (L.tab == 1 && arg < L.ndl) {
            ui_detail_open(&L.dl[arg].it);
        }
        break;
    case A_PREV: go_page(-1); break;
    case A_NEXT: go_page(1); break;
    case A_STATUS: ui_status_open(); break;
    case A_REFRESH:
        L.libs_loaded = false;
        refresh_server();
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
        } else if (started_n() > 0) {
            ui_detail_open(&E.v[E.show[0]].item); /* Download is there */
        }
        break;
    case A_LIBS: {
        extern const ui_screen_t ui_libpick_screen;
        ui_push(&ui_libpick_screen);
        break;
    }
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
    if ((r->kind == RD_JOB_LIBRARIES || r->kind == RD_JOB_ITEMS) && r->tag != L.gen) {
        /* for a list that was replaced meanwhile: its own request may still be wanted */
        loading_done(r);
        if (r->kind == RD_JOB_ITEMS || r->err != ABS_OK) {
            if (L.libs_loaded && L.nitems == 0) {
                request_chunk(0);
            }
            if (ui_top() == &ui_library_screen) {
                ui_invalidate();
            }
            return;
        }
    }
    switch (r->kind) {
    case RD_JOB_LIBRARIES:
        loading_done(r);
        if (r->err != ABS_OK) {
            snprintf(L.err, sizeof(L.err), "%s: %s", abs_err_str((abs_err_t)r->err), r->detail);
            break;
        }
        L.nlibs = 0;
        for (int i = 0; i < r->count && L.nlibs < MAX_LIBS; i++) {
            if (r->libs[i].is_book) {
                L.libs[L.nlibs++] = r->libs[i];
            }
        }
        L.libs_loaded = true;
        choose_library();
        if (L.nitems == 0) {
            request_chunk(0);
        }
        break;
    case RD_JOB_ITEMS:
        loading_done(r);
        if (r->err != ABS_OK) {
            snprintf(L.err, sizeof(L.err), "%s: %s", abs_err_str((abs_err_t)r->err), r->detail);
            break;
        }
        if (strcmp(r->id, L.lib_id) != 0 || r->page * CHUNK != L.nitems) {
            break; /* an old answer (library or sort changed) */
        }
        if (!L.items) {
            L.items = calloc(CHUNK, sizeof(abs_item_t));
            L.cap = L.items ? CHUNK : 0;
        }
        if (L.nitems + r->count > L.cap && L.cap < MAX_ITEMS) {
            int ncap = L.cap * 2 < MAX_ITEMS ? L.cap * 2 : MAX_ITEMS;
            while (ncap < L.nitems + r->count && ncap < MAX_ITEMS) {
                ncap *= 2;
            }
            abs_item_t *n = realloc(L.items, (size_t)ncap * sizeof(abs_item_t));
            if (n) {
                L.items = n;
                L.cap = ncap;
            }
        }
        for (int i = 0; i < r->count && L.nitems < L.cap; i++) {
            L.items[L.nitems++] = r->items[i];
        }
        if (L.nitems < r->page * CHUNK + r->count) {
            L.capped = true; /* full: ask for no more, the pager ends here */
        }
        L.total = r->total;
        L.err[0] = '\0';
        L.covers_off_until = 0; /* the server answers: covers may come again */
        ESP_LOGI(TAG, "items %d of %d (sort %d)", L.nitems, L.total, rd_app()->prefs.sort);
        break;
    case RD_JOB_SYNC_ALL:
        if (r->err == ABS_OK) {
            L.dl_stale = true; /* positions may have moved */
            if (r->started) {
                started_set(r->started, r->nstarted);
            }
        }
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
    case RD_JOB_SIGN_IN:
        /* a background sign-in (woke offline into a book, or the server signed us out) */
        if (r->err == ABS_OK && rd_app()->signed_in && L.offline) {
            L.offline = false;
            L.libs_loaded = false;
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

void ui_library_show(bool offline)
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
    if (!L.offline && L.nitems == 0) {
        refresh_server();
    }
    if (rd_log_take_restart_note()) {
        ui_toast("The reader restarted after a problem"); /* once; About says which */
    }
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
    snprintf(j.id, sizeof(j.id), "%s", L.lib_id);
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

/* ---- the library picker ---- */

static void pick_draw(void)
{
    ui_header("Choose library", NULL);
    int y = TOP + 10;
    for (int i = 0; i < L.nlibs; i++) {
        const bool cur = strcmp(L.libs[i].id, L.lib_id) == 0;
        gfx_text_fit(cur ? TEXT_B : TEXT, MARGIN, y + 44, LIST_W - 40, L.libs[i].name, GFX_INK);
        if (cur) {
            gfx_check(W - MARGIN - 16, y + 36, 14, true);
        }
        gfx_hline(MARGIN, y + 71, LIST_W, 0x00);
        ui_hit((EpdRect){0, y, W, 72}, A_PICK, i, true);
        y += 72;
    }
}

static void pick_hit(int id, int arg, bool lng)
{
    (void)lng;
    if (id != A_PICK || arg >= L.nlibs) {
        return;
    }
    snprintf(L.lib_id, sizeof(L.lib_id), "%s", L.libs[arg].id);
    snprintf(L.lib_name, sizeof(L.lib_name), "%s", L.libs[arg].name);
    rd_settings_set_str("lib_id", L.lib_id);
    new_list();
    covers_page_changed();
    request_chunk(0);
    ui_pop();
}

const ui_screen_t ui_libpick_screen = {
    .name = "libraries",
    .draw = pick_draw,
    .on_hit = pick_hit,
};
