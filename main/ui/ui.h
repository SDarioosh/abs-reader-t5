/* The UI task and its screen stack (portrait, Athena's look: Fira Sans, black on white,
 * partial refreshes, a clean refresh every N counted updates).
 *
 * A screen is a table of callbacks. The stack holds what BOOT goes back through (library ->
 * book detail -> reader -> menu -> text settings). After each event the top screen is drawn
 * again from scratch into the framebuffer and pushed with a partial update; epdiy only
 * drives the pixels that changed. Overlay screens (dialogs) draw the screen below first. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "epdiy.h"
#include "gesture.h"
#include "rd_epd.h"
#include "rd_net.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_screen {
    const char *name;
    void (*enter)(void);  /* became the top (pushed, or the screen above it left) */
    void (*leave)(void);  /* popped or replaced */
    void (*draw)(void);   /* draw everything (the framebuffer is white) and add hit regions */
    void (*on_hit)(int id, int arg, bool long_press);
    /* Gestures not on a hit region (swipes, taps elsewhere); true = handled. */
    bool (*on_gesture)(gesture_kind_t k, int x, int y);
    /* Network results and progress reach every screen on the stack, top first. */
    void (*on_job)(const rd_job_result_t *r);
    void (*on_progress)(int kind, int phase, int done, int total);
    void (*on_tick)(void);  /* top screen only, at the UI tick (ui_tick.h): every second, or every 5 s on the reader */
    /* BOOT short. false: the default (pop, or nothing at the bottom of the stack). */
    bool (*on_back)(void);
    bool overlay;
} ui_screen_t;

void ui_start(void);
/* The UI tick's period now (ms), as ui_tick.h picks it. */
int ui_tick_period_ms(void);
/* From a tick that has real work to do: full clock until the UI task waits again. */
void ui_work(void);

/* The on-screen Back button (drawn by ui_header on every screen above the first) uses this
 * hit id; ui_main handles it like BOOT short. */
#define UI_HIT_BACK (-77)
bool ui_can_go_back(void);
void ui_go_back(void);

void ui_push(const ui_screen_t *s);
void ui_pop(void);
void ui_replace(const ui_screen_t *s);
/* The stack becomes just s. */
void ui_reset(const ui_screen_t *s);
const ui_screen_t *ui_top(void);
bool ui_in_stack(const ui_screen_t *s);

/* Redraw after this event: a partial (GL16) update, counted. */
void ui_invalidate(void);
/* ... with a clean refresh (one flash) instead. */
void ui_invalidate_clean(void);
/* ... a page turn: the whole screen, non-flashing, counted (rd_epd_update_page). */
void ui_invalidate_page(void);
/* ... updating only `area`, not counted (progress bars). */
void ui_invalidate_area(EpdRect area);

/* A hit region for this draw: tap (or long press) inside calls the top screen's on_hit.
 * feedback: a black frame flashes on it at once (DU) before the next screen is drawn. */
void ui_hit(EpdRect r, int id, int arg, bool feedback);

/* A one-line message over the bottom of the screen for a few seconds. */
void ui_toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* How long the last screen took to draw into the framebuffer, before the panel update (ms). */
int ui_last_draw_ms(void);

/* Go to deep sleep now (BOOT held, idle timeout, console). Doesn't return. */
void ui_sleep_now(void);

/* An update was installed (Status > Update): save the open book, say so on the screen and
 * restart into the new firmware. Doesn't return. */
void ui_restart_after_update(const char *version);
/* Erase everything the reader keeps in flash (rd_settings_erase_all) and, with erase_card,
 * its folder on the card, then restart as a new reader. Doesn't return. */
void ui_reset_reader(bool erase_card);

#ifdef __cplusplus
}
#endif
