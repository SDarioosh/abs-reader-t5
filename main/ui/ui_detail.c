/* Book detail: one item from the library, its cover at the top left (fetched in the
 * background the first time: RD_JOB_COVER, which also makes the Asleep image of a downloaded
 * book). Download (a progress bar for the transfer, then for the conversion), Open, Delete
 * from card, Mark finished / unread. The screen never waits on the network: jobs report back
 * through on_progress / on_job. */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_sd.h"
#include "rd_sync.h"
#include "ui_cover.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

static const char *TAG = "detail";

enum { A_DOWNLOAD = 1, A_CANCEL, A_OPEN, A_DELETE, A_FINISHED, A_UNREAD };

extern const ui_screen_t ui_detail_screen_def;

#define BAR_Y 520
#define BAR_H 36
/* The cover at the top left, the title and facts in a column right of it. */
#define COVER_BOX ((EpdRect){MARGIN, TOP + 16, RD_DETAIL_COVER_W, RD_DETAIL_COVER_H})
#define COL_X (MARGIN + RD_DETAIL_COVER_W + 20)
#define COL_W (W - MARGIN - COL_X)

static struct {
    abs_item_t it;
    bool on_card;   /* book.epub there */
    bool converted; /* cache complete */
    bool have_progress;
    rd_progress_t p;
    int busy;       /* rd_job_kind_t of a running job of this screen, 0 none */
    int phase;      /* 1 downloading, 2 converting */
    long done, total;
    char msg[200];
} D;

static bool is_epub(void)
{
    return strcasecmp(D.it.ebook_format, "epub") == 0;
}

static void look_at_card(void)
{
    char path[200];
    rd_app_book_path(D.it.id, "book.epub", path, sizeof(path));
    D.on_card = rd_sd_state() == RD_SD_OK && rd_fs_exists(path);
    rd_app_book_path(D.it.id, "cache", path, sizeof(path));
    D.converted = D.on_card && rd_book_cache_ok(path);
    D.have_progress = false;
    if (D.on_card) {
        rd_app_book_path(D.it.id, "progress.json", path, sizeof(path));
        rd_app_files_lock();
        D.have_progress = rd_progress_load(path, &D.p) == 0 && D.p.exists;
        rd_app_files_unlock();
    }
}

static void bar_area_invalidate(void)
{
    ui_invalidate_area((EpdRect){0, BAR_Y - 50, W, BAR_H + 100});
}

static void draw_bar(void)
{
    char line[96];
    if (D.phase == 1) {
        if (D.total > 0) {
            snprintf(line, sizeof(line), "Downloading\xe2\x80\xa6 %ld of %ld KB", D.done, D.total);
        } else {
            snprintf(line, sizeof(line), "Downloading\xe2\x80\xa6 %ld KB", D.done);
        }
    } else {
        snprintf(line, sizeof(line), "Preparing the book\xe2\x80\xa6 %ld of %ld chapters", D.done,
                 D.total > 0 ? D.total : 0);
    }
    gfx_text(TEXT, MARGIN, BAR_Y - 16, line, GFX_INK);
    ui_progress_bar((EpdRect){MARGIN, BAR_Y, LIST_W, BAR_H}, D.done, D.total > 0 ? D.total : 0);
}

static void det_draw(void)
{
    /* A download in progress may already have made the book's folder: say what is happening. */
    ui_header("Book details", D.busy && D.phase == 1 ? "Downloading"
                      : D.busy && D.phase == 2 ? "Preparing"
                      : D.on_card              ? "Downloaded"
                                               : "Not downloaded yet");
    ui_cover_draw(D.it.id, RD_COVER_DETAIL, COVER_BOX);
    int y = TOP + 50;
    y = TOP + 20 + gfx_wrap(BIG, COL_X, y, COL_W, D.it.title, GFX_INK, 0, 4) * gfx_line(BIG);
    if (D.it.author[0]) {
        const int lines = gfx_wrap(TEXT, COL_X, y + 20, COL_W, D.it.author, GFX_INK, 0, 2);
        y += 50 + (lines > 1 ? LH : 0);
    }
    char size[32] = "";
    if (D.it.ebook_size > 0) {
        ui_fmt_size(D.it.ebook_size, size, sizeof(size));
    }
    char line[160];
    snprintf(line, sizeof(line), "Format: %s%s%s", D.it.ebook_format[0] ? D.it.ebook_format : "none",
             size[0] ? " \xc2\xb7 " : "", size);
    gfx_text_fit(TEXT, COL_X, y + 20, COL_W, line, GFX_INK);
    y += 44;
    if (D.have_progress) {
        if (D.p.is_finished) {
            snprintf(line, sizeof(line), "Finished");
        } else {
            /* rounded down, as the library and the footer say it: never 100% before the end */
            snprintf(line, sizeof(line), "Read: %d%%%s", (int)(D.p.progress * 100.0 + 1e-6),
                     D.p.dirty ? ", not synced" : "");
        }
        gfx_text_fit(TEXT, COL_X, y + 20, COL_W, line, GFX_INK);
        y += 44;
    }

    if (!is_epub()) {
        snprintf(D.msg, sizeof(D.msg),
                 "%s: not supported. This reader shows EPUB books only (PDF and comics need "
                 "zooming that a 4.7\" screen can't do well).",
                 D.it.ebook_format[0] ? D.it.ebook_format : "This item has no ebook");
    }
    if (D.busy) {
        draw_bar();
    } else if (D.msg[0]) {
        gfx_wrap(TEXT, MARGIN, BAR_Y - 16, LIST_W, D.msg, GFX_INK, 0, 6);
    }

    /* Buttons: two rows at the bottom. */
    const int bh = ROW_H - 8, bw = (LIST_W - 16) / 2;
    const int y1 = ROW_Y - ROW_H, y2 = ROW_Y;
    if (D.busy) {
        ui_button((EpdRect){MARGIN, y2, LIST_W, bh}, "Cancel", A_CANCEL, 0, false);
        return;
    }
    if (!is_epub()) {
        return;
    }
    if (D.on_card) {
        ui_button((EpdRect){MARGIN, y2, bw, bh}, "Open", A_OPEN, 0, true);
        ui_button((EpdRect){MARGIN + bw + 16, y2, bw, bh}, "Remove", A_DELETE, 0, false);
    } else {
        ui_button((EpdRect){MARGIN, y2, LIST_W, bh}, "Download", A_DOWNLOAD, 0, true);
    }
    const bool finished = D.have_progress && D.p.is_finished;
    ui_button((EpdRect){MARGIN, y1, bw, bh}, finished ? "Mark unread" : "Mark finished",
              finished ? A_UNREAD : A_FINISHED, 0, false);
}

static void start_download(void)
{
    if (!rd_app()->signed_in) {
        snprintf(D.msg, sizeof(D.msg), "Sign in first (Settings).");
        return;
    }
    if (rd_sd_state() != RD_SD_OK) {
        snprintf(D.msg, sizeof(D.msg), "%s", rd_sd_state_text(rd_sd_state()));
        return;
    }
    rd_job_t j = {.kind = RD_JOB_DOWNLOAD, .item = D.it};
    snprintf(j.id, sizeof(j.id), "%s", D.it.id);
    /* Already on its way (this screen was left during the download and opened again). */
    if (rd_net_downloading(D.it.id) || rd_net_submit(&j)) {
        D.busy = RD_JOB_DOWNLOAD;
        D.phase = 1;
        D.done = 0;
        D.total = D.it.ebook_size > 0 ? (long)(D.it.ebook_size / 1024) : 0;
        D.msg[0] = '\0';
    }
}

static void do_delete(int choice, void *ctx)
{
    (void)ctx;
    if (choice != 0) {
        return;
    }
    if (rd_net_busy_but_dict()) {
        ui_toast("Wait for the sync to finish");
        return;
    }
    char dir[200];
    rd_app_book_path(D.it.id, "", dir, sizeof(dir));
    rd_app_files_lock();
    const int rc = rd_fs_rmtree(dir);
    rd_app_files_unlock();
    char last[ABS_ID_LEN];
    rd_settings_get_str("last_book", last, sizeof(last));
    if (strcmp(last, D.it.id) == 0) {
        rd_settings_set_str("last_book", "");
    }
    ESP_LOGI(TAG, "deleted %s: %d", D.it.id, rc);
    ui_library_book_removed(D.it.id);
    look_at_card();
    snprintf(D.msg, sizeof(D.msg), rc == 0 ? "Deleted from the card. Your position stays on the server."
                                           : "Couldn't delete everything; check the card.");
    ui_invalidate();
}

/* Finished / unread on the device's record (pushed in the background), or straight on the
 * server for a book that isn't on the card. */
static void mark(bool finished)
{
    if (D.on_card) {
        rd_progress_t p;
        rd_app_book_open(D.it.id, &p);
        if (finished) {
            rd_app_book_local_change(p.locator, p.ebook_location, 1.0, true);
        } else {
            rd_clock_t clock;
            rd_app_clock_get(&clock);
            rd_sync_t s = {.clock = &clock, .now_ms = rd_app_now_ms, .books_dir = RD_SD_BOOKS_DIR};
            rd_app_book_snapshot(D.it.id, &p, NULL);
            rd_sync_mark_unread(&s, &p);
            rd_app_book_replace(&p, false);
        }
        rd_app_book_close(); /* saves progress.json */
        look_at_card();
        rd_job_t j = {.kind = RD_JOB_PUSH};
        snprintf(j.id, sizeof(j.id), "%s", D.it.id);
        if (rd_app()->signed_in) {
            rd_net_submit(&j);
        }
        ui_library_card_changed();
        ui_toast(finished ? "Marked as finished" : "Marked as unread");
    } else {
        rd_job_t j = {.kind = RD_JOB_MARK_REMOTE, .flag = finished};
        snprintf(j.id, sizeof(j.id), "%s", D.it.id);
        if (rd_net_submit(&j)) {
            ui_toast("Telling the server\xe2\x80\xa6");
        }
    }
    ui_invalidate();
}

static void det_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_DOWNLOAD: start_download(); break;
    case A_CANCEL:
        rd_net_cancel_item(D.it.id);
        snprintf(D.msg, sizeof(D.msg), "Cancelling\xe2\x80\xa6");
        break;
    case A_OPEN:
        if (!D.converted && rd_net_busy_but_dict()) {
            ui_toast("Wait for the download to finish");
            return;
        }
        ui_reader_open(D.it.id);
        return;
    case A_DELETE:
        ui_dialog("Delete from card?", "The book and its prepared pages are removed from the SD "
                  "card. Your reading position stays on the server.", "Delete", "Keep", do_delete, NULL);
        return;
    case A_FINISHED: mark(true); return;
    case A_UNREAD: mark(false); return;
    default: return;
    }
    ui_invalidate();
}

static void det_progress(int kind, int phase, int done, int total)
{
    if (kind != D.busy) {
        return;
    }
    const bool phase_changed = phase != D.phase;
    D.phase = phase;
    D.done = done;
    D.total = total;
    if (phase_changed) {
        ui_invalidate();
    } else {
        bar_area_invalidate();
    }
}

/* The cover isn't on the card yet (or a downloaded book lacks its Asleep image). */
static void request_cover(void)
{
    if (!rd_app()->signed_in || rd_sd_state() != RD_SD_OK || rd_net_no_cover(D.it.id)) {
        return;
    }
    if (ui_cover_have(D.it.id, RD_COVER_DETAIL) && (!D.on_card || ui_cover_have(D.it.id, RD_COVER_SLEEP))) {
        return;
    }
    rd_job_t j = {.kind = RD_JOB_COVER, .wifi_ms = 8000};
    snprintf(j.id, sizeof(j.id), "%s", D.it.id);
    rd_net_submit(&j);
}

static void det_job(const rd_job_result_t *r)
{
    if (strcmp(r->id, D.it.id) != 0) {
        return;
    }
    if (r->kind == RD_JOB_COVER) {
        if (r->count > 0 && ui_top() == &ui_detail_screen_def) {
            ui_invalidate_area(COVER_BOX); /* a light partial update of the cover alone */
        }
        return;
    }
    if (r->kind == RD_JOB_DOWNLOAD && D.busy == RD_JOB_DOWNLOAD) {
        D.busy = 0;
        look_at_card();
        ui_library_card_changed();
        if (r->err == ABS_OK) {
            snprintf(D.msg, sizeof(D.msg), "Downloaded. Tap Open to read.");
        } else if (r->err == ABS_ERR_CANCELLED) {
            snprintf(D.msg, sizeof(D.msg), D.on_card ? "Download kept; preparing it was cancelled."
                                                     : "Download cancelled.");
        } else if (D.on_card) {
            /* the download is complete; preparing the pages failed (DRM, a broken EPUB, or
             * the card): the converter's reason, not a download error */
            snprintf(D.msg, sizeof(D.msg), "Downloaded, but the book can't be prepared: %.150s", r->detail);
        } else {
            snprintf(D.msg, sizeof(D.msg), "%s: %s", abs_err_str((abs_err_t)r->err), r->detail);
        }
        ESP_LOGI(TAG, "%s result: %s", D.it.id, D.msg);
    } else if (r->kind == RD_JOB_MARK_REMOTE) {
        if (r->err != ABS_OK) {
            ui_toast("Not changed: %s", abs_err_str((abs_err_t)r->err));
        } else {
            ui_toast("Saved on the server");
        }
        return;
    } else if (r->kind == RD_JOB_PUSH) {
        look_at_card();
    } else {
        return;
    }
    if (ui_top() == &ui_detail_screen_def) {
        ui_invalidate();
    }
}

static bool det_back(void)
{
    if (D.busy) {
        /* the download goes on in the background; the library hears when it ends */
        D.busy = 0;
    }
    return false;
}

const ui_screen_t ui_detail_screen_def = {
    .name = "detail",
    .draw = det_draw,
    .on_hit = det_hit,
    .on_job = det_job,
    .on_progress = det_progress,
    .on_back = det_back,
};

void ui_detail_open(const abs_item_t *item)
{
    memset(&D, 0, sizeof(D));
    D.it = *item;
    look_at_card();
    if (rd_net_downloading(D.it.id)) {
        /* left during its download: show the download again, not a second Download button */
        D.busy = RD_JOB_DOWNLOAD;
        D.phase = 1;
        D.total = D.it.ebook_size > 0 ? (long)(D.it.ebook_size / 1024) : 0;
    }
    ESP_LOGI(TAG, "%s: %s", D.it.id, D.busy ? "downloading" : D.on_card ? "on the card" : "on the server");
    ui_push(&ui_detail_screen_def);
    request_cover();
}
