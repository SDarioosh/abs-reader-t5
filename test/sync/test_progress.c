/* progress.json: JSON round trip and atomic file save/load. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "check.h"
#include "rd_sync.h"

static char dir[256];

static rd_progress_t sample(void)
{
    rd_progress_t p;
    memset(&p, 0, sizeof(p));
    strcpy(p.item_id, "li_8f3a");
    strcpy(p.locator, "3:41:118");
    strcpy(p.ebook_location, "epubcfi(/6/8!/4/2/82)");
    p.progress = 0.4321;
    p.is_finished = false;
    p.hidden = true;
    p.local_updated_at = 1797529768792LL; /* > 2^31: ms timestamps */
    p.remote_updated_at = 1797529767000LL;
    p.dirty = true;
    p.discard_pending = false;
    p.exists = true;
    return p;
}

static bool same(const rd_progress_t *a, const rd_progress_t *b)
{
    return strcmp(a->item_id, b->item_id) == 0 && strcmp(a->locator, b->locator) == 0 &&
           strcmp(a->ebook_location, b->ebook_location) == 0 && a->progress == b->progress &&
           a->is_finished == b->is_finished && a->hidden == b->hidden &&
           a->local_updated_at == b->local_updated_at && a->remote_updated_at == b->remote_updated_at &&
           a->dirty == b->dirty && a->discard_pending == b->discard_pending && a->exists == b->exists;
}

static void json_round_trip(void)
{
    rd_progress_t p = sample(), q;
    char *j = rd_progress_to_json(&p);
    CHECK(j != NULL);
    CHECK_EQ_INT(rd_progress_from_json(j, &q), 0);
    CHECK(same(&p, &q));
    free(j);

    /* No CFI is stored as null and read back as "". */
    p.ebook_location[0] = '\0';
    p.discard_pending = true;
    j = rd_progress_to_json(&p);
    CHECK_CONTAINS(j, "\"ebook_location\":null");
    CHECK_EQ_INT(rd_progress_from_json(j, &q), 0);
    CHECK(same(&p, &q));
    free(j);

    CHECK_EQ_INT(rd_progress_from_json("not json", &q), -1);
    CHECK_EQ_INT(rd_progress_from_json(NULL, &q), -1);
    /* Out-of-range progress is clamped; an over-long locator is dropped, not cut. */
    CHECK_EQ_INT(rd_progress_from_json("{\"progress\":1.5,\"locator\":\"0123456789012345678901234567890123456789012345678901\"}", &q), 0);
    CHECK_NEAR(q.progress, 1.0, 0);
    CHECK_EQ_STR(q.locator, "");
    CHECK(q.exists);
}

static void file_save_and_load(void)
{
    char path[320];
    snprintf(path, sizeof(path), "%s/progress.json", dir);
    rd_progress_t p = sample(), q;
    q.exists = true;
    CHECK_EQ_INT(rd_progress_load(path, &q), 0); /* missing file */
    CHECK(!q.exists);
    CHECK_EQ_INT(rd_progress_save(path, &p), 0);
    CHECK_EQ_INT(rd_progress_load(path, &q), 0);
    CHECK(same(&p, &q));
    /* Overwrite, and no .tmp left behind. */
    p.progress = 0.9;
    CHECK_EQ_INT(rd_progress_save(path, &p), 0);
    CHECK_EQ_INT(rd_progress_load(path, &q), 0);
    CHECK_NEAR(q.progress, 0.9, 0);
    char tmp[340];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    CHECK(access(tmp, F_OK) != 0);

    /* Power lost between remove() and rename() on FAT: the .tmp is read. */
    CHECK_EQ_INT(rename(path, tmp), 0);
    CHECK_EQ_INT(rd_progress_load(path, &q), 0);
    CHECK(q.exists);
    CHECK_NEAR(q.progress, 0.9, 0);
    remove(tmp);

    /* A corrupt file is an error, not an empty record. */
    FILE *f = fopen(path, "w");
    fputs("{\"progress\":", f);
    fclose(f);
    CHECK_EQ_INT(rd_progress_load(path, &q), -1);
    remove(path);

    /* Unwritable location. */
    char bad[340];
    snprintf(bad, sizeof(bad), "%s/no-such-dir/progress.json", dir);
    CHECK_EQ_INT(rd_progress_save(bad, &p), -1);
}

/* The Downloaded tab's Recent order: last read first, never-opened books by title. */
typedef struct {
    const char *title;
    int64_t at;
} recent_t;

static int cmp_recent(const void *a, const void *b)
{
    const recent_t *x = a, *y = b;
    return rd_progress_cmp_recent(x->at, x->title, y->at, y->title);
}

static void recent_order(void)
{
    rd_progress_t p = sample();
    CHECK_EQ_INT(rd_progress_last_read(&p), 1797529768792LL);
    p.exists = false;
    CHECK_EQ_INT(rd_progress_last_read(&p), 0); /* no progress.json yet */
    CHECK_EQ_INT(rd_progress_last_read(NULL), 0);
    p.exists = true;
    p.local_updated_at = -5; /* a damaged file */
    p.remote_updated_at = 0;
    CHECK_EQ_INT(rd_progress_last_read(&p), 0);

    /* Read further on the phone yesterday and taken here: that's when it was last read, not
     * the older page turn on this reader (or never, for a book downloaded after it). */
    p = sample();
    p.dirty = false;
    abs_progress_t r;
    memset(&r, 0, sizeof(r));
    strcpy(r.item_id, p.item_id);
    strcpy(r.ebook_location, "epubcfi(/6/20!/4)");
    r.has_ebook_progress = true;
    r.ebook_progress = 0.8;
    r.last_update = p.local_updated_at + 86400000LL;
    CHECK(rd_merge_apply(&p, &r, RD_MERGE_TAKE_REMOTE));
    CHECK_EQ_INT(rd_progress_last_read(&p), r.last_update);
    rd_progress_t fresh;
    memset(&fresh, 0, sizeof(fresh));
    CHECK(rd_merge_apply(&fresh, &r, RD_MERGE_TAKE_REMOTE));
    CHECK_EQ_INT(rd_progress_last_read(&fresh), r.last_update);
    /* Our own push confirmed: still the page turn's time (the push came later). */
    p = sample();
    p.remote_updated_at = rd_merge_pushed_remote_updated_at(p.local_updated_at + 5 * 60000, 0);
    CHECK_EQ_INT(rd_progress_last_read(&p), p.local_updated_at);

    recent_t books[] = {
        {"zebra", 0}, {"Middle", 1797529700000LL}, {"apple", 0}, {"Newest", 1797529768792LL},
        {"Banana", 0}, {"Old", 1600000000000LL},
    };
    qsort(books, sizeof(books) / sizeof(books[0]), sizeof(books[0]), cmp_recent);
    CHECK_EQ_STR(books[0].title, "Newest");
    CHECK_EQ_STR(books[1].title, "Middle");
    CHECK_EQ_STR(books[2].title, "Old");
    CHECK_EQ_STR(books[3].title, "apple");
    CHECK_EQ_STR(books[4].title, "Banana");
    CHECK_EQ_STR(books[5].title, "zebra");
    CHECK_EQ_INT(rd_progress_cmp_recent(5, NULL, 5, NULL), 0);
}

int main(void)
{
    snprintf(dir, sizeof(dir), "/tmp/rd_progress_XXXXXX");
    if (!mkdtemp(dir)) return 2;
    RUN(json_round_trip);
    RUN(file_save_and_load);
    RUN(recent_order);
    rmdir(dir);
    CHECK_DONE();
}
