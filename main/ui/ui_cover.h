/* Cover images on screen (library rows, the book screen), read from the card's .rdc files
 * (rd_app_cover_path) through a small RAM cache, so paging the list doesn't re-read them. */
#pragma once

#include <stdbool.h>

#include "epdiy.h"
#include "rd_app.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The cover is on the card (cached or as a file). */
bool ui_cover_have(const char *item_id, rd_cover_kind_t kind);
/* Draw the item's cover centred in box with a thin frame around it, or a framed empty
 * placeholder the size of the box when the card has none. Returns true when it drew the
 * cover. */
bool ui_cover_draw(const char *item_id, rd_cover_kind_t kind, EpdRect box);
/* A cover for a box of about RD_MEDIUM_W x RD_MEDIUM_H (the Continue reading panel, the cover
 * grid): the book screen's cover at half size when the card has it (a downloaded book does),
 * else the thumbnail centred, else the placeholder. Returns true when it drew a cover. */
#define RD_MEDIUM_W (RD_DETAIL_COVER_W / 2)
#define RD_MEDIUM_H (RD_DETAIL_COVER_H / 2)
bool ui_cover_draw_medium(const char *item_id, EpdRect box);
/* The card changed (a download, a delete, a rescan): look for book-screen covers again. */
void ui_cover_forget_misses(void);

#ifdef __cplusplus
}
#endif
