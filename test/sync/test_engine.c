/* Sync engine scenarios against the fake ABS progress server: the cases of abs-reader's
 * ProgressRepositoryTest.kt that apply to one device (push, pull, stale echo, hide/unhide,
 * mark unread, resetMissing) plus clock skew learned from Date headers. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "abs_client.h"
#include "check.h"
#include "fake_http.h"
#include "rd_sync.h"

static char dir[256];
static int64_t dev_ms;  /* device clock */
static int64_t skew_ms; /* server - device */

static int64_t device_now(void)
{
    return dev_ms;
}

static int64_t server_clock(void)
{
    return dev_ms + skew_ms;
}

typedef struct {
    fake_abs_t srv;
    fake_http_t http;
    abs_client_t client;
    rd_clock_t clock;
    rd_sync_t sync;
} env_t;

static void on_date(int64_t server, int64_t local, void *arg)
{
    rd_clock_record(arg, server, local);
}

static void env_init(env_t *e, int64_t skew)
{
    dev_ms = 1797529000000LL;
    skew_ms = skew;
    fake_abs_init(&e->srv, server_clock, "t");
    fake_http_init(&e->http, fake_abs_handler, &e->srv);
    abs_client_init(&e->client, "https://abs.test", &e->http.ops);
    strcpy(e->client.tokens.access, "t");
    memset(&e->clock, 0, sizeof(e->clock));
    e->client.on_date = on_date;
    e->client.now_ms = device_now;
    e->client.cb_arg = &e->clock;
    memset(&e->sync, 0, sizeof(e->sync));
    e->sync.client = &e->client;
    e->sync.clock = &e->clock;
    e->sync.now_ms = device_now;
    e->sync.books_dir = dir;
}

/* A downloaded book: its directory exists. */
static void add_book(const char *id)
{
    char path[320];
    snprintf(path, sizeof(path), "%s/%s", dir, id);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/progress.json", dir, id);
    remove(path);
}

static void rm_book(const char *id)
{
    char path[320];
    snprintf(path, sizeof(path), "%s/%s/progress.json", dir, id);
    remove(path);
    snprintf(path, sizeof(path), "%s/%s", dir, id);
    rmdir(path);
}

static rd_progress_t load(env_t *e, const char *id)
{
    rd_progress_t p;
    CHECK_EQ_INT(rd_sync_load(&e->sync, id, &p), 0);
    return p;
}

static void push_then_ack_echo(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    CHECK(!p.exists);
    CHECK_EQ_STR(p.item_id, "x");
    rd_push_log_t log = {0};

    rd_sync_local_change(&e.sync, &p, "2:10:0", "epubcfi(/6/6!/4/2/20)", 0.42, false);
    CHECK(p.dirty && p.exists);
    CHECK_EQ_INT(p.local_updated_at, dev_ms);
    dev_ms += 1000;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK(!p.dirty);
    CHECK_EQ_INT(log.n, 1);
    CHECK_CONTAINS(e.http.last_body, "\"hideFromContinueListening\":false");
    fake_rec_t *r = fake_abs_find(&e.srv, "x");
    CHECK(r != NULL);
    CHECK_EQ_STR(r->loc, "epubcfi(/6/6!/4/2/20)");
    CHECK_NEAR(r->prog, 0.42, 1e-12);
    /* remoteUpdatedAt is a little below the send time so the echo is recognized. */
    CHECK(p.remote_updated_at < r->last_update);
    CHECK(e.clock.known);

    /* Saved: the file has the clean state. */
    rd_progress_t f = load(&e, "x");
    CHECK(f.exists && !f.dirty);
    CHECK_EQ_STR(f.locator, "2:10:0");

    /* The server's echo of our own push: acknowledged, our precise locator kept. */
    dev_ms += 2000;
    bool changed = true;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(!changed);
    CHECK_EQ_STR(p.locator, "2:10:0");
    CHECK_EQ_INT(p.remote_updated_at, r->last_update);

    /* Nothing dirty: no request. */
    int before = e.http.nreq;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_INT(e.http.nreq, before);
    rm_book("x");
}

static void pull_takes_newer_remote_and_keeps_newer_local(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    rd_sync_local_change(&e.sync, &p, "1:0:0", "epubcfi(/6/4!/4)", 0.1, false);
    rd_sync_push(&e.sync, &p, &log);

    /* Another device reads on, a minute later. */
    dev_ms += 60000;
    fake_abs_put(&e.srv, "x", "epubcfi(/6/14!/4/2)", 0.7, false, 0);
    dev_ms += 1000;
    bool changed = false;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(changed);
    CHECK_EQ_STR(p.ebook_location, "epubcfi(/6/14!/4/2)");
    CHECK_EQ_STR(p.locator, ""); /* the reader re-resolves the CFI */
    CHECK_NEAR(p.progress, 0.7, 1e-12);
    CHECK(!p.dirty);
    const rd_progress_t saved = load(&e, "x");
    CHECK_EQ_STR(saved.ebook_location, "epubcfi(/6/14!/4/2)");

    /* A page turned here after that, not pushed yet, beats the older server copy. */
    dev_ms += 5000;
    rd_sync_local_change(&e.sync, &p, "7:3:0", "epubcfi(/6/16!/4)", 0.72, false);
    changed = true;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(!changed);
    CHECK(p.dirty);
    CHECK_EQ_STR(p.locator, "7:3:0");

    /* Never opened anywhere: 404 is not an error. */
    add_book("fresh");
    rd_progress_t q = load(&e, "fresh");
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &q, NULL, &changed), ABS_OK);
    CHECK(!changed && !q.exists);
    rm_book("fresh");
    rm_book("x");
}

/* The page this device turned back from reaches the server after the turn back. */
static env_t *patch_env;
static rd_progress_t *patch_p;
static void turn_back_during_patch(void *arg)
{
    (void)arg;
    dev_ms += 300;
    rd_sync_local_change(&patch_env->sync, patch_p, "5:9:0", "epubcfi(/6/10!/4/2/10)", 0.41, false);
    dev_ms += 200; /* the server stamps the push after the turn back */
    patch_env->srv.during_patch = NULL;
}

static void late_echo_of_a_page_we_turned_back_from_is_not_another_device(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    const char *page_n = "epubcfi(/6/10!/4/2/20)", *page_back = "epubcfi(/6/10!/4/2/10)";
    rd_sync_local_change(&e.sync, &p, "5:10:0", page_n, 0.42, false);
    patch_env = &e;
    patch_p = &p;
    e.srv.during_patch = turn_back_during_patch;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK(p.dirty); /* the turn back stays unpushed */

    /* The server holds page N, stamped after the turn back. */
    fake_rec_t *r = fake_abs_find(&e.srv, "x");
    CHECK_EQ_STR(r->loc, page_n);
    CHECK(r->last_update > p.local_updated_at);
    dev_ms += 1000;
    bool changed = true;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(!changed); /* no "read on another device" jump */
    CHECK_EQ_STR(p.ebook_location, page_back);
    CHECK_NEAR(p.progress, 0.41, 0);
    CHECK(p.dirty);
    CHECK(p.local_updated_at > r->last_update);

    /* Without the push log (and without knowing the server's last position, which here is
     * page N itself) the same copy would have been taken for another device. */
    rd_progress_t copy = p;
    copy.has_base = false;
    copy.local_updated_at = r->last_update - 100;
    copy.remote_updated_at = 0;
    abs_progress_t remote;
    CHECK_EQ_INT(abs_get_progress(&e.client, "x", &remote), ABS_OK);
    CHECK_EQ_INT(rd_merge_decide(&copy, &remote, NULL, server_clock()), RD_MERGE_TAKE_REMOTE);

    /* Pushing again puts the server on our page. */
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, page_back);
    CHECK(!p.dirty);

    /* The same, but nothing pulls and the reader's next push comes 5 minutes later: the
     * late echo is still ours, so the turn back is pushed. */
    rd_sync_local_change(&e.sync, &p, "5:10:0", page_n, 0.42, false);
    e.srv.during_patch = turn_back_during_patch;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK(p.dirty);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, page_n);
    dev_ms += 5 * 60000;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, page_back);
    CHECK(!p.dirty);
    rm_book("x");
}

static void turn_back_same_ms(void *arg)
{
    (void)arg;
    rd_sync_local_change(&patch_env->sync, patch_p, "5:9:0", "epubcfi(/6/10!/4/2/10)", 0.41, false);
    patch_env->srv.during_patch = NULL;
}

static void a_page_turn_in_the_same_millisecond_as_the_push_stays_dirty(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_sync_local_change(&e.sync, &p, "5:10:0", "epubcfi(/6/10!/4/2/20)", 0.42, false);
    patch_env = &e;
    patch_p = &p;
    e.srv.during_patch = turn_back_same_ms; /* dev_ms doesn't move: same timestamp */
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, NULL), ABS_OK);
    CHECK(p.dirty);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, NULL), ABS_OK);
    CHECK(!p.dirty);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, "epubcfi(/6/10!/4/2/10)");
    rm_book("x");
}

static void same_echo_after_clean_pushes_is_ignored_but_other_devices_are_not(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    const char *page_n = "epubcfi(/6/10!/4/2/20)", *page_back = "epubcfi(/6/10!/4/2/10)";
    rd_sync_local_change(&e.sync, &p, "a", page_n, 0.42, false);
    rd_sync_push(&e.sync, &p, &log);
    dev_ms += 5000;
    rd_sync_local_change(&e.sync, &p, "b", page_back, 0.41, false);
    rd_sync_push(&e.sync, &p, &log);
    CHECK(!p.dirty);
    /* A slow, earlier request for page N lands last. */
    dev_ms += 500;
    fake_abs_put(&e.srv, "x", page_n, 0.42, false, 0);
    bool changed = true;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(!changed);
    CHECK_EQ_STR(p.ebook_location, page_back);
    CHECK(p.dirty); /* re-pushed so the server ends on our page */
    rd_sync_push(&e.sync, &p, &log);

    /* Another device's position is still taken after we pushed. */
    dev_ms += 500;
    fake_abs_put(&e.srv, "x", "epubcfi(/6/14!/4/2)", 0.7, false, 0);
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(changed);
    CHECK_NEAR(p.progress, 0.7, 0);
    rm_book("x");
}

static void hide_and_unhide(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/4!/4)", 0.3, false);
    rd_sync_push(&e.sync, &p, &log);
    /* Hidden on another device (same position): the flag is taken, nothing moves. */
    dev_ms += 3000;
    fake_rec_t *r = fake_abs_find(&e.srv, "x");
    r->hidden = true;
    r->last_update = server_clock();
    bool changed = true;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(!changed && p.hidden);
    CHECK_EQ_INT(p.remote_updated_at, r->last_update);
    /* Reading again unhides, here and on the server. */
    dev_ms += 1000;
    rd_sync_local_change(&e.sync, &p, "b", "epubcfi(/6/4!/6)", 0.35, false);
    CHECK(!p.hidden);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK(!r->hidden);
    rm_book("x");
}

static void mark_unread_deletes_the_server_record_by_its_id(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("item1");
    rd_progress_t p = load(&e, "item1");
    rd_push_log_t log = {0};
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/8!/4)", 0.4, false);
    rd_sync_push(&e.sync, &p, &log);
    char rec_id[ABS_ID_LEN];
    strcpy(rec_id, fake_abs_find(&e.srv, "item1")->id);
    fake_rec_t old = *fake_abs_find(&e.srv, "item1");

    /* Offline: the delete stays queued. */
    dev_ms += 2000;
    rd_sync_mark_unread(&e.sync, &p);
    CHECK(p.dirty && p.discard_pending);
    CHECK_NEAR(p.progress, 0, 0);
    e.http.down = true;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_ERR_NETWORK);
    CHECK(p.discard_pending);
    e.http.down = false;

    int patches = e.srv.npatch;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    char line[128];
    snprintf(line, sizeof(line), "DELETE /api/me/progress/%s", rec_id);
    CHECK(fake_logged(&e.http, line));
    CHECK_EQ_INT(e.srv.npatch, patches); /* no PATCH */
    CHECK(fake_abs_find(&e.srv, "item1") == NULL);
    CHECK(!p.dirty && !p.discard_pending);
    rd_progress_t f = load(&e, "item1");
    CHECK(!f.dirty && !f.discard_pending);

    /* A late copy of the old record doesn't bring it back. */
    abs_progress_t late;
    memset(&late, 0, sizeof(late));
    strcpy(late.item_id, "item1");
    late.has_ebook_progress = true;
    late.ebook_progress = old.prog;
    strcpy(late.ebook_location, old.loc);
    late.last_update = old.last_update;
    CHECK_EQ_INT(rd_merge_decide(&p, &late, &log, server_clock()), RD_MERGE_KEEP_LOCAL);
    rm_book("item1");
}

static void reading_elsewhere_after_marking_unread_wins_over_the_delete(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/4!/4)", 0.4, false);
    rd_sync_push(&e.sync, &p, &log);
    dev_ms += 1000;
    rd_sync_mark_unread(&e.sync, &p);
    dev_ms += 2000;
    fake_abs_put(&e.srv, "x", "epubcfi(/6/8!/4)", 0.6, false, 0);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_INT(e.srv.ndelete, 0);
    CHECK_NEAR(p.progress, 0.6, 0);
    CHECK(!p.dirty && !p.discard_pending);

    /* Marked unread right after our own push: the server's copy can look newer than the mark
     * (the clock estimate is +-1 s), but it is our own echo, so it is deleted all the same. */
    dev_ms += 1000;
    rd_sync_local_change(&e.sync, &p, "c", "epubcfi(/6/4!/10)", 0.5, false);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    e.clock.offset_ms -= 1500; /* our estimate is now well behind the server */
    rd_sync_mark_unread(&e.sync, &p);
    CHECK(p.local_updated_at < fake_abs_find(&e.srv, "x")->last_update);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_INT(e.srv.ndelete, 1);
    CHECK(!p.dirty && !p.discard_pending);
    CHECK(fake_abs_find(&e.srv, "x") == NULL);

    /* Turning a page after "mark unread" cancels the pending delete. */
    rd_sync_mark_unread(&e.sync, &p);
    rd_sync_local_change(&e.sync, &p, "b", "epubcfi(/6/4!/8)", 0.05, false);
    CHECK(!p.discard_pending);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_INT(e.srv.ndelete, 1); /* no new delete */
    CHECK_NEAR(fake_abs_find(&e.srv, "x")->prog, 0.05, 0);
    rm_book("x");
}

static void failed_push_stays_dirty(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/4!/4)", 0.3, false);
    e.srv.patch_status = 503;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, NULL), ABS_ERR_HTTP);
    CHECK(p.dirty);
    /* Item deleted from the server: nothing to sync to, stop trying. */
    e.srv.patch_status = 404;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, NULL), ABS_OK);
    CHECK(!p.dirty);
    CHECK_EQ_INT(p.remote_updated_at, 0);
    /* Expired session: stays dirty. */
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/4!/6)", 0.31, false);
    e.srv.patch_status = 0;
    strcpy(e.client.tokens.access, "expired");
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, NULL), ABS_ERR_UNAUTHORIZED);
    CHECK(p.dirty);
    rm_book("x");
}

/* Read here offline, then read further on the phone: the page queued here is older than the
 * phone's, so when the T5 is back online it must not overwrite the phone's position. */
static void a_queued_offline_page_does_not_overwrite_a_newer_one_from_another_device(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    rd_sync_local_change(&e.sync, &p, "1:0:0", "epubcfi(/6/4!/4)", 0.1, false);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);

    /* On the train: pages turned, the push on close finds no network. */
    dev_ms += 60000;
    rd_sync_local_change(&e.sync, &p, "3:0:0", "epubcfi(/6/8!/4)", 0.3, false);
    e.http.down = true;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_ERR_NETWORK);
    CHECK_EQ_INT(rd_sync_save(&e.sync, &p), 0);
    e.http.down = false;

    /* An hour later the phone reads on from there. */
    dev_ms += 60 * 60000LL;
    fake_abs_put(&e.srv, "x", "epubcfi(/6/14!/4)", 0.6, false, 0);

    /* Home again, the T5 syncs its library: the phone's place stays, and is taken here. */
    dev_ms += 60 * 60000LL;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, "epubcfi(/6/14!/4)");
    CHECK_NEAR(fake_abs_find(&e.srv, "x")->prog, 0.6, 0);
    rd_progress_t f = load(&e, "x");
    CHECK_EQ_STR(f.ebook_location, "epubcfi(/6/14!/4)");
    CHECK(!f.dirty);

    /* The same with the book still open (the push before sleep, then "Sync now"): the push
     * leaves the server alone and the pull that follows offers the phone's place. */
    dev_ms += 60000;
    p = load(&e, "x");
    rd_sync_local_change(&e.sync, &p, "5:0:0", "epubcfi(/6/10!/4)", 0.5, false);
    p.local_updated_at = fake_abs_find(&e.srv, "x")->last_update - 60000; /* read before the phone */
    fake_abs_put(&e.srv, "x", "epubcfi(/6/16!/4)", 0.7, false, 0);
    dev_ms += 10 * 60000LL;
    int patches = e.srv.npatch;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK_EQ_INT(e.srv.npatch, patches);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, "epubcfi(/6/16!/4)");
    CHECK(p.dirty); /* unchanged: the pull decides */
    bool changed = false;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(changed);
    CHECK_EQ_STR(p.ebook_location, "epubcfi(/6/16!/4)");

    /* A check that can't reach the server (offline, a revoked key) keeps the page queued. */
    rd_sync_local_change(&e.sync, &p, "8:0:0", "epubcfi(/6/18!/4)", 0.8, false);
    dev_ms += 10 * 60000LL;
    e.http.down = true;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_ERR_NETWORK);
    CHECK(p.dirty);
    e.http.down = false;
    strcpy(e.client.tokens.access, "revoked");
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_ERR_UNAUTHORIZED);
    CHECK(p.dirty);
    strcpy(e.client.tokens.access, "t");

    /* A page turned here after the phone's save is still pushed. */
    dev_ms += 10 * 60000LL;
    rd_sync_local_change(&e.sync, &p, "9:0:0", "epubcfi(/6/20!/4)", 0.9, false);
    dev_ms += 10 * 60000LL;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    CHECK(!p.dirty);
    CHECK_EQ_STR(fake_abs_find(&e.srv, "x")->loc, "epubcfi(/6/20!/4)");
    rm_book("x");
}

static void clock_skew_learned_from_date_headers(void)
{
    /* The device runs 10 minutes fast. Without the offset, another device's save made 2
     * minutes after our push would look older than our push and be ignored. */
    env_t e;
    env_init(&e, -10 * 60000LL);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    /* The first exchange teaches the offset (the UI syncs on open). */
    bool changed;
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(e.clock.known);
    CHECK(llabs(e.clock.offset_ms - skew_ms) <= 1000);
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/4!/4)", 0.3, false);
    CHECK(llabs(p.local_updated_at - server_clock()) <= 1000); /* stamped on the server's clock */
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    dev_ms += 2 * 60000;
    fake_abs_put(&e.srv, "x", "epubcfi(/6/10!/4)", 0.6, false, 0);
    CHECK_EQ_INT(rd_sync_pull(&e.sync, &p, &log, &changed), ABS_OK);
    CHECK(changed);
    CHECK_NEAR(p.progress, 0.6, 0);
    rm_book("x");
}

static void sync_all_pushes_pulls_and_resets(void)
{
    env_t e;
    env_init(&e, 0);
    const char *ids[] = {"dirty", "older", "gone", "kept", "open", "unpushed", "new"};
    for (int i = 0; i < 7; i++) add_book(ids[i]);
    rd_progress_t p;
    rd_push_log_t log = {0};

    /* Server copies confirmed earlier. */
    const char *synced[] = {"older", "gone", "kept", "open"};
    for (int i = 0; i < 4; i++) {
        p = load(&e, synced[i]);
        rd_sync_local_change(&e.sync, &p, "l", "epubcfi(/6/4!/4)", 0.4, false);
        rd_sync_push(&e.sync, &p, &log);
    }
    dev_ms += 10000;
    /* Local changes: one to push, one never pushed (no server record). */
    p = load(&e, "dirty");
    rd_sync_local_change(&e.sync, &p, "d", "epubcfi(/6/6!/4)", 0.25, false);
    rd_sync_save(&e.sync, &p);
    p = load(&e, "unpushed");
    rd_sync_local_change(&e.sync, &p, "u", "epubcfi(/6/6!/6)", 0.6, false);
    rd_sync_save(&e.sync, &p);
    /* Elsewhere: "older" and the open book read on, "gone" marked unread, "new" started. */
    dev_ms += 5000;
    fake_abs_put(&e.srv, "older", "epubcfi(/6/12!/4)", 0.8, false, 0);
    fake_abs_put(&e.srv, "open", "epubcfi(/6/20!/4)", 0.9, false, 0);
    fake_abs_put(&e.srv, "new", "epubcfi(/6/8!/4)", 0.15, false, 0);
    fake_abs_find(&e.srv, "gone")->used = false;
    /* An audiobook-only record and a book that isn't downloaded are ignored. */
    fake_abs_put(&e.srv, "audio", "", 0, false, 0);
    fake_abs_put(&e.srv, "elsewhere", "epubcfi(/6/2!/4)", 0.5, false, 0);
    dev_ms += 5000;

    /* The open book lives in RAM: sync_all merges into that copy. */
    rd_progress_t open = load(&e, "open");
    rd_push_log_t open_log = {0};
    e.sync.open_book = &open;
    e.sync.open_log = &open_log;
    e.http.down = true;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_ERR_NETWORK);
    CHECK(load(&e, "dirty").dirty);
    e.http.down = false;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);

    CHECK(!load(&e, "dirty").dirty);
    CHECK_NEAR(fake_abs_find(&e.srv, "dirty")->prog, 0.25, 0);
    CHECK(!load(&e, "unpushed").dirty);
    CHECK_NEAR(load(&e, "older").progress, 0.8, 0);
    CHECK_NEAR(load(&e, "new").progress, 0.15, 0);
    const rd_progress_t fresh = load(&e, "new");
    CHECK_EQ_STR(fresh.ebook_location, "epubcfi(/6/8!/4)");
    CHECK_NEAR(load(&e, "kept").progress, 0.4, 0);
    rd_progress_t g = load(&e, "gone");
    CHECK_NEAR(g.progress, 0, 0);
    CHECK_EQ_STR(g.ebook_location, "");
    CHECK(!g.dirty);
    CHECK(e.sync.open_changed);
    CHECK_NEAR(open.progress, 0.9, 0);
    CHECK_NEAR(load(&e, "open").progress, 0.9, 0); /* saved too */
    char path[320];
    snprintf(path, sizeof(path), "%s/elsewhere", dir);
    CHECK(access(path, F_OK) != 0); /* not downloaded: not created */

    /* A second run changes nothing and pushes nothing. */
    int patches = e.srv.npatch;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK(!e.sync.open_changed);
    CHECK_EQ_INT(e.srv.npatch, patches);

    for (int i = 0; i < 7; i++) rm_book(ids[i]);
}

static void sync_all_keeps_a_record_pushed_just_before_the_list(void)
{
    /* Pushed a moment ago but not in the list yet (resetMissing's grace period). */
    env_t e;
    env_init(&e, 0);
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_sync_local_change(&e.sync, &p, "a", "epubcfi(/6/4!/4)", 0.4, false);
    rd_sync_push(&e.sync, &p, NULL);
    fake_abs_find(&e.srv, "x")->used = false;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK_NEAR(load(&e, "x").progress, 0.4, 0);
    rm_book("x");
}

/* Ebooks started on another device that aren't on the card, for the Reading tab. */
static void sync_all_lists_ebooks_started_elsewhere(void)
{
    env_t e;
    env_init(&e, 0);
    const int64_t t = dev_ms - 1000000;
    add_book("here");
    char epub[320];
    snprintf(epub, sizeof(epub), "%s/here/book.epub", dir);
    FILE *f = fopen(epub, "w");
    CHECK(f != NULL);
    if (f) fclose(f);
    add_book("failed"); /* a folder, but the download never finished */
    fake_abs_put(&e.srv, "here", "epubcfi(/6/2!/4)", 0.5, false, t + 90);
    fake_abs_put(&e.srv, "failed", "epubcfi(/6/2!/4)", 0.3, false, t + 20);
    fake_abs_put(&e.srv, "old", "epubcfi(/6/2!/4)", 0.1, false, t + 10);
    fake_abs_put(&e.srv, "new", "epubcfi(/6/2!/4)", 0.4, false, t + 80);
    fake_abs_put(&e.srv, "audio", "", 0, false, t + 95);
    fake_abs_put(&e.srv, "done", "epubcfi(/6/2!/4)", 1.0, true, t + 96);
    fake_abs_put(&e.srv, "hidden", "epubcfi(/6/2!/4)", 0.6, false, t + 97)->hidden = true;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK_EQ_INT(e.sync.nstarted, 3);
    CHECK_EQ_STR(e.sync.started[0].item_id, "new");
    CHECK_NEAR(e.sync.started[0].progress, 0.4, 0);
    CHECK_EQ_STR(e.sync.started[1].item_id, "failed");
    CHECK_EQ_STR(e.sync.started[2].item_id, "old");

    /* More than fit, oldest listed first: the last read ones are kept, in order. */
    for (int i = 0; i < RD_STARTED_MAX + 2; i++) {
        char id[16];
        snprintf(id, sizeof(id), "m%d", i);
        fake_abs_put(&e.srv, id, "epubcfi(/6/2!/4)", 0.2, false, t + 100 + i);
    }
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK); /* starts a new list, not after the old one */
    CHECK_EQ_INT(e.sync.nstarted, RD_STARTED_MAX);
    char want[16];
    snprintf(want, sizeof(want), "m%d", RD_STARTED_MAX + 1);
    CHECK_EQ_STR(e.sync.started[0].item_id, want);
    CHECK_EQ_STR(e.sync.started[RD_STARTED_MAX - 1].item_id, "m2");
    remove(epub);
    rm_book("here");
    rm_book("failed");
}

/* The progress.json lock is held around file access only: the UI waits for it. */
static int lock_depth, lock_taken;

static void t_lock(void)
{
    CHECK_EQ_INT(lock_depth, 0); /* not recursive */
    lock_depth++;
    lock_taken++;
}

static void t_unlock(void)
{
    lock_depth--;
}

static void pages_read_during_push(void *arg)
{
    env_t *e = arg;
    CHECK_EQ_INT(lock_depth, 0);
    /* the reader turns pages, saves and closes the book while the request is out */
    rd_progress_t p = load(e, "x");
    dev_ms += 4000;
    rd_sync_local_change(&e->sync, &p, "5:0:0", "epubcfi(/6/12!/4)", 0.5, false);
    CHECK_EQ_INT(rd_sync_save(&e->sync, &p), 0);
}

static void pages_saved_while_a_push_is_out_are_kept(void)
{
    env_t e;
    env_init(&e, 0);
    e.sync.lock = t_lock;
    e.sync.unlock = t_unlock;
    lock_depth = lock_taken = 0;
    add_book("x");
    rd_progress_t p = load(&e, "x");
    rd_push_log_t log = {0};
    rd_sync_local_change(&e.sync, &p, "1:0:0", "epubcfi(/6/4!/4)", 0.1, false);
    CHECK_EQ_INT(rd_sync_save(&e.sync, &p), 0);
    e.srv.during_patch = pages_read_during_push;
    e.srv.during_arg = &e;
    CHECK_EQ_INT(rd_sync_push(&e.sync, &p, &log), ABS_OK);
    e.srv.during_patch = NULL;
    CHECK(lock_taken > 0);
    CHECK_EQ_INT(lock_depth, 0);

    rd_progress_t f = load(&e, "x"); /* not the 10% the push had */
    CHECK_NEAR(f.progress, 0.5, 0);
    CHECK_EQ_STR(f.locator, "5:0:0");
    CHECK(f.dirty);
    CHECK_EQ_INT(rd_sync_push(&e.sync, &f, &log), ABS_OK);
    CHECK_NEAR(fake_abs_find(&e.srv, "x")->prog, 0.5, 0);
    rm_book("x");
}

/* The server stamps an item's one record when its audiobook is played too: a newer
 * lastUpdate on the ebook position we already had is no newer reading. */
static void the_audiobook_played_elsewhere_does_not_undo_offline_pages(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    fake_abs_put(&e.srv, "x", "epubcfi(/6/4!/4)", 0.1, false, 0);
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    rd_progress_t p = load(&e, "x");
    CHECK_NEAR(p.progress, 0.1, 0);
    dev_ms += 60000;
    rd_sync_local_change(&e.sync, &p, "5:0:0", "epubcfi(/6/12!/4)", 0.5, false);
    CHECK_EQ_INT(rd_sync_save(&e.sync, &p), 0);
    dev_ms += 3600000;
    fake_abs_find(&e.srv, "x")->last_update = server_clock();
    dev_ms += 3600000;
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK_NEAR(load(&e, "x").progress, 0.5, 0);
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK_NEAR(fake_abs_find(&e.srv, "x")->prog, 0.5, 0);

    /* read further on another device after that: taken as before */
    dev_ms += 60000;
    fake_abs_put(&e.srv, "x", "epubcfi(/6/20!/4)", 0.8, false, 0);
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    CHECK_NEAR(load(&e, "x").progress, 0.8, 0);
    rm_book("x");
}

static void damaged_me(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    if (strncmp(fake_path(req), "/api/me", 7) == 0 && !strstr(fake_path(req), "progress/")) {
        fake_respond(resp, 200, "{\"id\":\"u\",\"mediaProgress\":[{\"id\":\"p\",\"libraryItemId\":\"x\",\"ebookProgress\":oops}]}");
        return;
    }
    fake_abs_handler(f, req, resp);
}

static void an_unreadable_record_is_not_a_deleted_one(void)
{
    env_t e;
    env_init(&e, 0);
    add_book("x");
    fake_abs_put(&e.srv, "x", "epubcfi(/6/12!/4)", 0.5, false, 0);
    CHECK_EQ_INT(rd_sync_all(&e.sync), ABS_OK);
    dev_ms += 3600000;
    e.http.handler = damaged_me;
    CHECK(rd_sync_all(&e.sync) != ABS_OK);
    CHECK_NEAR(load(&e, "x").progress, 0.5, 0); /* was reset to the start of the book */
    rm_book("x");
}

int main(void)
{
    snprintf(dir, sizeof(dir), "/tmp/rd_engine_XXXXXX");
    if (!mkdtemp(dir)) return 2;
    RUN(push_then_ack_echo);
    RUN(pull_takes_newer_remote_and_keeps_newer_local);
    RUN(late_echo_of_a_page_we_turned_back_from_is_not_another_device);
    RUN(a_page_turn_in_the_same_millisecond_as_the_push_stays_dirty);
    RUN(same_echo_after_clean_pushes_is_ignored_but_other_devices_are_not);
    RUN(hide_and_unhide);
    RUN(mark_unread_deletes_the_server_record_by_its_id);
    RUN(reading_elsewhere_after_marking_unread_wins_over_the_delete);
    RUN(failed_push_stays_dirty);
    RUN(a_queued_offline_page_does_not_overwrite_a_newer_one_from_another_device);
    RUN(clock_skew_learned_from_date_headers);
    RUN(sync_all_pushes_pulls_and_resets);
    RUN(sync_all_keeps_a_record_pushed_just_before_the_list);
    RUN(sync_all_lists_ebooks_started_elsewhere);
    RUN(pages_saved_while_a_push_is_out_are_kept);
    RUN(the_audiobook_played_elsewhere_does_not_undo_offline_pages);
    RUN(an_unreadable_record_is_not_a_deleted_one);
    rmdir(dir);
    CHECK_DONE();
}
