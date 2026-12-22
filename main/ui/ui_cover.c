#include "ui_cover.h"

#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "rd_cover.h"
#include "rd_sd.h"

/* A page of thumbnails three times over, plus the book screen's cover and half-size ones (the
 * library's Continue reading panel and cover grid): thumbnails take 1.7 KB, half-size covers
 * 7.5 KB, so ~200 KB of PSRAM at the very most. */
#define CACHE_N 26
/* The cache's kind for the book screen's cover at half size (not a file of its own). */
#define KIND_HALF ((rd_cover_kind_t)100)

typedef struct {
    char id[ABS_ID_LEN];
    rd_cover_kind_t kind;
    rd_cover_img_t img;
    uint32_t used;
} entry_t;

static entry_t s_cache[CACHE_N];
static uint32_t s_clock;
/* Books whose book-screen cover isn't on the card: not looked for again on every draw (a
 * grid page would try nine files each time) until the card changes. */
#define MISS_N 16
static char s_miss[MISS_N][ABS_ID_LEN];
static int s_nmiss;

static bool missed(const char *id)
{
    for (int i = 0; i < s_nmiss && i < MISS_N; i++) {
        if (strcmp(s_miss[i], id) == 0) {
            return true;
        }
    }
    return false;
}

static void note_miss(const char *id)
{
    snprintf(s_miss[s_nmiss % MISS_N], ABS_ID_LEN, "%s", id);
    s_nmiss++;
}

void ui_cover_forget_misses(void)
{
    s_nmiss = 0;
}

static entry_t *find(const char *id, rd_cover_kind_t kind)
{
    for (int i = 0; i < CACHE_N; i++) {
        if (s_cache[i].img.px && s_cache[i].kind == kind && strcmp(s_cache[i].id, id) == 0) {
            s_cache[i].used = ++s_clock;
            return &s_cache[i];
        }
    }
    return NULL;
}

static entry_t *load(const char *id, rd_cover_kind_t kind)
{
    if (rd_sd_state() != RD_SD_OK) {
        return NULL;
    }
    char path[200];
    rd_app_cover_path(id, kind == KIND_HALF ? RD_COVER_DETAIL : kind, path, sizeof(path));
    rd_cover_img_t img;
    if (kind == KIND_HALF && missed(id)) {
        return NULL;
    }
    if (rd_cover_load(path, &img) != RD_COVER_OK) {
        if (kind == KIND_HALF) {
            note_miss(id);
        }
        return NULL;
    }
    if (kind == KIND_HALF) {
        /* 30 KB read and averaged once; only the 7 KB result is kept */
        rd_cover_img_t half;
        const int e = rd_cover_half(&img, &half);
        rd_cover_free(&img);
        if (e != RD_COVER_OK) {
            return NULL;
        }
        img = half;
    }
    entry_t *slot = &s_cache[0];
    for (int i = 0; i < CACHE_N; i++) {
        if (!s_cache[i].img.px) {
            slot = &s_cache[i];
            break;
        }
        if (s_cache[i].used < slot->used) {
            slot = &s_cache[i];
        }
    }
    rd_cover_free(&slot->img);
    snprintf(slot->id, sizeof(slot->id), "%s", id);
    slot->kind = kind;
    slot->img = img;
    slot->used = ++s_clock;
    return slot;
}

bool ui_cover_have(const char *item_id, rd_cover_kind_t kind)
{
    if (find(item_id, kind)) {
        return true;
    }
    char path[200];
    rd_app_cover_path(item_id, kind, path, sizeof(path));
    return rd_sd_state() == RD_SD_OK && rd_fs_exists(path);
}

static entry_t *get(const char *item_id, rd_cover_kind_t kind)
{
    entry_t *e = item_id && item_id[0] ? find(item_id, kind) : NULL;
    if (!e && item_id && item_id[0]) {
        e = load(item_id, kind);
    }
    return e;
}

static bool draw_in(const entry_t *e, EpdRect box)
{
    if (!e || e->img.w > box.width || e->img.h > box.height) {
        return false;
    }
    const int x = box.x + (box.width - e->img.w) / 2, y = box.y + (box.height - e->img.h) / 2;
    gfx_image4(x, y, e->img.w, e->img.h, e->img.px);
    gfx_frame1((EpdRect){x - 1, y - 1, e->img.w + 2, e->img.h + 2}, 0x00);
    return true;
}

bool ui_cover_draw(const char *item_id, rd_cover_kind_t kind, EpdRect box)
{
    if (draw_in(get(item_id, kind), box)) {
        return true;
    }
    gfx_frame1(box, 0x00);
    return false;
}

bool ui_cover_draw_medium(const char *item_id, EpdRect box)
{
    if (draw_in(get(item_id, KIND_HALF), box)) {
        return true;
    }
    return ui_cover_draw(item_id, RD_COVER_THUMB, box);
}
