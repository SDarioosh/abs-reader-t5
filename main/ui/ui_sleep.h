/* The Asleep screen's drawing (ui_main.c shows it before deep sleep). Kept apart from the
 * UI task so the host tests can render it (test/cover). */
#pragma once

#include <stdbool.h>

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

/* Draw the Asleep screen into the framebuffer given to gfx_begin(), which must be white.
 * cover (may be NULL): the last read book's cover, fitted to the whole screen and centred;
 * the bars around it take the colour of its edges (black or white), and the bar under it,
 * when tall enough, holds one small line: "Press BOOT to wake" and the battery. Without a
 * cover: "Asleep", the hint, the title (may be NULL) and the battery, as text.
 * battery_pct < 0: unknown, not shown. */
void ui_sleep_draw(const rd_cover_img_t *cover, const char *title, int battery_pct, bool charging);

/* The screen left up when the reader can't start (app_main, before deep sleep): what
 * happened in plain words, "Press BOOT to try again", and detail (may be NULL) in small
 * text for whoever looks after the reader. Same framebuffer rules as above. */
void ui_fault_draw(const char *message, const char *detail);

#ifdef __cplusplus
}
#endif
