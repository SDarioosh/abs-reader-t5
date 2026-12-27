/* Sync engine: pushes local page turns to Audiobookshelf and merges the server's copies,
 * like abs-reader's ProgressRepository (pushDirty, pushDiscard, pull, pullAll/resetMissing).
 * Pure C over abs_client + stdio/dirent (works on the SD card's FAT and on the host). */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "rd_sync.h"

static int64_t server_now(const rd_sync_t *s)
{
    return rd_clock_to_server(s->clock, s->now_ms ? s->now_ms() : 0);
}

static void copy_or_drop(char *dst, size_t n, const char *src)
{
    /* A position string that doesn't fit is dropped rather than cut (a cut CFI points
     * elsewhere); the reader then falls back to the progress fraction. */
    size_t len = src ? strlen(src) : 0;
    if (len >= n) len = 0;
    if (len) memcpy(dst, src, len);
    dst[len] = '\0';
}

int rd_sync_progress_path(const rd_sync_t *s, const char *item_id, char *out, size_t len)
{
    int n = snprintf(out, len, "%s/%s/progress.json", s->books_dir, item_id);
    return n < 0 || (size_t)n >= len ? -1 : 0;
}

int rd_sync_load(const rd_sync_t *s, const char *item_id, rd_progress_t *p)
{
    char path[320];
    memset(p, 0, sizeof(*p));
    if (strlen(item_id) >= sizeof(p->item_id) || rd_sync_progress_path(s, item_id, path, sizeof(path)) != 0) return -1;
    if (s->lock) s->lock();
    int rc = rd_progress_load(path, p);
    if (s->unlock) s->unlock();
    /* The directory name is the authority on which book this is. */
    strcpy(p->item_id, item_id);
    return rc;
}

int rd_sync_save(const rd_sync_t *s, const rd_progress_t *p)
{
    char path[320];
    if (!p->item_id[0] || rd_sync_progress_path(s, p->item_id, path, sizeof(path)) != 0) return -1;
    if (s->lock) s->lock();
    /* The lock isn't held during a request: pages turned and saved meanwhile are newer than
     * p and stay (dirty); only what the server confirmed is added to them. */
    rd_progress_t cur;
    if (rd_progress_load(path, &cur) == 0 && cur.exists && cur.local_updated_at > p->local_updated_at) {
        if (p->remote_updated_at > cur.remote_updated_at) cur.remote_updated_at = p->remote_updated_at;
        if (p->has_base) rd_progress_set_base(&cur, p->base_location, p->base_progress, p->base_finished);
        p = &cur;
    }
    int rc = rd_progress_save(path, p);
    if (s->unlock) s->unlock();
    return rc;
}

void rd_sync_local_change(rd_sync_t *s, rd_progress_t *p, const char *locator, const char *cfi,
                          double progress, bool finished)
{
    copy_or_drop(p->locator, sizeof(p->locator), locator);
    copy_or_drop(p->ebook_location, sizeof(p->ebook_location), cfi);
    p->progress = progress < 0.0 ? 0.0 : progress > 1.0 ? 1.0 : progress;
    p->is_finished = finished;
    /* Reading again unhides the book and cancels a pending "mark unread" (as saveLocal). */
    p->hidden = false;
    p->discard_pending = false;
    p->local_updated_at = server_now(s);
    p->dirty = true;
    p->exists = true;
}

void rd_sync_mark_unread(rd_sync_t *s, rd_progress_t *p)
{
    p->locator[0] = '\0';
    p->ebook_location[0] = '\0';
    p->progress = 0.0;
    p->is_finished = false;
    p->hidden = false;
    p->local_updated_at = server_now(s);
    p->dirty = true;
    p->discard_pending = true;
    p->exists = true;
}

/* Saves after a sync step; a failed write is reported but the RAM copy stays right. */
static abs_err_t save_or_err(rd_sync_t *s, const rd_progress_t *p)
{
    return rd_sync_save(s, p) == 0 ? ABS_OK : ABS_ERR_STORAGE;
}

/* Merges one server record into p. Returns whether anything changed (needs saving). */
static bool merge_one(rd_sync_t *s, rd_progress_t *p, const abs_progress_t *remote, const rd_push_log_t *log,
                      bool *moved)
{
    *moved = false;
    if (!rd_merge_remote_relevant(remote)) return false;
    rd_merge_t d = rd_merge_decide(p, remote, log, server_now(s));
    if (d == RD_MERGE_KEEP_LOCAL) return false;
    *moved = rd_merge_apply(p, remote, d);
    return true;
}

/* Deletes the server's record for a book marked unread here (pushDiscard). The delete takes
 * the record's own id, so it's looked up first. If the book was read on another device after
 * it was marked unread here, that newer position wins and nothing is deleted. */
static abs_err_t push_discard(rd_sync_t *s, rd_progress_t *p, rd_push_log_t *log)
{
    int64_t sent = server_now(s);
    int64_t pushed_local = p->local_updated_at;
    abs_progress_t *remote = malloc(sizeof(*remote));
    if (!remote) return ABS_ERR_NOMEM;
    abs_err_t e = abs_get_progress(s->client, p->item_id, remote);
    if (e == ABS_OK && remote->last_update > p->local_updated_at && rd_merge_remote_relevant(remote)) {
        /* (The app also gives up here on a record without ebook data and retries forever;
         * such a record has nothing to keep, so it is deleted below instead.) */
        bool moved;
        merge_one(s, p, remote, log, &moved);
        if (!p->discard_pending) {
            /* Read elsewhere after the mark: that position was taken, nothing to delete. */
            free(remote);
            return save_or_err(s, p);
        }
        /* StaleEcho: the "newer" copy is our own last push, which only looks newer because
         * the clock estimate is +-1 s. The app waits for the next push; delete it now. */
        pushed_local = p->local_updated_at;
    }
    if (e == ABS_OK && remote->id[0]) {
        e = abs_delete_progress(s->client, remote->id);
        if (e == ABS_ERR_NOT_FOUND) e = ABS_OK; /* already gone */
    } else if (e == ABS_ERR_NOT_FOUND) {
        e = ABS_OK; /* nothing on the server to delete */
    }
    free(remote);
    if (e != ABS_OK) return e; /* stays pending for the next push */
    if (p->local_updated_at == pushed_local && p->dirty && p->discard_pending) {
        p->dirty = false;
        p->discard_pending = false;
        p->remote_updated_at = rd_merge_pushed_remote_updated_at(sent, p->remote_updated_at);
    }
    return save_or_err(s, p);
}

/* A page turned a while ago and not pushed (queued offline, or the book left open) may be
 * older than a position saved on another device since: true when the server has such a newer
 * position. The PATCH would overwrite it, so the push leaves it for the pull to offer. */
static abs_err_t newer_elsewhere(rd_sync_t *s, const rd_progress_t *p, const rd_push_log_t *log, bool *newer)
{
    *newer = false;
    if (server_now(s) - p->local_updated_at <= RD_PUSH_MEMORY_MS) return ABS_OK; /* just turned: newest */
    abs_progress_t *remote = malloc(sizeof(*remote));
    if (!remote) return ABS_ERR_NOMEM;
    abs_err_t e = abs_get_progress(s->client, p->item_id, remote);
    if (e == ABS_OK) {
        /* Our own push landing after a turn back is no other device however long ago it was
         * sent: judge the push log as it stood when the server stamped the record. */
        *newer = rd_merge_remote_relevant(remote) &&
                 rd_merge_decide(p, remote, log, remote->last_update) == RD_MERGE_TAKE_REMOTE;
    } else if (e != ABS_ERR_NETWORK && e != ABS_ERR_UNAUTHORIZED && e != ABS_ERR_NOMEM) {
        e = ABS_OK; /* no server record (404), or none we can read: push as before */
    }
    free(remote);
    return e;
}

abs_err_t rd_sync_push(rd_sync_t *s, rd_progress_t *p, rd_push_log_t *log)
{
    if (!p->exists || !p->item_id[0]) return ABS_OK;
    if (p->discard_pending) return push_discard(s, p, log);
    if (!p->dirty) return ABS_OK;
    bool newer;
    abs_err_t ne = newer_elsewhere(s, p, log, &newer);
    if (ne != ABS_OK) return ne; /* stays dirty for the next push */
    if (newer) return ABS_OK;   /* stays dirty: the next pull takes it or asks */
    int64_t sent = server_now(s);
    rd_pushed_t rec;
    memset(&rec, 0, sizeof(rec));
    strcpy(rec.ebook_location, p->ebook_location);
    rec.progress = p->progress;
    rec.is_finished = p->is_finished;
    rec.sent_at_server_ms = sent;
    /* Remembered before sending: the echo can come back (e.g. via /api/me) before the PATCH
     * returns. */
    if (log) rd_push_log_add(log, &rec, sent);
    int64_t pushed_local = p->local_updated_at;
    bool pushed_hidden = p->hidden;
    abs_progress_update_t u = {
        .ebook_location = rec.ebook_location[0] ? rec.ebook_location : NULL,
        .ebook_progress = rec.progress,
        .is_finished = rec.is_finished,
        .hide_from_continue = pushed_hidden,
    };
    abs_err_t e = abs_update_progress(s->client, p->item_id, &u);
    if (e != ABS_OK && e != ABS_ERR_NOT_FOUND) return e; /* stays dirty for the next push */
    /* Clear dirty only if nothing changed locally while the push was in flight (the app
     * compares the timestamp; two page turns can share a millisecond, so compare the
     * position too). On 404 the item is gone from the server: nothing to sync to. */
    bool unchanged = p->local_updated_at == pushed_local && strcmp(p->ebook_location, rec.ebook_location) == 0 &&
                     p->progress == rec.progress && p->is_finished == rec.is_finished && p->hidden == pushed_hidden;
    if (e == ABS_OK) rd_progress_set_base(p, rec.ebook_location, rec.progress, rec.is_finished);
    if (unchanged && p->dirty) {
        p->dirty = false;
        if (e == ABS_OK) p->remote_updated_at = rd_merge_pushed_remote_updated_at(sent, p->remote_updated_at);
    }
    return save_or_err(s, p);
}

abs_err_t rd_sync_pull(rd_sync_t *s, rd_progress_t *p, const rd_push_log_t *log, bool *changed)
{
    bool dummy;
    if (!changed) changed = &dummy;
    *changed = false;
    abs_progress_t *remote = malloc(sizeof(*remote));
    if (!remote) return ABS_ERR_NOMEM;
    abs_err_t e = abs_get_progress(s->client, p->item_id, remote);
    if (e == ABS_ERR_NOT_FOUND) e = ABS_OK; /* never opened anywhere */
    else if (e == ABS_OK && merge_one(s, p, remote, log, changed)) e = save_or_err(s, p);
    free(remote);
    return e;
}

/* ---- whole-library sync ------------------------------------------------------------- */

typedef struct {
    char id[ABS_ID_LEN];
    bool seen;          /* listed in /api/me */
    rd_push_log_t log;  /* this call's pushes (books other than the open one) */
} book_ref_t;

typedef struct {
    rd_sync_t *s;
    book_ref_t *books;
    int n;
    rd_progress_t *tmp;
    abs_err_t err;
} all_ctx_t;

static bool is_open(const rd_sync_t *s, const char *id)
{
    return s->open_book && strcmp(s->open_book->item_id, id) == 0;
}

/* The record for book b: the reader's RAM copy for the open book, else loaded into tmp. */
static rd_progress_t *record_for(all_ctx_t *ctx, const book_ref_t *b, const rd_push_log_t **log)
{
    if (is_open(ctx->s, b->id)) {
        *log = ctx->s->open_log;
        return ctx->s->open_book;
    }
    *log = &b->log;
    return rd_sync_load(ctx->s, b->id, ctx->tmp) == 0 ? ctx->tmp : NULL;
}

/* Keep a book that was started elsewhere and isn't on the card (rd_sync_t.started). */
static void note_started(rd_sync_t *s, const abs_progress_t *r)
{
    if (!rd_merge_remote_relevant(r) || r->is_finished || r->hide_from_continue) return;
    if (!r->ebook_location[0] && !(r->ebook_progress > 0)) return;
    int at = s->nstarted;
    while (at > 0 && s->started[at - 1].last_update < r->last_update) at--;
    if (at >= RD_STARTED_MAX) return;
    /* a folder without the book is a failed download: still not on the card */
    char path[320];
    struct stat st;
    if (snprintf(path, sizeof(path), "%s/%s/book.epub", s->books_dir, r->item_id) >= (int)sizeof(path)) return;
    if (stat(path, &st) == 0) return;
    if (s->nstarted < RD_STARTED_MAX) s->nstarted++;
    memmove(&s->started[at + 1], &s->started[at], sizeof(s->started[0]) * (size_t)(s->nstarted - 1 - at));
    rd_started_t *n = &s->started[at];
    snprintf(n->item_id, sizeof(n->item_id), "%s", r->item_id);
    n->progress = r->ebook_progress;
    n->last_update = r->last_update;
}

static void on_remote(const abs_progress_t *remote, void *arg)
{
    all_ctx_t *ctx = arg;
    note_started(ctx->s, remote);
    for (int i = 0; i < ctx->n; i++) {
        book_ref_t *b = &ctx->books[i];
        if (strcmp(b->id, remote->item_id) != 0) continue;
        b->seen = true;
        const rd_push_log_t *log;
        rd_progress_t *p = record_for(ctx, b, &log);
        if (!p) return; /* unreadable progress.json: leave it alone */
        bool moved;
        if (merge_one(ctx->s, p, remote, log, &moved)) {
            if (save_or_err(ctx->s, p) != ABS_OK && ctx->err == ABS_OK) ctx->err = ABS_ERR_STORAGE;
            if (moved && is_open(ctx->s, b->id)) ctx->s->open_changed = true;
        }
        return;
    }
}

/* Item ids of the downloaded books: the directories in books_dir. */
static int list_books(const char *dir, book_ref_t **out)
{
    *out = NULL;
    DIR *d = opendir(dir);
    if (!d) return 0; /* no books yet */
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= ABS_ID_LEN) continue;
        char path[320];
        struct stat st;
        if (snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path)) continue;
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            book_ref_t *grown = realloc(*out, sizeof(book_ref_t) * (size_t)cap);
            if (!grown) {
                closedir(d);
                free(*out);
                *out = NULL;
                return -1;
            }
            *out = grown;
        }
        memset(&(*out)[n], 0, sizeof(book_ref_t));
        strcpy((*out)[n].id, e->d_name);
        n++;
    }
    closedir(d);
    return n;
}

abs_err_t rd_sync_all(rd_sync_t *s)
{
    s->open_changed = false;
    s->nstarted = 0;
    all_ctx_t ctx = {.s = s, .err = ABS_OK};
    ctx.n = list_books(s->books_dir, &ctx.books);
    if (ctx.n < 0) return ABS_ERR_NOMEM;
    ctx.tmp = malloc(sizeof(rd_progress_t));
    if (!ctx.tmp) {
        free(ctx.books);
        return ABS_ERR_NOMEM;
    }

    /* 1. Push every dirty book. Keep going past a per-book server error (the others may
     *    still go through); stop at errors that will fail every book. */
    abs_err_t result = ABS_OK;
    for (int i = 0; i < ctx.n; i++) {
        book_ref_t *b = &ctx.books[i];
        bool open = is_open(s, b->id);
        rd_progress_t *p = open ? s->open_book : ctx.tmp;
        if (!open && rd_sync_load(s, b->id, p) != 0) continue;
        if (!p->exists || (!p->dirty && !p->discard_pending)) continue;
        abs_err_t e = rd_sync_push(s, p, open ? s->open_log : &b->log);
        if (e == ABS_ERR_NETWORK || e == ABS_ERR_UNAUTHORIZED || e == ABS_ERR_NOMEM) {
            result = e;
            goto out;
        }
        if (e != ABS_OK && result == ABS_OK) result = e;
    }

    /* 2. Pull the whole list and merge into every downloaded book. */
    int64_t requested_at = server_now(s);
    int count = abs_me_progress(s->client, on_remote, &ctx);
    if (count < 0) {
        result = (abs_err_t)count;
        goto out;
    }
    if (ctx.err != ABS_OK && result == ABS_OK) result = ctx.err;

    /* 3. Books the server no longer lists were marked unread elsewhere (e.g. "Discard
     *    progress" in the web app): reset them here too (resetMissing). */
    for (int i = 0; i < ctx.n; i++) {
        book_ref_t *b = &ctx.books[i];
        if (b->seen) continue;
        const rd_push_log_t *log;
        rd_progress_t *p = record_for(&ctx, b, &log);
        if (!p || !rd_merge_missing_means_deleted(p, requested_at)) continue;
        p->locator[0] = '\0';
        p->ebook_location[0] = '\0';
        p->progress = 0.0;
        p->is_finished = false;
        p->hidden = false;
        if (save_or_err(s, p) != ABS_OK && result == ABS_OK) result = ABS_ERR_STORAGE;
        if (is_open(s, b->id)) s->open_changed = true;
    }

out:
    free(ctx.tmp);
    free(ctx.books);
    return result;
}
