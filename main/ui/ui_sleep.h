/* The Asleep screen's drawing (ui_main.c shows it before deep sleep). Kept apart from the
 * UI task so the host tests can render it (test/cover). */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "rd_cover.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The portrait screen (RD_SCR_W x RD_SCR_H). */
#define UI_SLEEP_W 540
#define UI_SLEEP_H 960
/* The full-screen cover is rendered into this box (books/<id>/sleep.rdc). */
#define UI_SLEEP_COVER_W UI_SLEEP_W
#define UI_SLEEP_COVER_H UI_SLEEP_H
/* The "Press BOOT to wake" line goes under the cover only when the bar there is this tall. */
#define UI_SLEEP_STRIP_MIN 44

/* What the Asleep screen says of the last book read (KOReader's and CrossInk's sleep screens
 * show the same): every field may be empty. */
typedef struct {
    char title[192]; /* ABS_TITLE_LEN */
    char chapter[96];  /* the contents entry of the position */
    char progress[48]; /* "47% read", "Finished" (rd_bookinfo_progress_text) */
    int percent;       /* 0..100 for the bar under it; < 0: no bar */
} ui_sleep_book_t;

/* Draw the Asleep screen into the framebuffer given to gfx_begin(), which must be white.
 * cover (may be NULL): the last read book's cover, fitted to the whole screen and centred;
 * the bars around it take the colour of its edges (black or white). The bar above holds the
 * title, the bar under it "47% read · Chapter 3" (and a progress bar when there is room) over
 * "Press BOOT to wake" and the battery; each only when its bar is tall enough
 * (UI_SLEEP_STRIP_MIN for one line), the hint first. Without a cover: "Asleep", the hint, the
 * title, the same progress line and bar, and the battery, as text. book may be NULL.
 * battery_pct < 0: unknown, not shown. */
void ui_sleep_draw_book(const rd_cover_img_t *cover, const ui_sleep_book_t *book, int battery_pct,
                        bool charging);
/* The same with only a title (may be NULL), as before the book's details were shown. */
void ui_sleep_draw(const rd_cover_img_t *cover, const char *title, int battery_pct, bool charging);
/* The progress line: "47% read \xc2\xb7 Chapter 3", either part alone, or "". */
void ui_sleep_detail_line(const ui_sleep_book_t *book, char *out, size_t len);

/* ui_library.c (device only): what the card says of book item_id (NULL: none) for the Asleep
 * screen: its title (title when given, the reader's, else meta.json's), progress and chapter
 * (book.idx). The open book's position is taken from memory, so it is the page on screen. */
void ui_library_sleep_book(const char *item_id, const char *title, ui_sleep_book_t *out);

/* The screen left up when the reader can't start (app_main, before deep sleep): what
 * happened in plain words, "Press BOOT to try again", and detail (may be NULL) in small
 * text for whoever looks after the reader. Same framebuffer rules as above. */
void ui_fault_draw(const char *message, const char *detail);

#ifdef __cplusplus
}
#endif
