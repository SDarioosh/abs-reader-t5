/* The app's shared state and its event queue.
 *
 * Two tasks own everything: the UI task (ui/ui_main.c: screens, drawing, the reader, the
 * local progress file) and the network task (app/rd_net.c: Wi-Fi, the ABS client, downloads,
 * conversion, sync). They talk through the event queue here (touch, buttons, timers and the
 * network task's results all arrive as rd_ev_t) and share three small pieces of state, each
 * behind its own lock: the server clock, the open book's progress record and the front light.
 * The UI never waits on the network: a page turn changes the progress record in RAM and
 * returns; the network task pushes a copy of it later. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abs_client.h"
#include "rd_config.h"
#include "rd_layout.h"
#include "rd_settings.h"
#include "rd_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RD_EV_GESTURE,  /* gesture (gesture_kind_t), x, y */
    RD_EV_BUTTON,   /* arg: (t5_button_t << 1) | long */
    RD_EV_JOB,      /* arg: rd_job_kind_t, data: rd_job_result_t* (free with rd_job_result_free) */
    RD_EV_PROGRESS, /* arg: rd_job_kind_t, arg2: phase (1 download, 2 convert), x = done, y = total
                       (download in KB, conversion in spine items) */
    RD_EV_TICK,     /* once a second */
    RD_EV_REDRAW,   /* arg: 1 = clean refresh */
    RD_EV_SCREEN,   /* console: data: malloc'd screen name */
    RD_EV_SLEEP,    /* console: go to sleep now */
} rd_ev_type_t;

typedef struct {
    uint8_t type;
    uint8_t gesture;
    int32_t x, y;
    int32_t arg, arg2;
    void *data;
} rd_ev_t;

/* Create the queue and the shared state. Call once before any task starts. */
void rd_app_init(void);
bool rd_app_post(const rd_ev_t *ev);
bool rd_app_wait(rd_ev_t *ev, int timeout_ms);

/* ---- config and account (UI task writes; the network task reads between jobs) ---------- */

typedef enum {
    RD_CFG_OK,
    RD_CFG_MISSING, /* no /sdcard/abs-reader/config.json */
    RD_CFG_INVALID, /* rd_config_parse failed: cfg_err says why */
} rd_cfg_state_t;

typedef struct {
    rd_config_t cfg;
    rd_cfg_state_t cfg_state;
    char cfg_err[160];
    char server[ABS_URL_LEN]; /* cfg.server normalized (abs_normalize_url) */
    bool signed_in;           /* the key in NVS was accepted by this server */
    char user_id[ABS_ID_LEN];
    char username[64];        /* as the server named the key's user at sign-in */
    rd_layout_settings_t layout;
    rd_prefs_t prefs;
} rd_app_state_t;

rd_app_state_t *rd_app(void);
/* (Re)read config.json (SD must be mounted), apply TZ and the Wi-Fi networks, and work out
 * whether the stored tokens still belong to it. Returns the config state. */
rd_cfg_state_t rd_app_load_config(void);
/* True when an API key is stored (set over the console with "apikey"). */
bool rd_app_has_key(void);
/* The Wi-Fi networks the reader tries, in order: those added on the reader (NVS), then
 * config.json's, a name once. Returns how many (at most max). */
int rd_app_wifi_networks(rd_wifi_net_t *out, int max);
/* Hand that list to the radio (after config.json was read, or a network added or forgotten). */
void rd_app_apply_wifi(void);
/* config.json's networks less those forgotten on the reader (at most RD_CFG_MAX_WIFI). */
int rd_app_config_wifi(rd_wifi_net_t *out);
/* Settings > Wi-Fi, from either task: keep net at the front of the reader's list (and count
 * config.json's entries of that name again), or forget every network of that name, the
 * reader's and config.json's (the file isn't changed; rd_wifilist_hide). Both write NVS and
 * hand the radio the new list. */
enum { RD_WIFI_SAVE_FAILED = -1, RD_WIFI_SAVED = 0, RD_WIFI_SAVED_REPLACED = 1 /* oldest dropped */ };
int rd_app_save_wifi(const rd_wifi_net_t *net);
bool rd_app_forget_wifi(const char *ssid); /* false: not written to flash */
/* After the server accepted the key (network task): remember the account. */
void rd_app_set_signed_in(const char *user_id, const char *username);
/* The server turned the key down: forget the account (the key stays in NVS). */
void rd_app_sign_out(void);

/* ---- device time and the server clock -------------------------------------------------- */

int64_t rd_app_now_ms(void);           /* device Unix ms (gettimeofday) */
void rd_app_clock_get(rd_clock_t *out); /* a copy, for the UI task */
rd_clock_t *rd_app_clock_ptr(void);     /* the network task's (sole writer) */
/* Called by the ABS client with each Date header (network task). Persists when moved. */
void rd_app_clock_record(int64_t server_ms, int64_t local_ms);

/* ---- the open book (shared progress record) --------------------------------------------- */

/* The reader opened item_id: load books/<id>/progress.json into the shared record. */
void rd_app_book_open(const char *item_id, rd_progress_t *loaded);
/* Save if needed and forget it. */
void rd_app_book_close(void);
/* Copy of the record and its generation (counts local changes). false: no book open or
 * another book. */
bool rd_app_book_snapshot(const char *item_id, rd_progress_t *out, uint32_t *gen);
/* A page turn (UI task): rd_sync_local_change on the shared record. */
void rd_app_book_local_change(const char *locator, const char *cfi, double progress, bool finished);
/* Replace the record (Jump to the remote position, Mark as unread). */
void rd_app_book_replace(const rd_progress_t *p, bool dirty_save);
/* After the network task pushed or merged a copy taken at gen: keep it if nothing changed
 * locally since, else keep the local position and take only what the server confirmed. */
void rd_app_book_merge_back(const rd_progress_t *copy, uint32_t gen);
/* Write progress.json when due (every 10 s at most) or now (force). Never blocks on the
 * network task: when it is writing the same file, the save waits for the next call. */
void rd_app_book_save(bool force);
bool rd_app_book_dirty(void);
/* The network task holds this while rd_sync_* write progress.json files. */
void rd_app_files_lock(void);
void rd_app_files_unlock(void);

/* books/<id>/... paths */
void rd_app_book_path(const char *item_id, const char *leaf, char *out, size_t len);

/* ---- cover art (docs/DESIGN.md "Cover art"; files in rd_cover.h's .rdc format) ---------- */

typedef enum {
    RD_COVER_THUMB,  /* covers/<id>-t.rdc: the library row's thumbnail */
    RD_COVER_DETAIL, /* covers/<id>-d.rdc: the book screen's cover */
    RD_COVER_SLEEP,  /* books/<id>/sleep.rdc: the Asleep screen (downloaded books only) */
} rd_cover_kind_t;

/* The boxes the renditions are fitted into (aspect kept), and the widths asked of ABS. */
#define RD_THUMB_W 48
#define RD_THUMB_H 72
#define RD_DETAIL_COVER_W 200
#define RD_DETAIL_COVER_H 300
#define RD_SLEEP_COVER_W 540 /* the whole portrait screen */
#define RD_SLEEP_COVER_H 960
#define RD_THUMB_REQ_W 96    /* GET /api/items/:id/cover?width=96&format=jpeg */
#define RD_COVER_REQ_W 540   /* detail + sleep images from one download */

void rd_app_cover_path(const char *item_id, rd_cover_kind_t kind, char *out, size_t len);

/* ---- input activity and the front light (Athena's rules) -------------------------------- */

#define RD_LIGHT_IDLE_MS 180000
/* A touch or a button: the light comes back on for a minute, the sleep timer restarts. */
void rd_app_activity(void);
int64_t rd_app_idle_ms(void);
int rd_app_light(void);
void rd_app_set_light(int percent);
void rd_app_light_toggle(void);
int rd_app_light_next(int percent);
/* Minutes the light stays on after the last touch; 0 = until switched off. */
int rd_app_light_idle_min(void);
void rd_app_set_light_idle_min(int minutes);

#ifdef __cplusplus
}
#endif
