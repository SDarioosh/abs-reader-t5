/* Merge rules and server clock: the cases of abs-reader's ProgressMergeTest.kt (ProgressMergeTest
 * and ClockSkewTest), so the C port provably decides the same way, plus the C-only parts
 * (push log, apply, resetMissing rules, Date parsing). */
/* LOCAL(...)/REMOTE(...) override default fields on purpose, like Kotlin default arguments. */
#pragma GCC diagnostic ignored "-Woverride-init"

#include "check.h"
#include "rd_http.h"
#include "rd_sync.h"

typedef struct {
    double progress;
    const char *location;
    int64_t local_at, remote_at;
    bool dirty, finished;
} local_args_t;

/* Defaults of the Kotlin test's local(): 0.3, "epubcfi(/6/4!/4)", 1000, 900, clean. */
#define LOCAL(...) make_local((local_args_t){.progress = 0.3, .location = "epubcfi(/6/4!/4)", \
                                             .local_at = 1000, .remote_at = 900, __VA_ARGS__})
static rd_progress_t make_local(local_args_t a)
{
    rd_progress_t p;
    memset(&p, 0, sizeof(p));
    strcpy(p.item_id, "item");
    strcpy(p.locator, "{}");
    p.progress = a.progress;
    if (a.location) strcpy(p.ebook_location, a.location);
    p.local_updated_at = a.local_at;
    p.remote_updated_at = a.remote_at;
    p.dirty = a.dirty;
    p.is_finished = a.finished;
    p.exists = true;
    return p;
}

typedef struct {
    double progress;
    const char *location;
    int64_t at;
    bool finished;
} remote_args_t;

/* Defaults of remote(): 0.5, "epubcfi(/6/8!/4)", at 2000. */
#define REMOTE(...) make_remote((remote_args_t){.progress = 0.5, .location = "epubcfi(/6/8!/4)", .at = 2000, __VA_ARGS__})
static abs_progress_t make_remote(remote_args_t a)
{
    abs_progress_t r;
    memset(&r, 0, sizeof(r));
    strcpy(r.item_id, "item");
    r.has_ebook_progress = true;
    r.ebook_progress = a.progress;
    if (a.location) strcpy(r.ebook_location, a.location);
    r.last_update = a.at;
    r.is_finished = a.finished;
    return r;
}

static rd_push_log_t pushed1(const char *loc, double progress, int64_t sent)
{
    rd_push_log_t log;
    memset(&log, 0, sizeof(log));
    rd_pushed_t p;
    memset(&p, 0, sizeof(p));
    strcpy(p.ebook_location, loc);
    p.progress = progress;
    p.sent_at_server_ms = sent;
    rd_push_log_add(&log, &p, sent);
    return log;
}

/* "now" for the push-log filter: right after the remote copies in these cases. */
#define NOW 6000

static void takes_remote_when_nothing_local(void)
{
    abs_progress_t r = REMOTE();
    CHECK_EQ_INT(rd_merge_decide(NULL, &r, NULL, NOW), RD_MERGE_TAKE_REMOTE);
    rd_progress_t none;
    memset(&none, 0, sizeof(none));
    CHECK_EQ_INT(rd_merge_decide(&none, &r, NULL, NOW), RD_MERGE_TAKE_REMOTE);
}

static void ignores_remote_already_seen(void)
{
    rd_progress_t l = LOCAL(.remote_at = 2000);
    abs_progress_t r = REMOTE(.at = 2000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, NULL, NOW), RD_MERGE_KEEP_LOCAL);
}

static void newer_remote_replaces_clean_local(void)
{
    rd_progress_t l = LOCAL();
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, NULL, NOW), RD_MERGE_TAKE_REMOTE);
}

static void newer_remote_replaces_even_unpushed_local(void)
{
    rd_progress_t l = LOCAL(.dirty = true, .local_at = 3000);
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, NULL, NOW), RD_MERGE_TAKE_REMOTE);
}

static void newer_unpushed_local_wins_over_older_remote(void)
{
    rd_progress_t l = LOCAL(.dirty = true, .local_at = 6000);
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, NULL, NOW), RD_MERGE_KEEP_LOCAL);
}

static void server_echo_of_our_push_keeps_precise_locator(void)
{
    rd_progress_t l = LOCAL(.progress = 0.5, .location = "epubcfi(/6/8!/4)");
    abs_progress_t r = REMOTE(.progress = 0.5002, .at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, NULL, NOW), RD_MERGE_ACK_ONLY);
}

static void finished_on_another_device_is_taken(void)
{
    rd_progress_t l = LOCAL();
    abs_progress_t r = REMOTE(.progress = 1.0, .finished = true, .at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, NULL, NOW), RD_MERGE_TAKE_REMOTE);
}

static void our_own_late_push_of_a_page_we_left_is_a_stale_echo(void)
{
    /* We pushed 0.5 at 4000, then turned back to 0.3 at 4500; the server stamped the push at 5000. */
    rd_push_log_t pushed = pushed1("epubcfi(/6/8!/4)", 0.5, 4000);
    rd_progress_t back = LOCAL(.dirty = true, .local_at = 4500);
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&back, &r, NULL, NOW), RD_MERGE_TAKE_REMOTE);
    CHECK_EQ_INT(rd_merge_decide(&back, &r, &pushed, NOW), RD_MERGE_STALE_ECHO);
    back.dirty = false;
    CHECK_EQ_INT(rd_merge_decide(&back, &r, &pushed, NOW), RD_MERGE_STALE_ECHO);
}

static void a_different_position_than_any_we_pushed_is_still_taken(void)
{
    rd_push_log_t pushed = pushed1("epubcfi(/6/8!/4)", 0.5, 4000);
    rd_progress_t l = LOCAL();
    abs_progress_t r = REMOTE(.progress = 0.7, .location = "epubcfi(/6/12!/4)", .at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, &pushed, NOW), RD_MERGE_TAKE_REMOTE);
}

static void a_server_copy_older_than_our_push_is_not_its_echo(void)
{
    rd_push_log_t pushed = pushed1("epubcfi(/6/8!/4)", 0.5, 9000);
    rd_progress_t l = LOCAL();
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, &pushed, 9000), RD_MERGE_TAKE_REMOTE);
}

static void the_echo_of_our_latest_push_is_still_acknowledged(void)
{
    rd_push_log_t pushed = pushed1("epubcfi(/6/8!/4)", 0.5, 4000);
    rd_progress_t l = LOCAL(.progress = 0.5, .location = "epubcfi(/6/8!/4)");
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&l, &r, &pushed, NOW), RD_MERGE_ACK_ONLY);
}

static void pushes_are_forgotten_after_a_while(void)
{
    /* keepRecent: a push older than PUSH_MEMORY_MS goes, a fresh one stays. */
    rd_push_log_t log;
    memset(&log, 0, sizeof(log));
    rd_pushed_t old = {.ebook_location = "a", .progress = 0.1, .sent_at_server_ms = 0};
    rd_pushed_t fresh = {.ebook_location = "b", .progress = 0.2, .sent_at_server_ms = RD_PUSH_MEMORY_MS};
    rd_push_log_add(&log, &old, 0);
    rd_push_log_add(&log, &fresh, RD_PUSH_MEMORY_MS + 1);
    CHECK_EQ_INT(log.n, 1);
    CHECK_EQ_STR(log.items[0].ebook_location, "b");

    /* decide() ignores a push past the memory window even if it's still in the log. */
    rd_push_log_t pushed = pushed1("epubcfi(/6/8!/4)", 0.5, 4000);
    rd_progress_t back = LOCAL(.dirty = true, .local_at = 4500);
    abs_progress_t r = REMOTE(.at = 5000);
    CHECK_EQ_INT(rd_merge_decide(&back, &r, &pushed, 4000 + RD_PUSH_MEMORY_MS + 1), RD_MERGE_TAKE_REMOTE);

    /* The log keeps only the newest RD_MAX_PUSHES. */
    memset(&log, 0, sizeof(log));
    for (int i = 0; i < RD_MAX_PUSHES + 3; i++) {
        rd_pushed_t p = {.progress = i, .sent_at_server_ms = 1000 + i};
        rd_push_log_add(&log, &p, 1000 + i);
    }
    CHECK_EQ_INT(log.n, RD_MAX_PUSHES);
    CHECK_EQ_INT((int)log.items[0].progress, 3);
    CHECK_EQ_INT((int)log.items[RD_MAX_PUSHES - 1].progress, RD_MAX_PUSHES + 2);
}

/* ---- ClockSkewTest ---- */

#define TEN_MINUTES (10 * 60000LL)

static void parses_http_dates(void)
{
    CHECK_EQ_INT(rd_http_parse_date("Sun, 06 Nov 1994 08:49:37 GMT"), 784111777000LL);
    CHECK_EQ_INT(rd_http_parse_date("Thu, 17 Dec 2026 17:49:13 GMT"), 1797529753000LL);
    CHECK_EQ_INT(rd_http_parse_date("Tue, 29 Feb 2028 00:00:00 GMT"), 1835395200000LL);
    CHECK_EQ_INT(rd_http_parse_date("yesterday"), 0);
    CHECK_EQ_INT(rd_http_parse_date(""), 0);
    CHECK_EQ_INT(rd_http_parse_date(NULL), 0);
    CHECK_EQ_INT(rd_http_parse_date("Sun, 06 Nov 1994 08:49:37 PST"), 0);
    CHECK_EQ_INT(rd_http_parse_date("Sun, 06 Foo 1994 08:49:37 GMT"), 0);
}

static void estimates_offset_from_date_headers_and_persists_it(void)
{
    rd_clock_t c = {0};
    CHECK_EQ_INT(rd_clock_to_server(&c, 1234), 1234);
    /* Server is 10 minutes behind the device. */
    CHECK(rd_clock_record(&c, 1000000, 1000000 + TEN_MINUTES)); /* first value: persist */
    CHECK_EQ_INT(c.offset_ms, -TEN_MINUTES + 500);
    CHECK(c.known);
    /* Sub-second jitter isn't worth an NVS write; a real change is. */
    CHECK(!rd_clock_record(&c, 1000000, 1000000 + TEN_MINUTES + 400));
    CHECK(rd_clock_record(&c, 1000000, 1000000 + TEN_MINUTES + 5000));
}

static void setting_an_unset_device_clock_keeps_later_stamps_on_server_time(void)
{
    /* A board with no RTC time boots at 1970; the first server answer sets its clock. */
    rd_clock_t c = {0};
    const int64_t server_now = 1797529000000LL; /* Dec 2026, a whole second like Date */
    const int64_t boot_ms = 42000;               /* the unset clock: 42 s after 1970 */
    rd_clock_step_t s = rd_clock_observe(&c, server_now, boot_ms, false, true);
    CHECK(s.set_device);
    CHECK_EQ_INT(s.device_s, server_now / 1000);
    CHECK(s.save);
    /* A page turn a minute later, read off the clock that was just set, is stamped a
     * minute after server_now, not 56 years later. */
    const int64_t turn_ms = s.device_s * 1000 + 60000;
    const int64_t stamp = rd_clock_to_server(&c, turn_ms);
    CHECK(stamp >= server_now + 60000 - 1000 && stamp <= server_now + 60000 + 1000);
    /* So another device's position saved an hour later is still taken. */
    int64_t pushed_at = rd_merge_pushed_remote_updated_at(stamp, 0);
    rd_progress_t ours = LOCAL(.progress = 0.3, .local_at = stamp, .remote_at = pushed_at);
    abs_progress_t theirs = REMOTE(.progress = 0.6, .location = "epubcfi(/6/10!/4)",
                                   .at = server_now + 60 * 60000);
    CHECK_EQ_INT(rd_merge_decide(&ours, &theirs, NULL, server_now + 60 * 60000),
                 RD_MERGE_TAKE_REMOTE);
}

static void a_set_device_clock_is_left_alone(void)
{
    rd_clock_t c = {0};
    const int64_t server_now = 1797529000000LL, device_now = server_now + TEN_MINUTES;
    rd_clock_step_t s = rd_clock_observe(&c, server_now, device_now, true, true);
    CHECK(!s.set_device);
    CHECK(s.save);
    CHECK_EQ_INT(c.offset_ms, -TEN_MINUTES + 500);
    /* Nor is an unset one set from a server whose own clock looks wrong. */
    rd_clock_t d = {0};
    s = rd_clock_observe(&d, 1000000, 42000, false, false);
    CHECK(!s.set_device);
    CHECK_EQ_INT(d.offset_ms, 1000000 + 500 - 42000);
}

static void phone_running_fast_no_longer_ignores_another_devices_newer_position(void)
{
    rd_clock_t c = {0};
    int64_t server_now = 50000000, phone_now = server_now + TEN_MINUTES;
    rd_clock_record(&c, server_now, phone_now);
    /* We push at server_now; another device saves 2 minutes later (server time). */
    int64_t pushed_at = rd_merge_pushed_remote_updated_at(rd_clock_to_server(&c, phone_now), 0);
    rd_progress_t ours = LOCAL(.progress = 0.3, .local_at = rd_clock_to_server(&c, phone_now), .remote_at = pushed_at);
    abs_progress_t theirs = REMOTE(.progress = 0.6, .location = "epubcfi(/6/10!/4)", .at = server_now + 2 * 60000);
    CHECK_EQ_INT(rd_merge_decide(&ours, &theirs, NULL, server_now), RD_MERGE_TAKE_REMOTE);
    /* With the phone's own clock the stale position was kept. */
    ours.local_updated_at = phone_now;
    ours.remote_updated_at = phone_now;
    CHECK_EQ_INT(rd_merge_decide(&ours, &theirs, NULL, server_now), RD_MERGE_KEEP_LOCAL);
}

static void phone_running_slow_keeps_its_newer_unpushed_page_turn(void)
{
    rd_clock_t c = {0};
    int64_t server_now = 50000000, phone_now = server_now - TEN_MINUTES;
    rd_clock_record(&c, server_now, phone_now);
    abs_progress_t theirs = REMOTE(.progress = 0.2, .location = "epubcfi(/6/4!/4)", .at = server_now - 60000);
    rd_progress_t ours = LOCAL(.progress = 0.5, .location = "epubcfi(/6/8!/4)",
                               .local_at = rd_clock_to_server(&c, phone_now), .remote_at = 0, .dirty = true);
    CHECK_EQ_INT(rd_merge_decide(&ours, &theirs, NULL, server_now), RD_MERGE_KEEP_LOCAL);
    ours.local_updated_at = phone_now;
    CHECK_EQ_INT(rd_merge_decide(&ours, &theirs, NULL, server_now), RD_MERGE_TAKE_REMOTE);
}

static void server_echo_of_our_push_is_still_recognized(void)
{
    int64_t pushed_at = rd_merge_pushed_remote_updated_at(10000, 0);
    rd_progress_t ours = LOCAL(.progress = 0.5, .location = "loc", .local_at = 9000, .remote_at = pushed_at);
    abs_progress_t echo = REMOTE(.progress = 0.5, .location = "loc", .at = 10050);
    CHECK_EQ_INT(rd_merge_decide(&ours, &echo, NULL, 10050), RD_MERGE_ACK_ONLY);
}

/* ---- C-only parts ---- */

static void remote_relevance(void)
{
    abs_progress_t r = REMOTE();
    CHECK(rd_merge_remote_relevant(&r));
    r.has_episode = true; /* podcast episode */
    CHECK(!rd_merge_remote_relevant(&r));
    memset(&r, 0, sizeof(r)); /* audiobook-only record */
    r.progress = 0.5;
    CHECK(!rd_merge_remote_relevant(&r));
    r.is_finished = true;
    CHECK(rd_merge_remote_relevant(&r));
    memset(&r, 0, sizeof(r));
    r.has_ebook_progress = true; /* ebookProgress 0 and no location: nothing to take */
    CHECK(!rd_merge_remote_relevant(&r));
}

static void apply_take_remote_ack_and_stale_echo(void)
{
    rd_progress_t l = LOCAL(.dirty = true, .local_at = 3000);
    l.discard_pending = true;
    abs_progress_t r = REMOTE(.progress = 0.7, .at = 5000);
    r.hide_from_continue = true;
    CHECK(rd_merge_apply(&l, &r, RD_MERGE_TAKE_REMOTE));
    CHECK_EQ_STR(l.locator, "");
    CHECK_EQ_STR(l.ebook_location, "epubcfi(/6/8!/4)");
    CHECK_NEAR(l.progress, 0.7, 1e-9);
    CHECK(!l.dirty && !l.discard_pending && l.hidden && l.exists);
    CHECK_EQ_INT(l.local_updated_at, 5000); /* last read then, on the other device */
    CHECK_EQ_INT(l.remote_updated_at, 5000);
    CHECK_EQ_STR(l.item_id, "item");

    /* Finished without ebookProgress counts as 1.0; no local record takes the server's time. */
    rd_progress_t none;
    memset(&none, 0, sizeof(none));
    abs_progress_t fin = REMOTE(.finished = true, .location = NULL);
    fin.has_ebook_progress = false;
    CHECK(rd_merge_apply(&none, &fin, RD_MERGE_TAKE_REMOTE));
    CHECK_NEAR(none.progress, 1.0, 1e-9);
    CHECK_EQ_INT(none.local_updated_at, 2000);

    rd_progress_t a = LOCAL(.progress = 0.5, .location = "epubcfi(/6/8!/4)");
    abs_progress_t echo = REMOTE(.at = 4000);
    echo.hide_from_continue = true;
    CHECK(!rd_merge_apply(&a, &echo, RD_MERGE_ACK_ONLY));
    CHECK(a.hidden && !a.dirty);
    CHECK_EQ_INT(a.remote_updated_at, 4000);
    CHECK_EQ_STR(a.locator, "{}");

    rd_progress_t back = LOCAL(.dirty = true, .local_at = 4500);
    abs_progress_t late = REMOTE(.at = 5000);
    CHECK(!rd_merge_apply(&back, &late, RD_MERGE_STALE_ECHO));
    CHECK(back.dirty);
    CHECK_EQ_INT(back.local_updated_at, 5001); /* beats the server's stale copy */
    CHECK_EQ_INT(back.remote_updated_at, 5000);
    CHECK_EQ_STR(back.ebook_location, "epubcfi(/6/4!/4)");

    rd_progress_t k = LOCAL();
    rd_progress_t k0 = k;
    CHECK(!rd_merge_apply(&k, &late, RD_MERGE_KEEP_LOCAL));
    CHECK(memcmp(&k, &k0, sizeof(k)) == 0);
}

static void pushed_remote_updated_at_and_reset_rules(void)
{
    CHECK_EQ_INT(rd_merge_pushed_remote_updated_at(10000, 0), 9000);
    CHECK_EQ_INT(rd_merge_pushed_remote_updated_at(10000, 9500), 9500);

    rd_progress_t l = LOCAL(.remote_at = 2000);
    CHECK(rd_merge_was_on_server(&l));
    CHECK(rd_merge_missing_means_deleted(&l, 5000));
    CHECK(!rd_merge_missing_means_deleted(&l, 4000)); /* pushed just before the request */
    l.dirty = true;
    CHECK(!rd_merge_was_on_server(&l)); /* unpushed */
    l = LOCAL(.remote_at = 0);
    CHECK(!rd_merge_was_on_server(&l)); /* never confirmed */
    l = LOCAL(.progress = 0.0, .remote_at = 2000);
    CHECK(!rd_merge_was_on_server(&l)); /* already unread */
    l.is_finished = true;
    CHECK(rd_merge_was_on_server(&l));
}

int main(void)
{
    RUN(takes_remote_when_nothing_local);
    RUN(ignores_remote_already_seen);
    RUN(newer_remote_replaces_clean_local);
    RUN(newer_remote_replaces_even_unpushed_local);
    RUN(newer_unpushed_local_wins_over_older_remote);
    RUN(server_echo_of_our_push_keeps_precise_locator);
    RUN(finished_on_another_device_is_taken);
    RUN(our_own_late_push_of_a_page_we_left_is_a_stale_echo);
    RUN(a_different_position_than_any_we_pushed_is_still_taken);
    RUN(a_server_copy_older_than_our_push_is_not_its_echo);
    RUN(the_echo_of_our_latest_push_is_still_acknowledged);
    RUN(pushes_are_forgotten_after_a_while);
    RUN(parses_http_dates);
    RUN(estimates_offset_from_date_headers_and_persists_it);
    RUN(setting_an_unset_device_clock_keeps_later_stamps_on_server_time);
    RUN(a_set_device_clock_is_left_alone);
    RUN(phone_running_fast_no_longer_ignores_another_devices_newer_position);
    RUN(phone_running_slow_keeps_its_newer_unpushed_page_turn);
    RUN(server_echo_of_our_push_is_still_recognized);
    RUN(remote_relevance);
    RUN(apply_take_remote_ack_and_stale_echo);
    RUN(pushed_remote_updated_at_and_reset_rules);
    CHECK_DONE();
}
