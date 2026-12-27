#include "rd_net.h"
#include "rd_ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "rd_app.h"
#include "rd_book.h"
#include "rd_cover.h"
#include "rd_dict.h"
#include "rd_http_esp.h"
#include "rd_log.h"
#include "rd_ota_util.h"
#include "rd_sd.h"
#include "rd_setup_http.h"
#include "rd_time.h"
#include "rd_wifi.h"

static const char *TAG = "net";

#define QUEUE_LEN 8
/* TLS handshakes, cJSON trees and the EPUB converter's tokenizer all run on this stack. */
#define TASK_STACK 16384
#define DEFAULT_WIFI_MS 20000
#define PROGRESS_EVERY_MS 600
/* Covers are a nicety: a short wait for Wi-Fi, and no retry of a known miss. */
#define COVER_WIFI_MS 8000
#define NOCOVER_N 256
/* Search: what the server is asked for (expanded items, an audiobook's every track) and kept. */
#define SEARCH_LIMIT 25
/* The weekly look for a new firmware, during a sync that has Wi-Fi up anyway (in hours, NVS
 * "upd_chk"); a failed look tries again a day later. */
#define UPDATE_EVERY_H (7 * 24)
#define UPDATE_RETRY_H 24
/* The dictionary, while the card has none: after a failed try, the next sync tries again
 * this many hours later (NVS "dict_try"). */
#define DICT_RETRY_H 12

static QueueHandle_t s_q;
static volatile bool s_running, s_long, s_cancel;
static volatile bool s_running_dict; /* the running job is RD_JOB_DICT */
static volatile bool s_dict_yield;   /* it stopped to let a queued job run: queued again */
static abs_client_t s_client;
static rd_push_log_t s_log;
static char s_log_item[ABS_ID_LEN];
static char s_last_sync[96] = "not yet";
static int64_t s_last_progress_ms;
/* Hashes of item ids whose cover the server doesn't have (or sent one we can't decode). */
static volatile uint32_t s_nocover[NOCOVER_N];
static unsigned s_nocover_next;
static volatile uint32_t s_covers_submitted, s_covers_stop;
/* Downloads and conversions queued or running, so the book screen can find its download
 * again after the reader left it, and a cancel reaches only the book it was meant for. */
typedef struct {
    bool used, cancelled;
    rd_job_kind_t kind;
    char id[ABS_ID_LEN];
} long_job_t;
static long_job_t s_longs[QUEUE_LEN + 1];
static int s_cur_long = -1; /* index in s_longs of the running one */
static portMUX_TYPE s_longs_mux = portMUX_INITIALIZER_UNLOCKED;

static abs_err_t cover_big(const char *id);

const char *rd_job_name(rd_job_kind_t k)
{
    static const char *const names[RD_JOB_COUNT] = {
        "sign-in", "sync all", "download", "convert", "push", "pull",
        "sync book", "mark", "covers", "cover", "update check", "update", "wifi scan", "wifi test",
        "setup start", "setup stop", "search", "dictionary",
    };
    return (unsigned)k < RD_JOB_COUNT ? names[k] : "?";
}

static uint32_t id_hash(const char *s)
{
    uint32_t h = 2166136261u; /* FNV-1a */
    while (*s) {
        h = (h ^ (uint8_t)*s++) * 16777619u;
    }
    return h | 1; /* 0 marks an empty slot */
}

bool rd_net_no_cover(const char *item_id)
{
    const uint32_t h = id_hash(item_id);
    for (int i = 0; i < NOCOVER_N; i++) {
        if (s_nocover[i] == h) {
            return true;
        }
    }
    return false;
}

static void nocover_add(const char *item_id)
{
    if (!rd_net_no_cover(item_id)) {
        s_nocover[s_nocover_next++ % NOCOVER_N] = id_hash(item_id);
    }
}

void rd_net_covers_abandon(void)
{
    s_covers_stop = s_covers_submitted;
}

void rd_job_result_free(rd_job_result_t *r)
{
    if (r) {
        free(r->items);
        free(r->aps);
        free(r->started);
        free(r->notes);
        free(r);
    }
}

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ---- the ABS client ---- */

static void on_tokens(const abs_tokens_t *t, void *arg)
{
    (void)arg;
    rd_settings_save_tokens(t);
}

static void on_date(int64_t server_ms, int64_t local_ms, void *arg)
{
    (void)arg;
    rd_app_clock_record(server_ms, local_ms);
}

/* A fresh client for each job: the server, the extra headers and the tokens as they are
 * now (a refresh in the last job stored new ones). */
static void client_prepare(void)
{
    rd_app_state_t *a = rd_app();
    abs_client_init(&s_client, a->server, rd_http_esp_ops());
    rd_settings_load_tokens(&s_client.tokens);
    s_client.nextra = 0;
    for (int i = 0; i < a->cfg.nheaders && i < ABS_MAX_EXTRA_HEADERS; i++) {
        s_client.extra_headers[s_client.nextra].name = a->cfg.header_name[i];
        s_client.extra_headers[s_client.nextra].value = a->cfg.header_value[i];
        s_client.nextra++;
    }
    s_client.on_tokens = on_tokens;
    s_client.on_date = on_date;
    s_client.now_ms = rd_app_now_ms;
    s_client.cb_arg = NULL;
}

static rd_sync_t sync_ctx(void)
{
    const rd_sync_t s = {
        .client = &s_client,
        .clock = rd_app_clock_ptr(),
        .now_ms = rd_app_now_ms,
        .books_dir = RD_SD_BOOKS_DIR,
        .lock = rd_app_files_lock,
        .unlock = rd_app_files_unlock,
    };
    return s;
}

static void fail(rd_job_result_t *r, int err, const char *fallback)
{
    r->err = err;
    const char *d = s_client.last_error[0] ? s_client.last_error : fallback;
    snprintf(r->detail, sizeof(r->detail), "%s", d ? d : "");
}

static void post_progress(rd_job_kind_t kind, int phase, int done, int total, bool force)
{
    const int64_t now = mono_ms();
    if (!force && now - s_last_progress_ms < PROGRESS_EVERY_MS) {
        return;
    }
    s_last_progress_ms = now;
    const rd_ev_t ev = {.type = RD_EV_PROGRESS, .arg = kind, .arg2 = phase, .x = done, .y = total};
    rd_app_post(&ev);
}

static bool dl_progress(int64_t done, int64_t total, void *arg)
{
    (void)arg;
    post_progress(RD_JOB_DOWNLOAD, 1, (int)(done / 1024), total > 0 ? (int)(total / 1024) : -1, false);
    return !s_cancel;
}

static bool conv_progress(int done, int total, void *arg)
{
    const rd_job_kind_t kind = (rd_job_kind_t)(intptr_t)arg;
    post_progress(kind, 2, done, total, done == total);
    return !s_cancel;
}

static void set_last_sync(const char *what)
{
    char hm[16] = "";
    const time_t t = time(NULL);
    struct tm tm;
    if (localtime_r(&t, &tm) && tm.tm_year > 120) {
        strftime(hm, sizeof(hm), "%H:%M ", &tm);
    }
    snprintf(s_last_sync, sizeof(s_last_sync), "%s%s", hm, what);
}

void rd_net_last_sync(char *out, size_t len)
{
    snprintf(out, len, "%s", s_last_sync);
}

/* ---- jobs ---- */

static void job_sign_in(rd_job_result_t *r)
{
    rd_app_state_t *a = rd_app();
    char ver[32] = "";
    abs_err_t e = abs_status(&s_client, ver, sizeof(ver));
    if (e != ABS_OK) {
        fail(r, e, "the server didn't answer as Audiobookshelf");
        return;
    }
    /* The key was put in NVS over the console (client_prepare loaded it); the server checks it
     * and names the user. */
    char key[ABS_TOKEN_LEN];
    snprintf(key, sizeof(key), "%s", s_client.tokens.access);
    if (!key[0]) {
        r->err = ABS_ERR_BAD_LOGIN;
        snprintf(r->detail, sizeof(r->detail),
                 "This reader has no sign-in key. Set one over the USB console (see the README).");
        return;
    }
    char user_id[ABS_ID_LEN] = "", username[64] = "";
    e = abs_sign_in_key(&s_client, key, user_id, sizeof(user_id), username, sizeof(username));
    memset(key, 0, sizeof(key));
    if (e != ABS_OK) {
        fail(r, e, NULL);
        return;
    }
    rd_app_set_signed_in(user_id, username);
    ESP_LOGI(TAG, "signed in to ABS %s", ver);
    (void)a;
    r->err = ABS_OK;
}

/* ---- Wi-Fi setup (Settings > Wi-Fi) ---- */

static void job_wifi_scan(rd_job_result_t *r)
{
    r->aps = calloc(RD_WIFI_SCAN_MAX, sizeof(rd_wifi_ap_t));
    if (!r->aps) {
        r->err = ABS_ERR_NOMEM;
        return;
    }
    const int n = rd_wifi_scan(r->aps, RD_WIFI_SCAN_MAX);
    if (n < 0) {
        r->err = ABS_ERR_NETWORK;
        snprintf(r->detail, sizeof(r->detail), "%s", rd_wifi_last_error());
        return;
    }
    r->count = n;
    r->err = ABS_OK;
}

static void job_wifi_test(const rd_job_t *j, rd_job_result_t *r)
{
    rd_wifi_net_t net;
    memset(&net, 0, sizeof(net));
    snprintf(net.ssid, sizeof(net.ssid), "%s", j->ssid);
    snprintf(net.password, sizeof(net.password), "%s", j->wifi_pw);
    if (rd_wifi_try(&net, 15000)) {
        r->err = ABS_OK;
        /* Saved here, before the result goes to the UI task: the next queued job (often the
         * dictionary download that stepped aside for this test) runs right after this one and
         * would otherwise leave the network the owner is adding, as one that isn't saved.
         * result.count: RD_WIFI_SAVED, _REPLACED or _SAVE_FAILED. */
        r->count = rd_app_save_wifi(&net);
    } else {
        r->err = ABS_ERR_NETWORK;
        snprintf(r->detail, sizeof(r->detail), "%s", rd_wifi_last_error());
    }
    memset(&net, 0, sizeof(net));
}

/* ---- phone setup (ui_phone_setup.c) ---- */

static bool s_setup_held; /* the page holds Wi-Fi up between SETUP_START and SETUP_STOP */

static void setup_stop(void)
{
    rd_setup_http_stop();
    if (s_setup_held) {
        s_setup_held = false;
        rd_wifi_release();
    }
}

static void job_setup_start(const rd_job_t *j, rd_job_result_t *r)
{
    /* run() brought Wi-Fi up for this job; one more hold keeps it up for the page. */
    if (!s_setup_held) {
        if (!rd_wifi_acquire(DEFAULT_WIFI_MS)) {
            r->err = ABS_ERR_NETWORK;
            snprintf(r->detail, sizeof(r->detail), "Wi-Fi: %s", rd_wifi_last_error());
            return;
        }
        s_setup_held = true;
    }
    /* job.flag: config.json names the server, so the page asks only for the key */
    if (rd_setup_http_start(rd_app()->server, j->flag, r->detail, sizeof(r->detail)) != 0) {
        setup_stop();
        r->err = ABS_ERR_NETWORK;
        return;
    }
    rd_setup_http_url(r->detail, sizeof(r->detail));
    r->err = ABS_OK;
}

static void job_search(const rd_job_t *j, rd_job_result_t *r)
{
    r->items = calloc(SEARCH_LIMIT, sizeof(abs_item_t));
    if (!r->items) {
        r->err = ABS_ERR_NOMEM;
        return;
    }
    const int n = abs_search_all(&s_client, j->text, SEARCH_LIMIT, r->items, SEARCH_LIMIT);
    if (n < 0) {
        fail(r, n, NULL);
        return;
    }
    r->count = n;
    r->total = SEARCH_LIMIT; /* count == total: there may be more than were asked for */
    r->err = ABS_OK;
}

static void write_meta(const abs_item_t *it, const char *dir)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return;
    }
    cJSON_AddStringToObject(o, "id", it->id);
    cJSON_AddStringToObject(o, "title", it->title);
    cJSON_AddStringToObject(o, "author", it->author);
    cJSON_AddStringToObject(o, "format", it->ebook_format);
    cJSON_AddNumberToObject(o, "size", (double)it->ebook_size);
    cJSON_AddNumberToObject(o, "addedAt", (double)it->added_at);
    cJSON_AddStringToObject(o, "libraryId", rd_app()->cfg.library); /* informational */
    cJSON_AddNumberToObject(o, "downloadedAt", (double)rd_app_now_ms());
    char *txt = cJSON_Print(o);
    cJSON_Delete(o);
    if (txt) {
        char path[200];
        snprintf(path, sizeof(path), "%s/meta.json", dir);
        rd_fs_write_all(path, txt, strlen(txt));
        cJSON_free(txt);
    }
}

static void convert(rd_job_kind_t kind, const char *item_id, rd_job_result_t *r)
{
    char epub[200], cache[200];
    rd_app_book_path(item_id, "book.epub", epub, sizeof(epub));
    rd_app_book_path(item_id, "cache", cache, sizeof(cache));
    if (!rd_fs_exists(epub)) {
        r->err = ABS_ERR_NOT_FOUND;
        snprintf(r->detail, sizeof(r->detail), "book.epub is missing on the card: download it again");
        return;
    }
    if (kind == RD_JOB_CONVERT && rd_book_cache_ok(cache)) {
        r->err = ABS_OK; /* an earlier job did it: again would clear the cache under the open book */
        return;
    }
    post_progress(kind, 2, 0, 1, true);
    char err[120] = "";
    const int64_t t0 = mono_ms();
    if (rd_book_convert(epub, cache, conv_progress, (void *)(intptr_t)kind, err, sizeof(err)) != 0) {
        r->err = s_cancel ? ABS_ERR_CANCELLED : ABS_ERR_STORAGE;
        snprintf(r->detail, sizeof(r->detail), "%s", s_cancel ? "cancelled" : err[0] ? err : "conversion failed");
        return;
    }
    ESP_LOGI(TAG, "converted in %lld ms%s%s", (long long)(mono_ms() - t0), err[0] ? ": " : "", err);
    r->err = ABS_OK;
    snprintf(r->detail, sizeof(r->detail), "%s", err); /* a chapter left empty, if any */
}

/* The link dropped under a job (the router restarted, the reader was carried out of range
 * for a moment): wait for it to come back, by itself or by joining a saved network again,
 * before the job tries once more. The job's own hold stays; this one is nested. */
static bool link_back(void)
{
    if (rd_wifi_state() == RD_WIFI_UP) {
        return true;
    }
    rd_http_esp_close(); /* it was on the link that went */
    if (!rd_wifi_acquire(DEFAULT_WIFI_MS)) {
        ESP_LOGW(TAG, "Wi-Fi didn't come back: %s", rd_wifi_last_error());
        return false;
    }
    rd_wifi_release();
    return true;
}

static void job_download(const rd_job_t *j, rd_job_result_t *r, bool *held)
{
    char dir[200], epub[200];
    rd_app_book_path(j->id, "", dir, sizeof(dir));
    rd_app_book_path(j->id, "book.epub", epub, sizeof(epub));
    uint64_t free_b = 0;
    const uint64_t size = j->item.ebook_size > 0 ? (uint64_t)j->item.ebook_size : 0;
#if CONFIG_RD_TARGET_QEMU
    /* The emulator's card is an 8 MB flash partition: an 8 MB floor would refuse every book. */
    const uint64_t floor_b = 2ULL * 1024 * 1024;
#else
    const uint64_t floor_b = 8ULL * 1024 * 1024;
#endif
    const uint64_t cache = size > floor_b ? size : floor_b;
    if (rd_sd_space(&free_b, NULL) == ESP_OK && size > 0 && free_b < size + cache) {
        /* The EPUB plus its cache. The cache is the book's text unpacked: up to about three
         * times a small, text-only EPUB (the 8 MB floor), much less than a big one, which is
         * mostly pictures. If the card still fills up, the conversion says "SD card full". */
        r->err = ABS_ERR_STORAGE;
        snprintf(r->detail, sizeof(r->detail), "Not enough space on the SD card (%llu MB free)",
                 (unsigned long long)(free_b / (1024 * 1024)));
        return;
    }
    if (rd_fs_mkdirs(dir) != 0) {
        r->err = ABS_ERR_STORAGE;
        snprintf(r->detail, sizeof(r->detail), "Can't create the book's folder on the SD card");
        return;
    }
    post_progress(RD_JOB_DOWNLOAD, 1, 0, j->item.ebook_size > 0 ? (int)(j->item.ebook_size / 1024) : -1, true);
    char part[210];
    snprintf(part, sizeof(part), "%s.part", epub);
    abs_err_t e;
    bool resumed = false;
    for (int attempt = 0;; attempt++) {
        resumed |= rd_fs_exists(part);
        e = abs_download_ebook(&s_client, j->id, epub, dl_progress, NULL);
        if (e == ABS_OK && resumed && j->item.ebook_size > 0) {
            /* a continued file must come out the size the server gave: if the book changed on
             * the server between the attempts, the pieces don't fit; fetch it whole once */
            struct stat st;
            if (stat(epub, &st) == 0 && (int64_t)st.st_size != j->item.ebook_size) {
                ESP_LOGW(TAG, "continued download is %lld bytes, the server said %lld: again from the start",
                         (long long)st.st_size, (long long)j->item.ebook_size);
                unlink(epub);
                resumed = false;
                e = abs_download_ebook(&s_client, j->id, epub, dl_progress, NULL);
            }
        }
        /* a dropped connection: try twice more within this job, continuing what arrived */
        if (e != ABS_ERR_NETWORK || s_cancel || attempt >= 2 || !rd_fs_exists(part)) {
            break;
        }
        ESP_LOGW(TAG, "download dropped: trying again in 3 s (%s)", s_client.last_error);
        for (int t = 0; t < 30 && !s_cancel; t++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (s_cancel) {
            unlink(part);
            e = ABS_ERR_CANCELLED;
            break;
        }
        if (!link_back()) {
            break; /* the .part stays: a later download goes on from it */
        }
    }
    if (e != ABS_OK) {
        fail(r, s_cancel ? ABS_ERR_CANCELLED : e, NULL);
        if (!rd_fs_exists(epub) && !rd_fs_exists(part)) {
            rd_fs_rmtree(dir); /* nothing kept: the book isn't "on the card" */
        }
        return;
    }
    write_meta(&j->item, dir);
    /* The place reached on another device comes with the book, so it opens there without
     * asking. Not vital: without it, the first open asks the server as always. */
    rd_progress_t *p = calloc(1, sizeof(*p));
    if (p) {
        rd_sync_t s = sync_ctx();
        static const rd_push_log_t none; /* 4 KB: not on this stack, under a TLS handshake */
        if (rd_sync_load(&s, j->id, p) == 0) {
            rd_sync_pull(&s, p, &none, NULL);
        }
        free(p);
    }
    /* The covers (book screen, Asleep screen, thumbnail) while Wi-Fi is up: a failure only
     * means the placeholder, and the next open or sync tries again. */
    cover_big(j->id);
    /* The conversion needs no network and can run for minutes, so let the Wi-Fi hold go
     * first: the radio idles and goes off RD_WIFI_IDLE_MS later, and the conversion runs
     * under the normal clock and light-sleep rules, like a convert job. run() sees *held
     * false and doesn't release it again. */
    if (*held) {
        rd_http_esp_close();
        rd_wifi_release();
        *held = false;
    }
    convert(RD_JOB_DOWNLOAD, j->id, r);
}

/* ---- covers (docs/DESIGN.md "Cover art") ---- */

/* GET the cover as a JPEG width px wide into covers/<id>.jpg, render the targets from it,
 * delete the JPEG. Wi-Fi held, client prepared. ABS_ERR_NOT_FOUND: no cover on the server;
 * ABS_ERR_PARSE: a JPEG we can't decode (progressive): both remembered for the session. */
static abs_err_t cover_fetch(const char *id, int width, const rd_cover_target_t *t, int n)
{
    char jpg[200];
    snprintf(jpg, sizeof(jpg), "%s/%s.jpg", RD_SD_COVERS_DIR, id);
    rd_fs_mkdirs(RD_SD_COVERS_DIR);
    const int64_t t0 = mono_ms();
    abs_err_t e = abs_download_cover(&s_client, id, width, jpg);
    if (e != ABS_OK) {
        if (e == ABS_ERR_NOT_FOUND) {
            nocover_add(id);
        }
        unlink(jpg);
        return e;
    }
    const int64_t t1 = mono_ms();
    const int ce = rd_cover_make_file(jpg, t, n);
    unlink(jpg);
    if (ce != RD_COVER_OK) {
        ESP_LOGW(TAG, "cover %s: %s", id, rd_cover_err_str(ce));
        if (ce != RD_COVER_E_IO && ce != RD_JPEG_E_NOMEM) {
            nocover_add(id);
        }
        return ce == RD_COVER_E_IO ? ABS_ERR_STORAGE : ce == RD_JPEG_E_NOMEM ? ABS_ERR_NOMEM : ABS_ERR_PARSE;
    }
    ESP_LOGI(TAG, "cover %s (%d px): fetched in %lld ms, %d image(s) made in %lld ms", id, width,
             (long long)(t1 - t0), n, (long long)(mono_ms() - t1));
    return ABS_OK;
}

/* The big renditions of one book from a single 540 px download: the book screen's image, the
 * Asleep image when the book is on the card, the thumbnail when it's missing. */
static abs_err_t cover_big(const char *id)
{
    char detail[200], sleep[200], thumb[200], epub[200];
    rd_app_cover_path(id, RD_COVER_DETAIL, detail, sizeof(detail));
    rd_app_cover_path(id, RD_COVER_SLEEP, sleep, sizeof(sleep));
    rd_app_cover_path(id, RD_COVER_THUMB, thumb, sizeof(thumb));
    rd_app_book_path(id, "book.epub", epub, sizeof(epub));
    rd_cover_target_t t[3];
    int n = 0;
    t[n++] = (rd_cover_target_t){detail, RD_DETAIL_COVER_W, RD_DETAIL_COVER_H};
    if (rd_fs_exists(epub)) {
        t[n++] = (rd_cover_target_t){sleep, RD_SLEEP_COVER_W, RD_SLEEP_COVER_H};
    }
    if (!rd_fs_exists(thumb)) {
        t[n++] = (rd_cover_target_t){thumb, RD_THUMB_W, RD_THUMB_H};
    }
    return cover_fetch(id, RD_COVER_REQ_W, t, n);
}

/* A downloaded book without its Asleep image (downloaded before covers existed, or the
 * server was slow then): make it while Wi-Fi is up anyway. */
static void ensure_sleep_cover(const char *id)
{
    char path[200];
    rd_app_cover_path(id, RD_COVER_SLEEP, path, sizeof(path));
    if (!id[0] || rd_fs_exists(path) || rd_net_no_cover(id)) {
        return;
    }
    rd_app_book_path(id, "book.epub", path, sizeof(path));
    if (rd_fs_exists(path)) {
        cover_big(id);
    }
}

static bool cover_online(bool *held)
{
    if (*held) {
        return true;
    }
    if (!rd_app()->signed_in) {
        return false;
    }
    *held = rd_wifi_acquire_auto(COVER_WIFI_MS); /* covers are background work */
    if (*held) {
        client_prepare();
    }
    return *held;
}

static void job_covers(const rd_job_t *j, rd_job_result_t *r, bool *held)
{
    r->err = ABS_OK;
    for (int i = 0; i < j->nids && j->ids; i++) {
        if ((int32_t)(j->seq - s_covers_stop) <= 0) {
            r->err = ABS_ERR_CANCELLED; /* the list moved on */
            snprintf(r->detail, sizeof(r->detail), "cancelled");
            return;
        }
        const char *id = j->ids[i];
        char path[200];
        rd_app_cover_path(id, RD_COVER_THUMB, path, sizeof(path));
        if (!id[0] || rd_net_no_cover(id) || rd_fs_exists(path)) {
            continue;
        }
        if (!cover_online(held)) {
            r->err = rd_app()->signed_in ? ABS_ERR_NETWORK : ABS_ERR_UNAUTHORIZED;
            snprintf(r->detail, sizeof(r->detail), "Wi-Fi: %s", rd_wifi_last_error());
            return;
        }
        const rd_cover_target_t t = {path, RD_THUMB_W, RD_THUMB_H};
        const abs_err_t e = cover_fetch(id, RD_THUMB_REQ_W, &t, 1);
        if (e == ABS_OK) {
            r->count++;
        } else if (e != ABS_ERR_NOT_FOUND && e != ABS_ERR_PARSE && e != ABS_ERR_HTTP) {
            fail(r, e, NULL); /* network, signed out, card: the rest would fail too */
            return;
        }
    }
}

static void job_cover(const rd_job_t *j, rd_job_result_t *r)
{
    const abs_err_t e = cover_big(j->id);
    if (e == ABS_OK) {
        r->count = 1;
    }
    r->err = e;
}

static void reset_log_for(const char *item_id)
{
    if (strcmp(s_log_item, item_id) != 0) {
        memset(&s_log, 0, sizeof(s_log));
        snprintf(s_log_item, sizeof(s_log_item), "%s", item_id);
    }
}

/* Push one book: the open one from its shared record (a copy, merged back after), or a
 * closed one from its progress.json (book closed, marked finished on the detail screen). */
static abs_err_t push_book(const char *item_id)
{
    rd_progress_t copy;
    uint32_t gen;
    const bool open = rd_app_book_snapshot(item_id, &copy, &gen);
    rd_sync_t s = sync_ctx();
    reset_log_for(item_id);
    if (!open && (rd_sync_load(&s, item_id, &copy) != 0 || !copy.exists)) {
        return ABS_OK;
    }
    abs_err_t e = ABS_OK;
    if (copy.dirty || copy.discard_pending) {
        e = rd_sync_push(&s, &copy, &s_log); /* saves progress.json */
    }
    if (open && e == ABS_OK) {
        rd_app_book_merge_back(&copy, gen);
    }
    return e;
}

static void job_push(const rd_job_t *j, rd_job_result_t *r)
{
    const abs_err_t e = push_book(j->id);
    if (e != ABS_OK) {
        fail(r, e, NULL);
        set_last_sync("push failed");
        return;
    }
    /* Also runs for a closed book (pushed on close, marked finished on the detail screen). */
    set_last_sync("progress pushed");
    r->err = ABS_OK;
}

static void job_pull(const rd_job_t *j, rd_job_result_t *r)
{
    rd_progress_t copy;
    uint32_t gen;
    if (!rd_app_book_snapshot(j->id, &copy, &gen)) {
        r->err = ABS_OK;
        return;
    }
    reset_log_for(j->id);
    rd_sync_t s = sync_ctx();
    bool changed = false;
    const abs_err_t e = rd_sync_pull(&s, &copy, &s_log, &changed);
    if (e != ABS_OK && e != ABS_ERR_NOT_FOUND) {
        fail(r, e, NULL);
        set_last_sync("pull failed");
        return;
    }
    if (changed) {
        /* The UI asks "Jump to ... from another device?"; the shared record keeps the local
         * position until the answer. */
        r->changed = true;
        r->remote = copy;
    } else {
        rd_app_book_merge_back(&copy, gen);
    }
    set_last_sync(changed ? "another device is further on" : "in sync");
    r->err = ABS_OK;
}

static void job_sync_book(const rd_job_t *j, rd_job_result_t *r)
{
    abs_err_t e = push_book(j->id);
    if (e != ABS_OK) {
        fail(r, e, NULL);
        set_last_sync("push failed");
        return;
    }
    job_pull(j, r);
    if (r->err == ABS_OK && !r->changed && rd_app_book_dirty()) {
        /* a stale echo: the server still had a page this T5 had left */
        e = push_book(j->id);
        if (e != ABS_OK) {
            fail(r, e, NULL);
        }
    }
}

/* The titles of the ebooks started elsewhere (rd_sync_all found the ids; /api/me has no
 * titles): the last read RD_STARTED_SHOW that are EPUBs. An item is asked for once and then
 * remembered, so later syncs cost no request for it. */
static void find_started(const rd_sync_t *s, rd_job_result_t *r)
{
    static abs_item_t *known; /* RD_STARTED_MAX, PSRAM; id "" = free, format "" = not an ebook */
    if (!known) {
        known = heap_caps_calloc(RD_STARTED_MAX, sizeof(*known), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    r->started = heap_caps_calloc(RD_STARTED_SHOW, sizeof(*r->started), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!known || !r->started) {
        free(r->started);
        r->started = NULL;
        return;
    }
    /* forget the items no longer listed: every listed one then has a place */
    for (int k = 0; k < RD_STARTED_MAX; k++) {
        bool listed = false;
        for (int i = 0; i < s->nstarted; i++) {
            listed |= strcmp(known[k].id, s->started[i].item_id) == 0;
        }
        if (!listed) {
            known[k].id[0] = '\0';
        }
    }
    for (int i = 0; i < s->nstarted && r->nstarted < RD_STARTED_SHOW; i++) {
        const char *id = s->started[i].item_id;
        abs_item_t *it = NULL, *spare = NULL;
        for (int k = 0; k < RD_STARTED_MAX; k++) {
            if (strcmp(known[k].id, id) == 0) {
                it = &known[k];
            } else if (!known[k].id[0]) {
                spare = &known[k];
            }
        }
        if (!it && spare) {
            const abs_err_t e = abs_item(&s_client, id, spare);
            if (e == ABS_ERR_NOT_FOUND) {
                memset(spare, 0, sizeof(*spare)); /* deleted on the server: don't ask again */
            } else if (e != ABS_OK) {
                spare->id[0] = '\0';
                if (e == ABS_ERR_NETWORK || e == ABS_ERR_UNAUTHORIZED) {
                    free(r->started);
                    r->started = NULL;
                    r->nstarted = 0;
                    return;
                }
                continue;
            }
            snprintf(spare->id, sizeof(spare->id), "%s", id);
            it = spare;
        }
        if (it && strcasecmp(it->ebook_format, "epub") == 0) {
            r->started[r->nstarted].item = *it;
            r->started[r->nstarted].read_at = s->started[i].last_update;
            r->started[r->nstarted++].progress = s->started[i].progress;
        }
    }
}

static void job_sync_all(rd_job_result_t *r)
{
    rd_sync_t s = sync_ctx();
    const abs_err_t e = rd_sync_all(&s);
    if (e != ABS_OK) {
        fail(r, e, NULL);
        set_last_sync("sync failed");
        return;
    }
    set_last_sync("all downloaded books in sync");
    find_started(&s, r);
    r->err = ABS_OK;
}

static void job_mark_remote(const rd_job_t *j, rd_job_result_t *r)
{
    abs_progress_t cur;
    memset(&cur, 0, sizeof(cur));
    abs_err_t e = abs_get_progress(&s_client, j->id, &cur);
    if (e != ABS_OK && e != ABS_ERR_NOT_FOUND) {
        fail(r, e, NULL);
        return;
    }
    if (j->flag) {
        const abs_progress_update_t u = {
            .ebook_location = e == ABS_OK && cur.ebook_location[0] ? cur.ebook_location : NULL,
            .ebook_progress = 1.0,
            .is_finished = true,
            .hide_from_continue = e == ABS_OK ? cur.hide_from_continue : false,
        };
        e = abs_update_progress(&s_client, j->id, &u);
    } else {
        e = e == ABS_ERR_NOT_FOUND ? ABS_OK : abs_delete_progress(&s_client, cur.id);
        if (e == ABS_ERR_NOT_FOUND) {
            e = ABS_OK; /* already gone (also: sent twice, the connection closed under the first) */
        }
    }
    if (e != ABS_OK) {
        fail(r, e, NULL);
        return;
    }
    r->err = ABS_OK;
}

static bool is_long(rd_job_kind_t k)
{
    return k == RD_JOB_DOWNLOAD || k == RD_JOB_CONVERT || k == RD_JOB_UPDATE || k == RD_JOB_DICT;
}

/* ---- the dictionary (rd_ota_dict_install) ---- */

static volatile int s_dict_state = RD_DICT_IDLE;
static volatile int64_t s_dict_done;
static char s_dict_err[96];
static portMUX_TYPE s_dict_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_dict_tried_boot; /* no clock yet: one automatic try per start */
static bool s_dict_wifi_failed; /* the last try failed for want of Wi-Fi: no 12 h wait */

static bool dict_progress(int64_t done, int64_t total, void *arg)
{
    (void)arg;
    s_dict_done = done;
    post_progress(RD_JOB_DICT, 1, (int)(done / 1024), total > 0 ? (int)(total / 1024) : -1, false);
    if (s_cancel) {
        return false; /* going to sleep (or cancelled): not a step aside to come back from */
    }
    if (s_q && uxQueueMessagesWaiting(s_q) > 0) {
        s_dict_yield = true; /* another job waits: it goes first, the download goes on after it */
        return false;
    }
    return !s_cancel;
}

bool rd_net_dict_fetch(void)
{
    if (rd_net_has_job("", RD_JOB_DICT)) {
        return true;
    }
    const rd_job_t j = {.kind = RD_JOB_DICT};
    if (!rd_net_submit(&j)) {
        return false;
    }
    portENTER_CRITICAL(&s_dict_mux);
    s_dict_state = RD_DICT_BUSY;
    s_dict_done = 0;
    portEXIT_CRITICAL(&s_dict_mux);
    return true;
}

rd_dict_fetch_t rd_net_dict_state(int64_t *done, char *err, size_t err_len)
{
    /* dropped from the queue unrun (going to sleep): no longer busy */
    const bool listed = rd_net_has_job("", RD_JOB_DICT);
    portENTER_CRITICAL(&s_dict_mux);
    rd_dict_fetch_t st = (rd_dict_fetch_t)s_dict_state;
    if (st == RD_DICT_BUSY && !listed) {
        st = RD_DICT_IDLE;
    }
    if (done) {
        *done = s_dict_done;
    }
    if (err && err_len) {
        snprintf(err, err_len, "%s", s_dict_err);
    }
    portEXIT_CRITICAL(&s_dict_mux);
    return st;
}

static void dict_finished(rd_dict_fetch_t st, const char *why)
{
    portENTER_CRITICAL(&s_dict_mux);
    s_dict_state = st;
    snprintf(s_dict_err, sizeof(s_dict_err), "%s", why ? why : "");
    portEXIT_CRITICAL(&s_dict_mux);
}

static void job_dict(rd_job_result_t *r)
{
    if (rd_dict_present(RD_DICT_DIR)) {
        ESP_LOGI(TAG, "dictionary: already on the card");
        return;
    }
    if (s_q && uxQueueMessagesWaiting(s_q) > 0) {
        s_dict_yield = true;
        r->err = ABS_ERR_CANCELLED;
        snprintf(r->detail, sizeof(r->detail), "stepped aside");
        return;
    }
    post_progress(RD_JOB_DICT, 1, 0, -1, true);
    int rc = -1;
    for (int attempt = 0;; attempt++) {
        rc = rd_ota_dict_install(rd_app()->cfg.update_url, RD_DICT_DIR, dict_progress, NULL,
                                 r->detail, sizeof(r->detail));
        /* the link dropped mid-download: wait for it and go on (the files already checked
         * stay, and the one in progress continues from its .part), twice at most */
        if (rc != -1 || s_cancel || s_dict_yield || attempt >= 2 || rd_wifi_state() == RD_WIFI_UP) {
            break;
        }
        ESP_LOGW(TAG, "dictionary download dropped: trying again in 3 s (%s)", r->detail);
        for (int t = 0; t < 30 && !s_cancel; t++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (s_cancel || !link_back()) {
            break;
        }
    }
    if (rc == -1 && rd_wifi_state() != RD_WIFI_UP) {
        s_dict_wifi_failed = true; /* the Wi-Fi's doing, not the update server's */
        char why[sizeof(r->detail)];
        snprintf(why, sizeof(why), "%s", r->detail);
        snprintf(r->detail, sizeof(r->detail), "Wi-Fi dropped (%.*s)", (int)sizeof(r->detail) - 17, why);
    }
    if (rc == -2) {
        r->err = ABS_ERR_CANCELLED;
        snprintf(r->detail, sizeof(r->detail), "cancelled");
    } else if (rc < 0) {
        r->err = ABS_ERR_NETWORK;
    } else if (rc == 1) {
        snprintf(r->detail, sizeof(r->detail), "the update server has no dictionary");
    } else {
        r->count = 1;
    }
}

/* After a sync with Wi-Fi up: while the card has no dictionary, get the release's (queued,
 * so the sync's result isn't held up). A failed try waits DICT_RETRY_H hours. */
static void dict_after_sync(void)
{
    if (!rd_ota_has_source(rd_app()->cfg.update_url) || rd_dict_present(RD_DICT_DIR) ||
        rd_net_has_job("", RD_JOB_DICT)) {
        return;
    }
    const time_t now = time(NULL);
    if (rd_time_is_plausible((int64_t)now)) {
        const int hours = (int)(now / 3600);
        const int next = rd_settings_get_int("dict_try", 0);
        if (next > hours && next - hours <= DICT_RETRY_H) {
            return;
        }
    } else if (s_dict_tried_boot) {
        return;
    }
    s_dict_tried_boot = true;
    ESP_LOGI(TAG, "dictionary: none on the card, getting the release's");
    rd_net_dict_fetch();
}

/* ---- firmware updates (rd_ota.h) ---- */

static bool ota_progress(int64_t done, int64_t total, void *arg)
{
    (void)arg;
    post_progress(RD_JOB_UPDATE, 1, (int)(done / 1024), total > 0 ? (int)(total / 1024) : -1, false);
    return !s_cancel;
}

/* What the last check found, for the Settings row: a newer version, or "". */
static void remember_update(const rd_ota_info_t *info)
{
    const bool newer = !info->same && rd_ota_version_cmp(info->version, rd_ota_version()) > 0;
    char was[32];
    rd_settings_get_str("upd_ver", was, sizeof(was));
    if (strcmp(was, newer ? info->version : "") != 0) {
        rd_settings_set_str("upd_ver", newer ? info->version : "");
        if (newer) {
            rd_log_event("update %s available", info->version);
        }
    }
}

bool rd_net_update_available(char *out, size_t len)
{
    char v[32];
    rd_settings_get_str("upd_ver", v, sizeof(v));
    const bool yes = v[0] && rd_ota_version_cmp(v, rd_ota_version()) > 0;
    snprintf(out, len, "%s", yes ? v : "");
    return yes;
}

static void job_update_check(rd_job_result_t *r)
{
    rd_ota_info_t info;
    if (rd_ota_check(rd_app()->cfg.update_url, &info, r->detail, sizeof(r->detail)) != 0) {
        r->err = ABS_ERR_NETWORK;
        return;
    }
    snprintf(r->detail, sizeof(r->detail), "%s", info.version);
    r->changed = !info.same;
    remember_update(&info);
    if (r->changed) {
        /* What's new, for the Install dialog: an older release has no notes file, and then
         * the dialog says what it always said. */
        char *notes = malloc(RD_OTA_NOTES_MAX);
        if (notes && rd_ota_notes(rd_app()->cfg.update_url, notes, RD_OTA_NOTES_MAX) > 0) {
            r->notes = notes;
        } else {
            free(notes);
        }
    }
}

/* Once a week at most, while a sync has Wi-Fi up anyway (the radio never comes on for this):
 * is there a newer firmware? Only marks the Settings row; it never interrupts reading. */
static void weekly_update_check(void)
{
    const char *url = rd_app()->cfg.update_url;
    const time_t now = time(NULL);
    if (!rd_ota_has_source(url) || !rd_time_is_plausible((int64_t)now)) {
        return;
    }
    const int hours = (int)(now / 3600);
    const int last = rd_settings_get_int("upd_chk", 0);
    if (last > 0 && last <= hours && hours - last < UPDATE_EVERY_H) {
        return;
    }
    rd_ota_info_t info;
    char err[96];
    if (rd_ota_check(url, &info, err, sizeof(err)) != 0) {
        rd_settings_set_int("upd_chk", hours - UPDATE_EVERY_H + UPDATE_RETRY_H);
        return;
    }
    rd_settings_set_int("upd_chk", hours);
    remember_update(&info);
}

static void job_update(const rd_job_t *j, rd_job_result_t *r)
{
    post_progress(RD_JOB_UPDATE, 1, 0, -1, true);
    const int rc = rd_ota_install(rd_app()->cfg.update_url, j->id, ota_progress, NULL, r->detail,
                                  sizeof(r->detail));
    if (rc == -2) {
        r->err = ABS_ERR_CANCELLED;
        snprintf(r->detail, sizeof(r->detail), "cancelled");
    } else if (rc != 0) {
        r->err = ABS_ERR_NETWORK;
    } else {
        snprintf(r->detail, sizeof(r->detail), "%s", j->id);
    }
}

static int long_add(const rd_job_t *j)
{
    int slot = -1;
    portENTER_CRITICAL(&s_longs_mux);
    for (int i = 0; i < QUEUE_LEN + 1 && slot < 0; i++) {
        if (!s_longs[i].used) {
            slot = i;
            s_longs[i] = (long_job_t){.used = true, .kind = j->kind};
            memcpy(s_longs[i].id, j->id, sizeof(s_longs[i].id));
        }
    }
    portEXIT_CRITICAL(&s_longs_mux);
    return slot;
}

static void long_remove(int slot)
{
    if (slot >= 0) {
        portENTER_CRITICAL(&s_longs_mux);
        s_longs[slot].used = false;
        portEXIT_CRITICAL(&s_longs_mux);
    }
}

/* The slot of a queued long job (the oldest), and whether it was cancelled while queued. */
static int long_find(const rd_job_t *j, bool *cancelled)
{
    int slot = -1;
    portENTER_CRITICAL(&s_longs_mux);
    for (int i = 0; i < QUEUE_LEN + 1 && slot < 0; i++) {
        if (s_longs[i].used && i != s_cur_long && s_longs[i].kind == j->kind &&
            strcmp(s_longs[i].id, j->id) == 0) {
            slot = i;
            *cancelled = s_longs[i].cancelled;
            s_cur_long = i;
        }
    }
    portEXIT_CRITICAL(&s_longs_mux);
    return slot;
}

static bool needs_wifi(rd_job_kind_t k)
{
    /* COVERS: only when a cover is missing; the Wi-Fi setup jobs run the radio themselves */
    return k != RD_JOB_CONVERT && k != RD_JOB_COVERS && k != RD_JOB_WIFI_SCAN && k != RD_JOB_WIFI_TEST &&
           k != RD_JOB_SETUP_STOP;
}

static void run(const rd_job_t *j)
{
    bool cancelled = false;
    const int slot = is_long(j->kind) ? long_find(j, &cancelled) : -1;
    rd_job_result_t *r = calloc(1, sizeof(*r));
    if (!r) {
        portENTER_CRITICAL(&s_longs_mux);
        s_cur_long = -1;
        portEXIT_CRITICAL(&s_longs_mux);
        long_remove(slot);
        free(j->ids);
        return;
    }
    r->kind = j->kind;
    r->tag = j->tag;
    snprintf(r->id, sizeof(r->id), "%s", j->id);
    s_cancel = cancelled;
    s_long = is_long(j->kind);
    const int64_t t0 = mono_ms();
    bool held = false;
    char cover_after[ABS_ID_LEN] = ""; /* a book whose Asleep image to make after the result */
    if (cancelled) {
        r->err = ABS_ERR_CANCELLED; /* cancelled before it started */
        snprintf(r->detail, sizeof(r->detail), "cancelled");
        goto done;
    }
    if (needs_wifi(j->kind)) {
        const bool own_server = j->kind != RD_JOB_SIGN_IN && j->kind != RD_JOB_UPDATE_CHECK &&
                                j->kind != RD_JOB_UPDATE && /* updates don't need the ABS account */
                                j->kind != RD_JOB_DICT &&   /* nor does the dictionary */
                                j->kind != RD_JOB_SETUP_START; /* nor does setting it up */
        if (!rd_app()->signed_in && own_server) {
            r->err = ABS_ERR_UNAUTHORIZED;
            snprintf(r->detail, sizeof(r->detail), "not signed in");
            goto done;
        }
        /* Work the reader starts by itself waits out a run of failed tries without the
         * radio (rd_wifi_backoff.h); the push before sleep (its own wifi_ms) tries once. */
        const bool automatic = (j->kind == RD_JOB_PUSH && j->wifi_ms == 0) || j->kind == RD_JOB_PULL;
        const int wait = j->wifi_ms > 0 ? j->wifi_ms : DEFAULT_WIFI_MS;
        held = automatic ? rd_wifi_acquire_auto(wait) : rd_wifi_acquire(wait);
        if (!held) {
            r->err = ABS_ERR_NETWORK;
            snprintf(r->detail, sizeof(r->detail), "Wi-Fi: %s", rd_wifi_last_error());
            goto done;
        }
        if (own_server || j->kind == RD_JOB_SIGN_IN) {
            client_prepare();
        }
    }
    switch (j->kind) {
    case RD_JOB_SIGN_IN: job_sign_in(r); break;
    case RD_JOB_SYNC_ALL: job_sync_all(r); break;
    case RD_JOB_DOWNLOAD: job_download(j, r, &held); break;
    case RD_JOB_CONVERT: convert(RD_JOB_CONVERT, j->id, r); break;
    case RD_JOB_PUSH: job_push(j, r); break;
    case RD_JOB_PULL: job_pull(j, r); break;
    case RD_JOB_SYNC_BOOK: job_sync_book(j, r); break;
    case RD_JOB_MARK_REMOTE: job_mark_remote(j, r); break;
    case RD_JOB_COVERS: job_covers(j, r, &held); break;
    case RD_JOB_COVER: job_cover(j, r); break;
    case RD_JOB_UPDATE_CHECK: job_update_check(r); break;
    case RD_JOB_UPDATE: job_update(j, r); break;
    case RD_JOB_WIFI_SCAN: job_wifi_scan(r); break;
    case RD_JOB_WIFI_TEST: job_wifi_test(j, r); break;
    case RD_JOB_SETUP_START: job_setup_start(j, r); break;
    case RD_JOB_SETUP_STOP: setup_stop(); r->err = ABS_OK; break;
    case RD_JOB_SEARCH: job_search(j, r); break;
    case RD_JOB_DICT: job_dict(r); break;
    default: r->err = ABS_ERR_HTTP; break;
    }
    if (held && r->err == ABS_OK) {
        /* Opening or syncing a book (and syncing the list, for the last read one) also makes
         * a missing Asleep image, after the result is out so the reader doesn't wait. */
        if (j->kind == RD_JOB_PULL || j->kind == RD_JOB_SYNC_BOOK) {
            snprintf(cover_after, sizeof(cover_after), "%s", j->id);
        } else if (j->kind == RD_JOB_SYNC_ALL) {
            rd_settings_get_str("last_book", cover_after, sizeof(cover_after));
        }
    }
done:
    if (j->kind == RD_JOB_DICT) {
        /* before the job leaves the list, so the state never reads idle while it ends */
        const bool failed = r->err != ABS_OK && r->err != ABS_ERR_CANCELLED;
        const rd_job_t again = {.kind = RD_JOB_DICT};
        /* a step aside for another job comes back; a cancel (going to sleep) doesn't */
        if (s_dict_yield && !s_cancel && r->err == ABS_ERR_CANCELLED && rd_net_submit(&again)) {
            /* queued behind the job that came in: still busy, the .part goes on from where it is */
            ESP_LOGI(TAG, "dictionary: after the next job");
        } else {
            dict_finished(failed ? RD_DICT_FAILED : RD_DICT_IDLE, failed ? r->detail : NULL);
        }
        s_dict_yield = false;
        /* A failure of the update server waits DICT_RETRY_H hours; no Wi-Fi doesn't: the next
         * sync with Wi-Fi up tries again (without a clock, the one try per start is spent). */
        const bool wifi_failed = !held || s_dict_wifi_failed;
        s_dict_wifi_failed = false;
        const time_t now = time(NULL);
        if (failed && !wifi_failed && rd_time_is_plausible((int64_t)now)) {
            rd_settings_set_int("dict_try", (int)(now / 3600) + DICT_RETRY_H);
        } else if (failed && wifi_failed && !rd_time_is_plausible((int64_t)now)) {
            s_dict_tried_boot = false;
        }
    }
    s_long = false;
    portENTER_CRITICAL(&s_longs_mux);
    s_cur_long = -1;
    portEXIT_CRITICAL(&s_longs_mux);
    long_remove(slot);
    if (r->err == ABS_OK || r->err == ABS_ERR_CANCELLED) {
        ESP_LOGI(TAG, "%s %s: %s (%lld ms)", rd_job_name(j->kind), j->id,
                 r->err == ABS_OK ? "ok" : abs_err_str((abs_err_t)r->err), (long long)(mono_ms() - t0));
    } else {
        /* a warning, so it reaches the card's log (rd_log.h); the item id but not the detail,
         * which can quote the server */
        ESP_LOGW(TAG, "%s %s: %s (%lld ms)", rd_job_name(j->kind), j->id, abs_err_str((abs_err_t)r->err),
                 (long long)(mono_ms() - t0));
    }
    const bool update_look = held && r->err == ABS_OK && j->kind == RD_JOB_SYNC_ALL;
    free(j->ids);
    const rd_ev_t ev = {.type = RD_EV_JOB, .arg = j->kind, .arg2 = r->err, .data = r};
    if (!rd_app_post(&ev)) {
        rd_job_result_free(r);
    }
    if (cover_after[0]) {
        ensure_sleep_cover(cover_after);
    }
    rd_http_esp_close(); /* the job's connection to the server, kept between its requests */
    if (update_look) {
        weekly_update_check();
        dict_after_sync();
    }
    if (held) {
        rd_wifi_release();
    }
    /* Never let a token reach the log or the screen through the error text. */
    memset(&s_client.tokens, 0, sizeof(s_client.tokens));
}

static void net_task(void *arg)
{
    (void)arg;
    for (;;) {
        rd_job_t j;
        /* Wake only when the radio's linger ends (or a job comes), not every second: with
         * Wi-Fi off this task sleeps through whole pages of reading. */
        if (xQueueReceive(s_q, &j, pdMS_TO_TICKS(rd_wifi_idle_wait_ms())) == pdTRUE) {
            s_running_dict = j.kind == RD_JOB_DICT;
            s_running = true;
            run(&j);
            s_running = false;
            s_running_dict = false;
            memset(j.wifi_pw, 0, sizeof(j.wifi_pw)); /* a Wi-Fi password doesn't linger on the stack */
        } else {
            rd_wifi_poll_idle();
            rd_log_poll(); /* the card's log, in batches (rd_log.h) */
        }
    }
}

void rd_net_prepare(void)
{
    if (!s_q) {
        s_q = xQueueCreate(QUEUE_LEN, sizeof(rd_job_t));
    }
}

void rd_net_start(void)
{
    rd_net_prepare();
    /* A static stack: a 16 KB block from the heap can fail once the radio and the UI have
     * fragmented the internal RAM (the reader then started with a blank, frozen screen). */
    static StackType_t s_stack[TASK_STACK];
    static StaticTask_t s_tcb;
    if (!xTaskCreateStaticPinnedToCore(net_task, "net", TASK_STACK, NULL, 3, s_stack, &s_tcb, 1)) {
        ESP_LOGE(TAG, "the network task didn't start");
    }
}

bool rd_net_submit(const rd_job_t *job)
{
    rd_job_t j = *job;
    if (j.kind == RD_JOB_COVERS) {
        j.seq = ++s_covers_submitted; /* only the UI task submits */
    }
    const int slot = is_long(j.kind) ? long_add(&j) : -1;
    if (!s_q || (is_long(j.kind) && slot < 0) || xQueueSend(s_q, &j, 0) != pdTRUE) {
        long_remove(slot);
        ESP_LOGW(TAG, "job queue full: %s dropped", rd_job_name(job->kind));
        return false;
    }
    return true;
}

void rd_net_cancel(void)
{
    portENTER_CRITICAL(&s_longs_mux);
    for (int i = 0; i < QUEUE_LEN + 1; i++) {
        s_longs[i].cancelled = s_longs[i].used;
    }
    portEXIT_CRITICAL(&s_longs_mux);
    s_cancel = true;
}

void rd_net_cancel_item(const char *item_id)
{
    portENTER_CRITICAL(&s_longs_mux);
    for (int i = 0; i < QUEUE_LEN + 1; i++) {
        if (s_longs[i].used && strcmp(s_longs[i].id, item_id) == 0) {
            s_longs[i].cancelled = true;
            if (i == s_cur_long) {
                s_cancel = true;
            }
        }
    }
    portEXIT_CRITICAL(&s_longs_mux);
}

bool rd_net_has_job(const char *item_id, rd_job_kind_t kind)
{
    bool found = false;
    portENTER_CRITICAL(&s_longs_mux);
    for (int i = 0; i < QUEUE_LEN + 1 && !found; i++) {
        found = s_longs[i].used && !s_longs[i].cancelled && s_longs[i].kind == kind &&
                strcmp(s_longs[i].id, item_id) == 0;
    }
    portEXIT_CRITICAL(&s_longs_mux);
    return found;
}

bool rd_net_downloading(const char *item_id)
{
    return rd_net_has_job(item_id, RD_JOB_DOWNLOAD);
}

void rd_net_drop_queued(void)
{
    rd_job_t j;
    while (s_q && xQueueReceive(s_q, &j, 0) == pdTRUE) {
        ESP_LOGI(TAG, "%s %s: dropped (going to sleep)", rd_job_name(j.kind), j.id);
        free(j.ids);
    }
    portENTER_CRITICAL(&s_longs_mux);
    for (int i = 0; i < QUEUE_LEN + 1; i++) {
        if (i != s_cur_long) {
            s_longs[i].used = false;
        }
    }
    portEXIT_CRITICAL(&s_longs_mux);
}

bool rd_net_busy(void)
{
    return s_running || (s_q && uxQueueMessagesWaiting(s_q) > 0);
}

bool rd_net_busy_but_dict(void)
{
    int waiting = s_q ? (int)uxQueueMessagesWaiting(s_q) : 0;
    if (!s_running_dict && rd_net_has_job("", RD_JOB_DICT)) {
        waiting--; /* the dictionary queued, not started: it steps aside too */
    }
    return (s_running && !s_running_dict) || waiting > 0;
}

bool rd_net_long_job(void)
{
    return s_long;
}
