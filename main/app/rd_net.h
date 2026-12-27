/* The network task: every server call, download and conversion runs here, one job at a
 * time, so the UI never waits on the network (docs/DESIGN.md "Sync with Audiobookshelf").
 * Each job switches Wi-Fi on (rd_wifi_acquire) and lets it go when done; the radio goes
 * off RD_WIFI_IDLE_MS later. Results come back to the UI task as RD_EV_JOB events, with
 * RD_EV_PROGRESS events during downloads and conversions. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "abs_client.h"
#include "rd_sync.h"
#include "rd_wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RD_JOB_SIGN_IN,     /* /status + /login; stores tokens, strips the password from config.json */
    RD_JOB_SYNC_ALL,    /* push dirty books, GET /api/me, merge into every downloaded book;
                           result.started = the ebooks started elsewhere that aren't here */
    RD_JOB_DOWNLOAD,    /* download item.id to the card, write meta.json, convert */
    RD_JOB_CONVERT,     /* (re)build a downloaded book's cache */
    RD_JOB_PUSH,        /* push the open book if dirty */
    RD_JOB_PULL,        /* pull the open book; result.changed + result.remote when it moved */
    RD_JOB_SYNC_BOOK,   /* "Sync now": push, pull, push again on a stale echo */
    RD_JOB_MARK_REMOTE, /* finished (flag) / unread for a book that isn't on the card */
    RD_JOB_COVERS,      /* thumbnails of ids[] not on the card yet; result.count = made. Wi-Fi only
                           if one is missing; stops early after rd_net_covers_abandon() */
    RD_JOB_COVER,       /* one book's big cover (id): the book screen's image, the Asleep image
                           when the book is on the card, the thumbnail if missing; count = 1 */
    RD_JOB_UPDATE_CHECK, /* read the image at config.json "update_url": detail = its version,
                            changed = it isn't the running build, notes = what's new (rd_ota.h) */
    RD_JOB_UPDATE,      /* install that image (id = the version checked; refused when it doesn't
                           match the release's checksum file); ok = restart to run it */
    RD_JOB_WIFI_SCAN,   /* look for networks: result.aps (count of them); no account needed */
    RD_JOB_WIFI_TEST,   /* join job.ssid / job.wifi_pw once and, when it joins, save it
                           (rd_app_save_wifi; result.count = its answer); err != ok: detail
                           says why */
    RD_JOB_SETUP_START, /* start the phone setup page (rd_setup_http.h) and hold Wi-Fi up until
                           SETUP_STOP; detail = the page's address, or why it didn't start */
    RD_JOB_SETUP_STOP,  /* stop the page and let Wi-Fi go */
    RD_JOB_SEARCH,      /* search every book library for job.text: result.items (count),
                           ebooks only (abs_search_all) */
    RD_JOB_DICT,        /* put the release's dictionary on the card when it has none
                           (rd_ota_dict_install); count = 1 when installed, 0 when the release
                           has none or the card already has one; no account needed */
    RD_JOB_COUNT
} rd_job_kind_t;

typedef struct {
    rd_job_kind_t kind;
    char id[ABS_ID_LEN];  /* item id */
    bool flag;            /* MARK_REMOTE: true = finished, false = unread */
    int wifi_ms;          /* how long to wait for Wi-Fi; 0 = 20 s */
    abs_item_t item;      /* DOWNLOAD: what the library listed (title, author, format, size) */
    char (*ids)[ABS_ID_LEN]; /* COVERS: nids item ids, malloc'd; the network task frees them
                              * (the caller does when rd_net_submit returns false) */
    int nids;
    char text[72];        /* SEARCH: what was typed */
    char ssid[33];        /* WIFI_TEST: the network, and its password (wiped after the job) */
    char wifi_pw[65];
    uint32_t seq;         /* set by rd_net_submit */
    uint32_t tag;         /* the caller's, copied to the result (which request it answers) */
} rd_job_t;

/* An EPUB with a reading position on the server that isn't on this card: the Reading tab's
 * books from elsewhere (as many as rd_sync_all keeps). */
#define RD_STARTED_SHOW RD_STARTED_MAX
typedef struct {
    abs_item_t item;
    double progress; /* 0..1 */
    int64_t read_at; /* the server's lastUpdate, ms: Reading's order */
} rd_started_item_t;

typedef struct {
    rd_job_kind_t kind;
    int err;              /* abs_err_t; ABS_ERR_NETWORK also when Wi-Fi didn't come up */
    char detail[160];     /* one line for the screen when err != ABS_OK (a convert may leave a note on success) */
    char id[ABS_ID_LEN];
    int count, total;
    uint32_t tag;         /* the job's tag */
    abs_item_t *items;    /* SEARCH (count; count == total: there may be more) */
    rd_wifi_ap_t *aps;    /* WIFI_SCAN (count) */
    rd_started_item_t *started; /* SYNC_ALL: nstarted (<= RD_STARTED_SHOW), last read first;
                                 * NULL when it couldn't be worked out (keep the last list) */
    int nstarted;
    char *notes;          /* UPDATE_CHECK: what's new in that version, shortened for the dialog;
                           * NULL when the release has no notes file */
    bool changed;         /* PULL / SYNC_BOOK: the server has another, newer position;
                           * UPDATE_CHECK: the image isn't the running build */
    rd_progress_t remote; /* ... merged record to jump to (its locator is empty) */
} rd_job_result_t;

void rd_job_result_free(rd_job_result_t *r);
const char *rd_job_name(rd_job_kind_t k);

/* Create the job queue (call before ui_start); rd_net_start() then starts the task. The UI task
 * is created first because both want big internal stacks and the UI one is the bigger worry. */
void rd_net_prepare(void);
void rd_net_start(void);
/* Queue a job; false when the queue is full. */
bool rd_net_submit(const rd_job_t *job);
/* Cancel the running download or conversion and drop queued ones (going to sleep). */
void rd_net_cancel(void);
/* Cancel this book's download or conversion, running or queued; other books' jobs go on. */
void rd_net_cancel_item(const char *item_id);
/* A download of this book is queued or running (and not cancelled). */
bool rd_net_downloading(const char *item_id);
/* A long job (download, conversion) of this kind for this book is queued or running. */
bool rd_net_has_job(const char *item_id, rd_job_kind_t kind);
/* A job is running or queued. */
bool rd_net_busy(void);
/* The same, but not counting the dictionary download (RD_JOB_DICT): it steps aside for any
 * job submitted meanwhile, so it holds nothing up. For "wait for the download" checks; the
 * ones that care what is being written to the card (sleep, a card put back) use rd_net_busy. */
bool rd_net_busy_but_dict(void);
/* Empties the queue (jobs not started yet are dropped without a result). For deep sleep. */
void rd_net_drop_queued(void);
/* A download or conversion is running (the sleep timer waits for it). */
bool rd_net_long_job(void);
/* The dictionary on the card (README "Dictionary"). Queues RD_JOB_DICT unless one is queued
 * or running; false when the queue is full. The reader also queues it by itself after a sync
 * with Wi-Fi up, while the card has no dictionary (at most twice a day after a failure). */
bool rd_net_dict_fetch(void);
typedef enum { RD_DICT_IDLE, RD_DICT_BUSY, RD_DICT_FAILED } rd_dict_fetch_t;
/* Where getting it stands: queued or running (bytes so far in *done, may be NULL), or the
 * last try failed (why in err, may be NULL), or neither. */
rd_dict_fetch_t rd_net_dict_state(int64_t *done, char *err, size_t err_len);

/* The server has no cover for this item (asked this session): don't ask again. */
bool rd_net_no_cover(const char *item_id);
/* The list moved on: queued and running RD_JOB_COVERS jobs stop before their next cover. */
void rd_net_covers_abandon(void);
/* "12:03 pushed 1 book" etc.: the last sync's outcome, for the Status screen. */
void rd_net_last_sync(char *out, size_t len);
/* A newer firmware than this one was seen by the last update check (Settings > Update the
 * reader, or the weekly look during a sync that had Wi-Fi up anyway): its version in out. */
bool rd_net_update_available(char *out, size_t len);

#ifdef __cplusplus
}
#endif
