/* Screen geometry (portrait 540 x 960, as Athena's ui_layout.h): a header, the content, a
 * bottom row for buttons and the pager. */
#pragma once

#include "rd_epd.h"
#include "ui_fonts.h"

#define W RD_SCR_W /* 540 */
#define H RD_SCR_H /* 960 */
#define HEADER_H 96
#define TITLE_Y 50 /* the header title's baseline */
#define SUB_Y 84   /* the header's second line */
#define MARGIN 16
#define TOP (HEADER_H + 8)
#define ROW_H 64                 /* the bottom row: buttons and the pager */
#define ROW_Y (H - ROW_H - 10)
#define LIST_BOTTOM (ROW_Y - 10) /* lists and text end here */
#define LIST_W (W - 2 * MARGIN)
#define TEXT (&FONT_TEXT)
#define TEXT_B (&FONT_TEXT_B)
#define BIG (&FONT_BIG)
#define HUGE (&FONT_HUGE)
#define LH 30 /* FONT_TEXT line advance */
