/* Reading-position sync with Audiobookshelf: abs-reader's ProgressRepository + ProgressMerge
 * + ServerClock, in C. Pure (no ESP-IDF); host-tested with the same cases as
 * ProgressMergeTest.kt, and end to end by tools/abs_live_test against a real server.
 *
 * Every timestamp stored here is on the server's clock (rd_clock). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abs_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- server clock -------------------------------------------------------------------- */

/* offset = server time - device time (ms). 0 until the server has answered once. */
typedef struct {
    int64_t offset_ms;
    bool known;
} rd_clock_t;

/* A response whose Date header said server_ms arrived around local_ms. Date has one-second
 * resolution, so the estimate adds 500 ms. Returns true when the offset moved by > 1 s
 * (the caller then persists it). */
bool rd_clock_record(rd_clock_t *c, int64_t server_ms, int64_t local_ms);
int64_t rd_clock_to_server(const rd_clock_t *c, int64_t local_ms);

/* What one Date header asks of the app. */
typedef struct {
    bool save;       /* the offset moved: persist it */
    bool set_device; /* the device clock was never set: set it to device_s */
    int64_t device_s;
} rd_clock_step_t;

/* rd_clock_record for a Date header, plus the step for a device clock that was never set
 * (local_plausible false) when the server's time looks right (server_plausible). The
 * offset is then measured again against the clock as set, so stamps taken after
 * settimeofday stay on the server's time instead of decades ahead. */
rd_clock_step_t rd_clock_observe(rd_clock_t *c, int64_t server_ms, int64_t local_ms,
                                 bool local_plausible, bool server_plausible);

/* ---- one book's local record (books/<itemId>/progress.json) -------------------------- */

#define RD_LOCATOR_LEN 48

typedef struct {
    char item_id[ABS_ID_LEN];
    char locator[RD_LOCATOR_LEN];   /* this device's exact position: "spine:block:offset" */
    char ebook_location[ABS_CFI_LEN]; /* CFI sent to / taken from ABS; "" = none */
    double progress;                /* 0..1 */
    bool is_finished;
    bool hidden;                    /* hideFromContinueListening */
    int64_t local_updated_at;       /* server clock */
    int64_t remote_updated_at;      /* server's lastUpdate we last saw/confirmed */
    bool dirty;                     /* local change not pushed yet */
    bool discard_pending;           /* "mark unread": delete the server record on next push */
    bool exists;                    /* false: no file yet */
    /* The position the server's record last held as far as we know (our last push, or the
     * record we last merged). A newer lastUpdate on this same position is no newer reading. */
    bool has_base;
    bool base_finished;
    double base_progress;
    char base_location[ABS_CFI_LEN];
} rd_progress_t;

void rd_progress_set_base(rd_progress_t *p, const char *location, double progress, bool finished);

/* JSON round trip (pure). Returns 0 / -1. */
int rd_progress_from_json(const char *json, rd_progress_t *out);
char *rd_progress_to_json(const rd_progress_t *p); /* malloc'd */

/* File I/O on the device's filesystem (fopen; works on the host too). */
int rd_progress_load(const char *path, rd_progress_t *out); /* missing file -> exists=false, 0 */
int rd_progress_save(const char *path, const rd_progress_t *p); /* write tmp + rename */
/* When the book was last read, on any device: the time of the position the record holds
 * (server clock, Unix ms). A page turn here sets it, and so does a newer position taken from
 * the server. 0 when there is no record. */
int64_t rd_progress_last_read(const rd_progress_t *p);
/* The Downloaded tab's "Recent" order (qsort style): the larger time first; equal times (two
 * books never opened) by title, case-insensitively, so the order is stable. */
int rd_progress_cmp_recent(int64_t a_at, const char *a_title, int64_t b_at, const char *b_title);

/* ---- merge rules (ProgressMerge) ------------------------------------------------------ */

typedef enum {
    RD_MERGE_KEEP_LOCAL,
    RD_MERGE_TAKE_REMOTE,
    RD_MERGE_ACK_ONLY,    /* same position: just record the server's lastUpdate */
    RD_MERGE_STALE_ECHO,  /* the server echoes a page we already left: keep ours, push again */
} rd_merge_t;

#define RD_PUSH_MEMORY_MS (2 * 60 * 1000)
#define RD_MAX_PUSHES 8
#define RD_CLOCK_UNCERTAINTY_MS 1000

typedef struct {
    char ebook_location[ABS_CFI_LEN];
    double progress;
    bool is_finished;
    int64_t sent_at_server_ms;
} rd_pushed_t;

/* Recent pushes for one book (kept in RAM while the book is open). */
typedef struct {
    rd_pushed_t items[RD_MAX_PUSHES];
    int n;
} rd_push_log_t;

void rd_push_log_add(rd_push_log_t *log, const rd_pushed_t *p, int64_t now_server_ms);

/* local may have exists=false (treated as no local record). */
rd_merge_t rd_merge_decide(const rd_progress_t *local, const abs_progress_t *remote,
                           const rd_push_log_t *own_pushes, int64_t now_server_ms);

/* True if the remote record carries ebook data (location, ebookProgress > 0 or finished) and
 * is not a podcast episode; others are ignored. */
bool rd_merge_remote_relevant(const abs_progress_t *remote);

/* Applies a merge decision to *local (TAKE_REMOTE clears locator: the reader re-resolves it
 * from the CFI / progress). Returns true if the position changed. */
bool rd_merge_apply(rd_progress_t *local, const abs_progress_t *remote, rd_merge_t d);

/* remoteUpdatedAt to store after a successful push sent at sent_at_server_ms. */
int64_t rd_merge_pushed_remote_updated_at(int64_t sent_at_server_ms, int64_t previous);

/* True if local holds a position the server has confirmed it had (ProgressMerge.wasOnServer). */
bool rd_merge_was_on_server(const rd_progress_t *local);
/* Whether local's absence from a full progress list requested at requested_at_server_ms means
 * the server deleted it (marked unread elsewhere). Recent pushes may not be listed yet. */
bool rd_merge_missing_means_deleted(const rd_progress_t *local, int64_t requested_at_server_ms);

/* ---- sync engine (uses abs_client + the progress files) ------------------------------- */

/* An ebook the server has a reading position for, but which isn't on this card. */
#define RD_STARTED_MAX 10
typedef struct {
    char item_id[ABS_ID_LEN];
    double progress;     /* 0..1 */
    int64_t last_update; /* server ms */
} rd_started_t;

typedef struct {
    abs_client_t *client;
    rd_clock_t *clock;
    abs_now_fn now_ms;        /* device ms */
    const char *books_dir;    /* "/sdcard/abs-reader/books" */
    /* Optional: held around each read or write of a progress.json, never around a request. */
    void (*lock)(void);
    void (*unlock)(void);
    /* Optional: the book open in the reader. rd_sync_all merges into this RAM copy (and its
     * push log) instead of a second copy loaded from the file, and sets open_changed when the
     * reader has to jump. NULL when no book is open. */
    rd_progress_t *open_book;
    rd_push_log_t *open_log;
    bool open_changed;
    /* Filled by rd_sync_all from the list it pulls anyway: ebooks started on another device
     * (not finished, not hidden from "Continue") without a book.epub here, last read first. */
    rd_started_t started[RD_STARTED_MAX];
    int nstarted;
} rd_sync_t;

/* books_dir/<item_id>/progress.json into out (len bytes). Returns 0, -1 if it doesn't fit. */
int rd_sync_progress_path(const rd_sync_t *s, const char *item_id, char *out, size_t len);
/* Loads a book's record; a missing file gives exists=false with item_id set. 0 / -1. */
int rd_sync_load(const rd_sync_t *s, const char *item_id, rd_progress_t *p);
/* Saves a book's record to its progress.json (the reader calls this at most every 10 s and
 * on close/sleep). 0 / -1. */
int rd_sync_save(const rd_sync_t *s, const rd_progress_t *p);

/* Record a page turn locally (marks dirty, stamps server time, unhides, cancels a pending
 * mark-unread). p->item_id must be set (rd_sync_load). Doesn't touch the network or SD. */
void rd_sync_local_change(rd_sync_t *s, rd_progress_t *p, const char *locator, const char *cfi,
                          double progress, bool finished);
/* "Mark as unread": forget the position here and delete the server record with the next
 * push, so the book is unread on every device. Works offline. Doesn't touch SD. */
void rd_sync_mark_unread(rd_sync_t *s, rd_progress_t *p);

/* Push one book if dirty (PATCH, or DELETE for discard_pending). Saves the file. */
abs_err_t rd_sync_push(rd_sync_t *s, rd_progress_t *p, rd_push_log_t *log);
/* Pull one book's server record and merge. *changed = position moved (reader must jump). */
abs_err_t rd_sync_pull(rd_sync_t *s, rd_progress_t *p, const rd_push_log_t *log, bool *changed);
/* Push every dirty downloaded book, then pull GET /api/me and merge into every downloaded
 * book (and reset books the server deleted, as ProgressRepository.resetMissing). */
abs_err_t rd_sync_all(rd_sync_t *s);

#ifdef __cplusplus
}
#endif
