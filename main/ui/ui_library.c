/* Library: the server's ebook items of one library (paged, sorted, "On card" marks,
 * unsupported formats marked), and a Downloaded tab read from the card that works offline.
 * Swipe up/down pages, left/right switches the tab. Refreshing from the server also runs
 * rd_sync_all (positions of every downloaded book).
 *
 * Each row has a cover thumbnail from the card. The page draws at once with placeholders for
 * the missing ones; one RD_JOB_COVERS job fetches them, and when it ends with new ones only
 * the thumbnail column is updated (one light partial update per page, not one per cover).
 * Paging on abandons the job, so the list never waits for covers of a page it left. */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_log.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_sd.h"
#include "ui_cover.h"
#include "ui_layout.h"
#include "ui_screens.h"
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

enum { A_TAB = 1, A_SORT, A_ROW, A_PREV, A_NEXT, A_STATUS, A_REFRESH, A_LIBS, A_PICK, A_RESUME };

typedef struct {
    abs_item_t it;
    double progress;
    bool finished;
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
    /* covers */
    bool covers_pending; /* an RD_JOB_COVERS job is queued or running */
    bool covers_off;     /* it failed for the network: not again until the page changes */
} L = {.dl_stale = true};

static void covers_page_changed(void);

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

/* ---- the card ---- */

static int cmp_dl(const void *a, const void *b)
{
    const dl_t *x = a, *y = b;
    switch (rd_app()->prefs.sort) {
    case ABS_SORT_AUTHOR: {
        const int c = strcasecmp(x->it.author, y->it.author);
        return c ? c : strcasecmp(x->it.title, y->it.title);
    }
    case ABS_SORT_ADDED:
        return x->it.added_at < y->it.added_at ? 1 : x->it.added_at > y->it.added_at ? -1 : 0;
    default:
        return strcasecmp(x->it.title, y->it.title);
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
        cJSON_Delete(o);
    }
    rd_progress_t p;
    rd_app_book_path(id, "progress.json", path, sizeof(path));
    rd_app_files_lock();
    const int rc = rd_progress_load(path, &p);
    rd_app_files_unlock();
    if (rc == 0 && p.exists) {
        d->progress = p.progress;
        d->finished = p.is_finished;
    }
}

static void scan_card(void)
{
    L.dl_stale = false;
    L.ndl = 0;
    if (rd_sd_state() != RD_SD_OK) {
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
        return;
    }
    struct dirent *e;
    char path[200];
    while ((e = readdir(d)) != NULL && L.ndl < MAX_DL) {
        if (e->d_name[0] == '.') {
            continue;
        }
        rd_app_book_path(e->d_name, "book.epub", path, sizeof(path));
        if (!rd_fs_exists(path)) {
            continue; /* a failed download, or a folder made for something else */
        }
        read_meta(e->d_name, &L.dl[L.ndl++]);
    }
    closedir(d);
    qsort(L.dl, (size_t)L.ndl, sizeof(dl_t), cmp_dl);
    ESP_LOGI(TAG, "%d book(s) on the card", L.ndl);
}

void ui_library_card_changed(void)
{
    L.dl_stale = true;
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

static const char *sort_label(void)
{
    switch (rd_app()->prefs.sort) {
    case ABS_SORT_AUTHOR: return "Sort: Author";
    case ABS_SORT_ADDED: return "Sort: Added";
    default: return "Sort: Title";
    }
}

static void draw_row(int y, const abs_item_t *it, int idx, const dl_t *dl)
{
    const bool ok = is_epub(it);
    char right[48];
    if (!ok) {
        char fmt[8];
        snprintf(fmt, sizeof(fmt), "%s", it->ebook_format[0] ? it->ebook_format : "?");
        for (char *p = fmt; *p; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
        snprintf(right, sizeof(right), "%s: not supported", fmt);
    } else if (dl && dl->finished) {
        snprintf(right, sizeof(right), "EPUB \xc2\xb7 On card \xc2\xb7 Finished");
    } else if (dl) {
        snprintf(right, sizeof(right), "EPUB \xc2\xb7 On card \xc2\xb7 %d%%", (int)(dl->progress * 100 + 0.5));
    } else {
        snprintf(right, sizeof(right), "EPUB");
    }
    ui_cover_draw(it->id, RD_COVER_THUMB, (EpdRect){THUMB_X, y + THUMB_DY, RD_THUMB_W, RD_THUMB_H});
    /* Unsupported books: Regular weight (grey doesn't show on this panel) and the note. */
    gfx_text_fit(ok ? TEXT_B : TEXT, TEXT_X, y + 34, TEXT_W, it->title, GFX_INK);
    const int rw = gfx_text_width(ok && dl ? TEXT_B : TEXT, right);
    gfx_text(ok && dl ? TEXT_B : TEXT, W - MARGIN - rw, y + 70, right, GFX_INK);
    gfx_text_fit(TEXT, TEXT_X, y + 70, TEXT_W - rw - 16, it->author, GFX_INK);
    gfx_hline(MARGIN, y + ITEM_H - 1, LIST_W, 0x00);
    ui_hit((EpdRect){0, y, W, ITEM_H}, A_ROW, idx, true);
}

static void draw_tabs(void)
{
    const char *names[2] = {"Library", "Downloaded"};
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
    gfx_hline(0, TAB_Y + TAB_H, W, 0x00);
}

static int pages_of(int n)
{
    return n <= 0 ? 1 : (n + ROWS - 1) / ROWS;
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
    gfx_wrap(TEXT, MARGIN, LIST_Y + 50, LIST_W, msg, GFX_INK, 0, 8);
}

/* Row i of the page shown (server or card), or NULL. */
static const abs_item_t *page_item(int i)
{
    if (L.tab == 0) {
        const int k = L.page[0] * ROWS + i;
        return online() && k < L.nitems ? &L.items[k] : NULL;
    }
    const int k = L.page[1] * ROWS + i;
    return k < L.ndl ? &L.dl[k].it : NULL;
}

/* Ask for the thumbnails the page lacks (one job at a time; known misses skipped). */
static void request_covers(void)
{
    if (!online() || L.covers_pending || L.covers_off || rd_sd_state() != RD_SD_OK) {
        return;
    }
    char (*ids)[ABS_ID_LEN] = NULL;
    int n = 0;
    for (int i = 0; i < ROWS; i++) {
        const abs_item_t *it = page_item(i);
        if (!it || !it->id[0] || rd_net_no_cover(it->id) || ui_cover_have(it->id, RD_COVER_THUMB)) {
            continue;
        }
        if (!ids && !(ids = calloc(ROWS, ABS_ID_LEN))) {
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
    L.covers_off = false;
    if (L.covers_pending) {
        rd_net_covers_abandon();
    }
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
        snprintf(sub, sizeof(sub), "%d on the card", L.ndl);
    }
    ui_header("Books", sub);
    if (L.tab == 0 && L.nlibs > 1) {
        ui_hit((EpdRect){0, 60, W / 2, HEADER_H - 60}, A_LIBS, 0, true); /* the library's name */
    }
    draw_tabs();
    int pages = 1;
    if (L.tab == 0) {
        if (!online()) {
            draw_message(L.offline ? "Offline: the server's list needs a sign-in. Your downloaded books "
                                     "are on the Downloaded tab."
                                   : "Not signed in.");
        } else if (L.err[0] && L.nitems == 0) {
            draw_message(L.err);
        } else if (L.nitems == 0) {
            draw_message(L.loading ? "Loading\xe2\x80\xa6" : "No ebooks in this library.");
        } else {
            pages = pages_of(list_count());
            const int first = L.page[0] * ROWS;
            for (int i = 0; i < ROWS && first + i < L.nitems; i++) {
                draw_row(LIST_Y + i * ITEM_H, &L.items[first + i], first + i,
                         find_dl(L.items[first + i].id));
            }
            if (first >= L.nitems) {
                draw_message(L.loading ? "Loading\xe2\x80\xa6" : L.err[0] ? L.err : "");
            }
        }
    } else {
        if (L.ndl == 0) {
            draw_message(rd_sd_state() == RD_SD_OK
                             ? "No books on the card yet. Open one on the Library tab and tap Download."
                             : rd_sd_state_text(rd_sd_state()));
        } else {
            pages = pages_of(L.ndl);
            const int first = L.page[1] * ROWS;
            for (int i = 0; i < ROWS && first + i < L.ndl; i++) {
                draw_row(LIST_Y + i * ITEM_H, &L.dl[first + i].it, first + i, &L.dl[first + i]);
            }
        }
    }
    if (L.page[L.tab] >= pages) {
        L.page[L.tab] = pages - 1;
    }
    const int bw = 112, bh = ROW_H - 8;
    ui_button((EpdRect){MARGIN, ROW_Y, bw, bh}, "Status", A_STATUS, 0, false);
    char last[ABS_ID_LEN];
    rd_settings_get_str("last_book", last, sizeof(last));
    if (L.tab == 0 && online()) {
        ui_button((EpdRect){W - MARGIN - bw, ROW_Y, bw, bh}, "Refresh", A_REFRESH, 0, false);
    } else if (last[0]) {
        ui_button((EpdRect){W - MARGIN - bw, ROW_Y, bw, bh}, "Resume", A_RESUME, 0, false);
    }
    ui_pager(L.page[L.tab], pages, A_PREV, A_NEXT);
    request_covers();
}

/* ---- input ---- */

static void go_page(int delta)
{
    const int n = L.tab == 0 ? list_count() : L.ndl;
    const int pages = pages_of(n);
    const int p = L.page[L.tab] + delta;
    if (p < 0 || p >= pages) {
        return;
    }
    L.page[L.tab] = p;
    covers_page_changed();
    if (L.tab == 0 && (p + 1) * ROWS > L.nitems && L.nitems < list_count()) {
        request_chunk(L.nitems / CHUNK); /* the next chunk, in order */
    }
    if (L.tab == 0 && p == pages - 1 && L.total > list_count()) {
        ui_toast("This reader lists the first %d books in this order. Change Sort for the rest.", list_count());
    }
    ui_invalidate();
}

static void lib_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_TAB:
        L.tab = arg;
        covers_page_changed();
        if (L.tab == 1) {
            L.dl_stale = true;
        }
        break;
    case A_SORT: {
        rd_app_state_t *a = rd_app();
        a->prefs.sort = (uint8_t)((a->prefs.sort + 1) % 3);
        rd_settings_save_prefs(&a->prefs);
        L.dl_stale = true;
        L.page[1] = 0;
        refresh_server();
        break;
    }
    case A_ROW:
        if (L.tab == 0 && arg < L.nitems) {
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
    case A_RESUME: {
        char last[ABS_ID_LEN];
        rd_settings_get_str("last_book", last, sizeof(last));
        if (last[0]) {
            ui_reader_open(last);
        }
        break;
    }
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
        L.tab = 1 - L.tab;
        covers_page_changed();
        if (L.tab == 1) {
            L.dl_stale = true;
        }
        ui_invalidate();
        return true;
    default: return false;
    }
}

static void lib_job(const rd_job_result_t *r)
{
    if (r->kind == RD_JOB_COVERS) {
        L.covers_pending = false;
        if (r->err != ABS_OK && r->err != ABS_ERR_CANCELLED) {
            L.covers_off = true; /* offline: placeholders until the page changes */
        }
        if (ui_top() != &ui_library_screen) {
            return;
        }
        if (r->count > 0) {
            /* Only the thumbnail column: a light partial update that doesn't count towards
             * the clean refresh budget. Its draw asks for anything still missing. */
            ui_invalidate_area((EpdRect){0, LIST_Y, TEXT_X - 4, ROWS * ITEM_H});
        } else if (r->err == ABS_ERR_CANCELLED) {
            request_covers(); /* the page that is shown now */
        }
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
        ESP_LOGI(TAG, "items %d of %d (sort %d)", L.nitems, L.total, rd_app()->prefs.sort);
        break;
    case RD_JOB_SYNC_ALL:
        if (r->err == ABS_OK) {
            L.dl_stale = true; /* positions may have moved */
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
    L.dl_stale = true;
    /* a card pulled out and put back while awake: mounted again here (not under a job) */
    if (!rd_net_busy()) {
        rd_app_files_lock();
        rd_sd_check();
        rd_app_files_unlock();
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
    L.offline = offline || !rd_app()->signed_in;
    L.tab = L.offline ? 1 : 0;
    L.dl_stale = true;
    ui_reset(&ui_library_screen);
    if (!L.offline && L.nitems == 0) {
        refresh_server();
    }
}

/* ---- the library picker ---- */

static void pick_draw(void)
{
    ui_header("Library", "Pick a book library");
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
