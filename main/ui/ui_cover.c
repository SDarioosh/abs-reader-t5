#include "ui_cover.h"

#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "rd_cover.h"
#include "rd_sd.h"

/* A page of thumbnails three times over, plus the book screen's cover: ~60 KB of PSRAM. */
#define CACHE_N 26

typedef struct {
    char id[ABS_ID_LEN];
    rd_cover_kind_t kind;
    rd_cover_img_t img;
    uint32_t used;
} entry_t;

static entry_t s_cache[CACHE_N];
static uint32_t s_clock;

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
    rd_app_cover_path(id, kind, path, sizeof(path));
    rd_cover_img_t img;
    if (rd_cover_load(path, &img) != RD_COVER_OK) {
        return NULL;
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

bool ui_cover_draw(const char *item_id, rd_cover_kind_t kind, EpdRect box)
{
    entry_t *e = item_id && item_id[0] ? find(item_id, kind) : NULL;
    if (!e && item_id && item_id[0]) {
        e = load(item_id, kind);
    }
    if (!e || e->img.w > box.width || e->img.h > box.height) {
        gfx_frame1(box, 0x00);
        return false;
    }
    const int x = box.x + (box.width - e->img.w) / 2, y = box.y + (box.height - e->img.h) / 2;
    gfx_image4(x, y, e->img.w, e->img.h, e->img.px);
    gfx_frame1((EpdRect){x - 1, y - 1, e->img.w + 2, e->img.h + 2}, 0x00);
    return true;
}
