/* Merge rules between this device's reading position and the server's copy: a C port of
 * abs-reader's ProgressMerge (ProgressRepository.kt). Pure; tested with ProgressMergeTest's
 * cases in test/sync/test_merge.c. */
#include <math.h>
#include <string.h>

#include "rd_sync.h"

void rd_push_log_add(rd_push_log_t *log, const rd_pushed_t *p, int64_t now_server_ms)
{
    /* keepRecent: drop pushes older than RD_PUSH_MEMORY_MS, keep the newest RD_MAX_PUSHES. */
    int w = 0;
    for (int i = 0; i < log->n; i++) {
        if (now_server_ms - log->items[i].sent_at_server_ms <= RD_PUSH_MEMORY_MS) log->items[w++] = log->items[i];
    }
    log->n = w;
    if (log->n == RD_MAX_PUSHES) {
        memmove(&log->items[0], &log->items[1], sizeof(log->items[0]) * (RD_MAX_PUSHES - 1));
        log->n--;
    }
    log->items[log->n++] = *p;
}

static bool same_position(const abs_progress_t *remote, const char *location, double progress, bool finished)
{
    double rp = remote->has_ebook_progress ? remote->ebook_progress : 0.0;
    return strcmp(remote->ebook_location, location) == 0 && fabs(rp - progress) < 0.0005 &&
           remote->is_finished == finished;
}

bool rd_merge_remote_relevant(const abs_progress_t *remote)
{
    if (remote->has_episode) return false;
    return remote->ebook_location[0] || (remote->has_ebook_progress && remote->ebook_progress > 0.0) ||
           remote->is_finished;
}

rd_merge_t rd_merge_decide(const rd_progress_t *local, const abs_progress_t *remote,
                           const rd_push_log_t *own_pushes, int64_t now_server_ms)
{
    if (!local || !local->exists) return RD_MERGE_TAKE_REMOTE;
    if (remote->last_update <= local->remote_updated_at) return RD_MERGE_KEEP_LOCAL;
    if (local->dirty && local->local_updated_at >= remote->last_update) return RD_MERGE_KEEP_LOCAL;
    /* The server echoes what we pushed: keep our precise locator. */
    if (same_position(remote, local->ebook_location, local->progress, local->is_finished)) {
        return local->dirty ? RD_MERGE_KEEP_LOCAL : RD_MERGE_ACK_ONLY;
    }
    /* The record was touched (an audiobook played, hidden or unhidden) but holds the ebook
     * position we already knew: the pages turned here since are the newer reading. */
    if (local->dirty && local->has_base &&
        same_position(remote, local->base_location, local->base_progress, local->base_finished)) {
        return RD_MERGE_STALE_ECHO;
    }
    /* Our own older push landing on the server after we moved on. The server stamps a record
     * when it gets it, never earlier than we sent it. */
    if (own_pushes) {
        for (int i = 0; i < own_pushes->n; i++) {
            const rd_pushed_t *p = &own_pushes->items[i];
            if (now_server_ms - p->sent_at_server_ms > RD_PUSH_MEMORY_MS) continue; /* forgotten */
            if (p->sent_at_server_ms <= remote->last_update + RD_CLOCK_UNCERTAINTY_MS &&
                same_position(remote, p->ebook_location, p->progress, p->is_finished)) {
                return RD_MERGE_STALE_ECHO;
            }
        }
    }
    if (!local->dirty && local->local_updated_at >= remote->last_update) return RD_MERGE_KEEP_LOCAL;
    return RD_MERGE_TAKE_REMOTE;
}

static double clamp01(double v)
{
    return v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v;
}

bool rd_merge_apply(rd_progress_t *local, const abs_progress_t *remote, rd_merge_t d)
{
    switch (d) {
    case RD_MERGE_KEEP_LOCAL:
        return false;
    case RD_MERGE_STALE_ECHO:
        /* The server holds a page this device has since left: keep ours and push it again,
         * stamped after the server's copy so it wins everywhere. */
        if (local->local_updated_at < remote->last_update + 1) local->local_updated_at = remote->last_update + 1;
        local->remote_updated_at = remote->last_update;
        local->dirty = true;
        return false;
    case RD_MERGE_ACK_ONLY:
        /* Same position, but the server may have hidden or unhidden it. */
        local->remote_updated_at = remote->last_update;
        local->dirty = false;
        local->hidden = remote->hide_from_continue;
        rd_progress_set_base(local, remote->ebook_location, remote->has_ebook_progress ? remote->ebook_progress : 0.0,
                             remote->is_finished);
        return false;
    case RD_MERGE_TAKE_REMOTE: {
        int64_t local_at = local->exists ? local->local_updated_at : 0;
        char item[ABS_ID_LEN];
        strcpy(item, remote->item_id);
        memset(local, 0, sizeof(*local));
        strcpy(local->item_id, item);
        /* locator stays "": the reader re-resolves the position from the CFI / progress. */
        strcpy(local->ebook_location, remote->ebook_location);
        local->progress = clamp01(remote->has_ebook_progress ? remote->ebook_progress : remote->is_finished ? 1.0 : 0.0);
        local->is_finished = remote->is_finished;
        local->hidden = remote->hide_from_continue;
        /* The position is now the one read on the other device, at that time: it is when the
         * book was last read (rd_progress_last_read, the library's Reading order). */
        local->local_updated_at = local_at > remote->last_update ? local_at : remote->last_update;
        local->remote_updated_at = remote->last_update;
        local->exists = true;
        rd_progress_set_base(local, remote->ebook_location, remote->has_ebook_progress ? remote->ebook_progress : 0.0,
                             remote->is_finished);
        return true;
    }
    }
    return false;
}

int64_t rd_merge_pushed_remote_updated_at(int64_t sent_at_server_ms, int64_t previous)
{
    /* The server's lastUpdate for our write is at or after the send time; a value a little
     * below it guarantees the echo is recognized while later saves elsewhere are never skipped. */
    int64_t v = sent_at_server_ms - RD_CLOCK_UNCERTAINTY_MS;
    return previous > v ? previous : v;
}

bool rd_merge_was_on_server(const rd_progress_t *local)
{
    return local->exists && !local->dirty && !local->discard_pending && local->remote_updated_at > 0 &&
           (local->progress > 0.0 || local->is_finished);
}

bool rd_merge_missing_means_deleted(const rd_progress_t *local, int64_t requested_at_server_ms)
{
    return rd_merge_was_on_server(local) &&
           local->remote_updated_at + 2 * RD_CLOCK_UNCERTAINTY_MS < requested_at_server_ms;
}
