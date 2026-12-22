/* books/<itemId>/progress.json: one book's local reading position and sync state. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "cJSON.h"
#include "rd_sync.h"

#define PROGRESS_FILE_MAX (16 * 1024)

static void copy_str(char *dst, size_t n, const cJSON *v)
{
    const char *s = cJSON_IsString(v) ? v->valuestring : "";
    size_t len = strlen(s);
    /* A value that doesn't fit is dropped, not cut: a cut CFI or locator points elsewhere. */
    if (len >= n) len = 0;
    memcpy(dst, s, len);
    dst[len] = '\0';
}

static int64_t get_i64(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? (int64_t)v->valuedouble : 0;
}

int rd_progress_from_json(const char *json, rd_progress_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!json) return -1;
    cJSON *o = cJSON_Parse(json);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return -1;
    }
    copy_str(out->item_id, sizeof(out->item_id), cJSON_GetObjectItemCaseSensitive(o, "item_id"));
    copy_str(out->locator, sizeof(out->locator), cJSON_GetObjectItemCaseSensitive(o, "locator"));
    copy_str(out->ebook_location, sizeof(out->ebook_location), cJSON_GetObjectItemCaseSensitive(o, "ebook_location"));
    const cJSON *pr = cJSON_GetObjectItemCaseSensitive(o, "progress");
    out->progress = cJSON_IsNumber(pr) ? pr->valuedouble : 0.0;
    if (out->progress < 0.0) out->progress = 0.0;
    if (out->progress > 1.0) out->progress = 1.0;
    out->is_finished = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "is_finished"));
    out->hidden = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "hidden"));
    out->local_updated_at = get_i64(o, "local_updated_at");
    out->remote_updated_at = get_i64(o, "remote_updated_at");
    out->dirty = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "dirty"));
    out->discard_pending = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "discard_pending"));
    out->exists = true;
    cJSON_Delete(o);
    return 0;
}

char *rd_progress_to_json(const rd_progress_t *p)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "item_id", p->item_id);
    cJSON_AddStringToObject(o, "locator", p->locator);
    if (p->ebook_location[0]) {
        cJSON_AddStringToObject(o, "ebook_location", p->ebook_location);
    } else {
        cJSON_AddNullToObject(o, "ebook_location");
    }
    cJSON_AddNumberToObject(o, "progress", p->progress);
    cJSON_AddBoolToObject(o, "is_finished", p->is_finished);
    cJSON_AddBoolToObject(o, "hidden", p->hidden);
    /* ms timestamps are < 2^53, so a double holds them exactly. */
    cJSON_AddNumberToObject(o, "local_updated_at", (double)p->local_updated_at);
    cJSON_AddNumberToObject(o, "remote_updated_at", (double)p->remote_updated_at);
    cJSON_AddBoolToObject(o, "dirty", p->dirty);
    cJSON_AddBoolToObject(o, "discard_pending", p->discard_pending);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

/* Reads a whole small file; NULL with errno ENOENT if it doesn't exist. */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = malloc(PROGRESS_FILE_MAX + 1);
    if (!buf) {
        fclose(f);
        errno = ENOMEM;
        return NULL;
    }
    size_t n = fread(buf, 1, PROGRESS_FILE_MAX, f);
    bool err = ferror(f);
    fclose(f);
    if (err) {
        free(buf);
        errno = EIO;
        return NULL;
    }
    buf[n] = '\0';
    return buf;
}

int rd_progress_load(const char *path, rd_progress_t *out)
{
    memset(out, 0, sizeof(*out));
    char tmp[512];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;
    errno = 0;
    char *text = read_file(path);
    if (!text && errno == ENOENT) {
        /* Power lost between removing the old file and renaming the new one (FAT can't
         * rename over an existing file): the .tmp holds the latest complete copy. */
        errno = 0;
        text = read_file(tmp);
        if (!text && errno == ENOENT) return 0; /* no record yet */
    }
    if (!text) return -1;
    int rc = rd_progress_from_json(text, out);
    free(text);
    return rc;
}

int rd_progress_save(const char *path, const rd_progress_t *p)
{
    char tmp[512];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;
    char *text = rd_progress_to_json(p);
    if (!text) return -1;
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        free(text);
        return -1;
    }
    size_t len = strlen(text);
    bool ok = fwrite(text, 1, len, f) == len;
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    free(text);
    if (!ok) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        /* FAT (the SD card) won't rename over an existing file: remove it first. load()
         * falls back to the .tmp if power is lost in between. */
        remove(path);
        if (rename(tmp, path) != 0) return -1;
    }
    return 0;
}

int64_t rd_progress_last_read(const rd_progress_t *p)
{
    return p && p->exists && p->local_updated_at > 0 ? p->local_updated_at : 0;
}

int rd_progress_cmp_recent(int64_t a_at, const char *a_title, int64_t b_at, const char *b_title)
{
    if (a_at != b_at) return a_at > b_at ? -1 : 1;
    return strcasecmp(a_title ? a_title : "", b_title ? b_title : "");
}
