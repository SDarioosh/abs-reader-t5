/* The e-paper panel (ED047TC1, 960x540, 16 greys) through epdiy board "v7", copied from the
 * Athena PDA firmware (pda_epd.*; Athena docs/t5-pda-plan.md §1, §5 refresh policy).
 *
 * Draw into rd_epd_fb() with epdiy's drawing and font functions, then call
 * rd_epd_update(). The refresh policy lives here: a partial (non-flashing, GL16) update
 * of the changed area (also for a new screen), a flashing (GC16) one, and a clean one (flash
 * white, redraw every pixel) when asked and after every N counted updates (N is the reader
 * setting "clean refresh every N pages", RD_EPD_PARTIAL_LIMIT by default), to clear
 * ghosting. epdiy only drives pixels that changed, so only a clean update touches the rest
 * of the panel. Measured on the owner's board (Athena README): clean 1.57 s, GC16 of a new
 * screen ~1.0 s, GL16 partial 0.93-0.98 s, nothing changed 0.13 s. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "epdiy.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The panel (physical, landscape). */
#define RD_EPD_W 960
#define RD_EPD_H 540
/* The screen as the UI draws it: portrait (plan §5). epdiy rotates drawing and update
 * areas; touch_gt911.c maps touches into the same frame. */
#define RD_SCR_W 540
#define RD_SCR_H 960

/* The two portrait orientations, as degrees for the console and NVS:
 * 270 = EPD_ROT_INVERTED_PORTRAIT (default; LilyGO's factory firmware holds it this way),
 * 90 = EPD_ROT_PORTRAIT (turned 180 degrees from that). */
#define RD_ROT_DEFAULT 270
#define RD_EPD_PARTIAL_LIMIT 10
/* VCOM in mV: LilyGO's factory firmware default for this panel. */
#define RD_EPD_VCOM_MV 1560

/* epdiy colours: 0x00 black .. 0xFF white (only the upper nibble counts). */
#define EPD_BLACK 0x00
#define EPD_DARK 0x50
#define EPD_GREY 0x90
#define EPD_LIGHT 0xD0
#define EPD_WHITE 0xFF

typedef enum {
    RD_EPD_PARTIAL, /* changed pixels, GL16, no flash */
    RD_EPD_FULL,    /* changed pixels, GC16, flashing: after turning the screen 180° */
    RD_EPD_CLEAN,   /* flash the panel white, then GC16 every pixel: clears ghosting */
} rd_epd_kind_t;

typedef struct {
    uint32_t count[3];   /* per rd_epd_kind_t */
    int last_ms[3];      /* duration of the last update of each kind */
    int since_clean;     /* partial and full updates since the last clean one */
    uint32_t skipped;    /* screen updates skipped: the drawing matched the panel */
} rd_epd_stats_t;

/* epdiy on the board's I2C bus (TPS65185 and PCA9535 port 1 belong to epdiy after this).
 * Doesn't touch the panel: it keeps what it shows (the Asleep screen after a wake). epdiy's
 * framebuffers start white, so make the first update RD_EPD_CLEAN, or redraw what the
 * panel shows and call rd_epd_mark_shown() before partial updates. */
esp_err_t rd_epd_init(i2c_master_bus_handle_t bus);
/* rd_epd_init() succeeded. */
bool rd_epd_ready(void);

/* 90 or 270; kept in NVS ("rd"/"rot"). Takes effect for the next drawing; the caller
 * redraws everything. */
void rd_epd_set_rotation(int degrees);
int rd_epd_rotation(void);
/* A touch on the physical panel (landscape, 960x540) to screen coordinates. */
void rd_epd_touch_to_screen(int px, int py, int *x, int *y);

uint8_t *rd_epd_fb(void);
/* Fill the framebuffer white. */
void rd_epd_clear_fb(void);
/* The framebuffer as drawn is what the panel shows now (epdiy's back buffer := front): the
 * next updates drive only what differs from it. For a timer wake, which redraws the Asleep
 * screen in RAM without a refresh. */
void rd_epd_mark_shown(void);

/* Push the framebuffer to the panel. Blocks for the refresh (~0.1-1.6 s). Returns the
 * kind actually done (a partial or full update becomes clean when the budget ran out).
 * A partial or full update whose drawing matches what the panel shows does nothing and
 * isn't counted. */
rd_epd_kind_t rd_epd_update(rd_epd_kind_t kind);
/* Partial update of one area only (pending marks, a tapped row). */
rd_epd_kind_t rd_epd_update_area(EpdRect area);
/* A small partial update that doesn't count towards the clean budget (the minute clock). */
void rd_epd_update_light(EpdRect area);
/* A fast black-and-white (DU) update of one area, not counted either: tap feedback, drawn
 * just before a new screen's update repaints it. Only black and white come out right. */
void rd_epd_update_fast(EpdRect area);

/* A page turn: the whole screen, non-flashing, counted towards the clean budget (so every
 * N-th turn is a clean refresh). fast = DU (black and white only, quicker) instead of GL16
 * (the only greyscale mode of the ED047TC1 waveform that doesn't flash). */
rd_epd_kind_t rd_epd_update_page(bool fast);

/* Counted updates between two clean refreshes (1..100). */
void rd_epd_set_clean_every(int n);
int rd_epd_clean_every(void);

void rd_epd_get_stats(rd_epd_stats_t *out);

#ifdef __cplusplus
}
#endif
