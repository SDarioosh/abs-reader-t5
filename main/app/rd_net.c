#include "rd_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "rd_app.h"
#include "rd_book.h"
#include "rd_http_esp.h"
#include "rd_sd.h"
#include "rd_wifi.h"

static const char *TAG = "net";

#define QUEUE_LEN 8
/* TLS handshakes, cJSON trees and the EPUB converter's tokenizer all run on this stack. */
#define TASK_STACK 16384
#define DEFAULT_WIFI_MS 20000
#define MAX_LIBS 16
#define PROGRESS_EVERY_MS 600

static QueueHandle_t s_q;
static volatile bool s_running, s_long, s_cancel;
static abs_client_t s_client;
static rd_push_log_t s_log;
static char s_log_item[ABS_ID_LEN];
static char s_last_sync[96] = "not yet";
static int64_t s_last_progress_ms;

const char *rd_job_name(rd_job_kind_t k)
{
    static const char *const names[RD_JOB_COUNT] = {
        "sign-in", "libraries", "items", "sync all", "download", "convert", "push", "pull",
        "sync book", "mark",
    };
    return (unsigned)k < RD_JOB_COUNT ? names[k] : "?";
}

void rd_job_result_free(rd_job_result_t *r)
{
    if (r) {
        free(r->libs);
        free(r->items);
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
    if (!a->cfg.password[0]) {
        r->err = ABS_ERR_BAD_LOGIN;
        snprintf(r->detail, sizeof(r->detail),
                 "config.json has no \"password\": add it to sign in (it is removed again after)");
        return;
    }
    char user_id[ABS_ID_LEN] = "", lib[ABS_ID_LEN] = "";
    e = abs_login(&s_client, a->cfg.username, a->cfg.password, user_id, sizeof(user_id), lib, sizeof(lib));
    if (e != ABS_OK) {
        fail(r, e, NULL);
        return;
    }
    rd_app_set_signed_in(user_id);
    ESP_LOGI(TAG, "signed in to ABS %s", ver);
    char cur[ABS_ID_LEN];
    rd_settings_get_str("lib_id", cur, sizeof(cur));
    if (!cur[0] && lib[0]) {
        rd_settings_set_str("lib_id", lib);
    }
    /* Don't leave the password on a removable card (docs/DESIGN.md). */
    if (!a->cfg.keep_password) {
        char *json = rd_fs_read_all(RD_SD_CONFIG, 16384, NULL);
        char *stripped = json ? rd_config_strip_password(json) : NULL;
        if (stripped && rd_fs_write_all(RD_SD_CONFIG, stripped, strlen(stripped)) == 0) {
            ESP_LOGI(TAG, "password removed from config.json");
            memset(a->cfg.password, 0, sizeof(a->cfg.password));
        } else {
            ESP_LOGW(TAG, "couldn't rewrite config.json without the password");
        }
        free(json);
        free(stripped);
    }
    r->err = ABS_OK;
}

static void job_libraries(rd_job_result_t *r)
{
    r->libs = calloc(MAX_LIBS, sizeof(abs_library_t));
    if (!r->libs) {
        r->err = ABS_ERR_NOMEM;
        return;
    }
    const int n = abs_libraries(&s_client, r->libs, MAX_LIBS);
    if (n < 0) {
        fail(r, n, NULL);
        return;
    }
    r->count = n;
    r->err = ABS_OK;
}

static void job_items(const rd_job_t *j, rd_job_result_t *r)
{
    const int limit = j->limit > 0 ? j->limit : 20;
    r->items = calloc((size_t)limit, sizeof(abs_item_t));
    if (!r->items) {
        r->err = ABS_ERR_NOMEM;
        return;
    }
    int total = 0;
    const int n = abs_library_items(&s_client, j->id, j->page, limit, (abs_sort_t)j->sort, j->desc,
                                    r->items, limit, &total);
    if (n < 0) {
        fail(r, n, NULL);
        return;
    }
    r->count = n;
    r->total = total;
    r->page = j->page;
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
    post_progress(kind, 2, 0, 1, true);
    char err[120] = "";
    const int64_t t0 = mono_ms();
    if (rd_book_convert(epub, cache, conv_progress, (void *)(intptr_t)kind, err, sizeof(err)) != 0) {
        r->err = s_cancel ? ABS_ERR_CANCELLED : ABS_ERR_STORAGE;
        snprintf(r->detail, sizeof(r->detail), "%s", s_cancel ? "cancelled" : err[0] ? err : "conversion failed");
        return;
    }
    ESP_LOGI(TAG, "converted in %lld ms", (long long)(mono_ms() - t0));
    r->err = ABS_OK;
}

static void job_download(const rd_job_t *j, rd_job_result_t *r)
{
    char dir[200], epub[200];
    rd_app_book_path(j->id, "", dir, sizeof(dir));
    rd_app_book_path(j->id, "book.epub", epub, sizeof(epub));
    uint64_t free_b = 0;
    if (rd_sd_space(&free_b, NULL) == ESP_OK && j->item.ebook_size > 0 &&
        free_b < (uint64_t)j->item.ebook_size * 3 + 1024 * 1024) {
        /* the EPUB plus its cache (about as big as the text, often less) */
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
    const abs_err_t e = abs_download_ebook(&s_client, j->id, epub, dl_progress, NULL);
    if (e != ABS_OK) {
        fail(r, s_cancel ? ABS_ERR_CANCELLED : e, NULL);
        if (!rd_fs_exists(epub)) {
            rd_fs_rmtree(dir); /* nothing kept: the book isn't "on the card" */
        }
        return;
    }
    write_meta(&j->item, dir);
    /* Converted right away, still holding the CPU at full speed (the Wi-Fi hold); the
     * radio idles and goes off 30 s after the job. */
    convert(RD_JOB_DOWNLOAD, j->id, r);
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
    rd_app_files_lock();
    if (!open) {
        char path[200];
        rd_app_book_path(item_id, "progress.json", path, sizeof(path));
        if (rd_progress_load(path, &copy) != 0 || !copy.exists) {
            rd_app_files_unlock();
            return ABS_OK;
        }
    }
    abs_err_t e = ABS_OK;
    if (copy.dirty || copy.discard_pending) {
        e = rd_sync_push(&s, &copy, &s_log); /* saves progress.json */
    }
    rd_app_files_unlock();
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
    set_last_sync("pushed the open book");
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
    rd_app_files_lock();
    const abs_err_t e = rd_sync_pull(&s, &copy, &s_log, &changed);
    rd_app_files_unlock();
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

static void job_sync_all(rd_job_result_t *r)
{
    rd_sync_t s = sync_ctx();
    rd_app_files_lock();
    const abs_err_t e = rd_sync_all(&s);
    rd_app_files_unlock();
    if (e != ABS_OK) {
        fail(r, e, NULL);
        set_last_sync("sync failed");
        return;
    }
    set_last_sync("all downloaded books in sync");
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
    }
    if (e != ABS_OK) {
        fail(r, e, NULL);
        return;
    }
    r->err = ABS_OK;
}

static bool needs_wifi(rd_job_kind_t k)
{
    return k != RD_JOB_CONVERT;
}

static void run(const rd_job_t *j)
{
    rd_job_result_t *r = calloc(1, sizeof(*r));
    if (!r) {
        return;
    }
    r->kind = j->kind;
    snprintf(r->id, sizeof(r->id), "%s", j->id);
    s_cancel = false;
    s_long = j->kind == RD_JOB_DOWNLOAD || j->kind == RD_JOB_CONVERT;
    const int64_t t0 = mono_ms();
    bool held = false;
    if (needs_wifi(j->kind)) {
        if (!rd_app()->signed_in && j->kind != RD_JOB_SIGN_IN) {
            r->err = ABS_ERR_UNAUTHORIZED;
            snprintf(r->detail, sizeof(r->detail), "not signed in");
            goto done;
        }
        held = rd_wifi_acquire(j->wifi_ms > 0 ? j->wifi_ms : DEFAULT_WIFI_MS);
        if (!held) {
            r->err = ABS_ERR_NETWORK;
            snprintf(r->detail, sizeof(r->detail), "Wi-Fi: %s", rd_wifi_last_error());
            goto done;
        }
        client_prepare();
    }
    switch (j->kind) {
    case RD_JOB_SIGN_IN: job_sign_in(r); break;
    case RD_JOB_LIBRARIES: job_libraries(r); break;
    case RD_JOB_ITEMS: job_items(j, r); break;
    case RD_JOB_SYNC_ALL: job_sync_all(r); break;
    case RD_JOB_DOWNLOAD: job_download(j, r); break;
    case RD_JOB_CONVERT: convert(RD_JOB_CONVERT, j->id, r); break;
    case RD_JOB_PUSH: job_push(j, r); break;
    case RD_JOB_PULL: job_pull(j, r); break;
    case RD_JOB_SYNC_BOOK: job_sync_book(j, r); break;
    case RD_JOB_MARK_REMOTE: job_mark_remote(j, r); break;
    default: r->err = ABS_ERR_HTTP; break;
    }
    if (held) {
        rd_wifi_release();
    }
    /* Never let a token reach the log or the screen through the error text. */
    memset(&s_client.tokens, 0, sizeof(s_client.tokens));
done:
    s_long = false;
    ESP_LOGI(TAG, "%s %s: %s (%lld ms)", rd_job_name(j->kind), j->id,
             r->err == ABS_OK ? "ok" : abs_err_str((abs_err_t)r->err), (long long)(mono_ms() - t0));
    const rd_ev_t ev = {.type = RD_EV_JOB, .arg = j->kind, .arg2 = r->err, .data = r};
    if (!rd_app_post(&ev)) {
        rd_job_result_free(r);
    }
}

static void net_task(void *arg)
{
    (void)arg;
    for (;;) {
        rd_job_t j;
        if (xQueueReceive(s_q, &j, pdMS_TO_TICKS(1000)) == pdTRUE) {
            s_running = true;
            run(&j);
            s_running = false;
        } else {
            rd_wifi_poll_idle();
        }
    }
}

void rd_net_start(void)
{
    s_q = xQueueCreate(QUEUE_LEN, sizeof(rd_job_t));
    xTaskCreatePinnedToCore(net_task, "net", TASK_STACK, NULL, 3, NULL, 1);
}

bool rd_net_submit(const rd_job_t *job)
{
    if (!s_q || xQueueSend(s_q, job, 0) != pdTRUE) {
        ESP_LOGW(TAG, "job queue full: %s dropped", rd_job_name(job->kind));
        return false;
    }
    return true;
}

void rd_net_cancel(void)
{
    s_cancel = true;
}

bool rd_net_busy(void)
{
    return s_running || (s_q && uxQueueMessagesWaiting(s_q) > 0);
}

bool rd_net_long_job(void)
{
    return s_long;
}
