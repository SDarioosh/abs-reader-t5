/* The UI fonts (plan §2), all Fira Sans:
 * - FONT_TEXT: Regular 12 pt, body text;
 * - FONT_TEXT_B: SemiBold 12 pt, item titles, labels, buttons and the active tab;
 * - FONT_BIG: SemiBold 20 pt, screen titles, the clock and headings;
 * - FONT_HUGE: SemiBold 32 pt, ASCII only: the sleep screen and the empty Today.
 * The SemiBold 12/20 fonts hold Latin-1, Latin Extended-A, Greek, Cyrillic and punctuation;
 * gfx.c draws any other character (arrows, ✓, ★, ▲) from the Regular font of the nearest
 * size, and a Greek, Cyrillic or Latin Extended-A letter the Regular font lacks from
 * FiraSansX_12/20 (those scripts only) (gfx_fallback(), tools/make_ui_fonts.sh). */
#pragma once

#include "epdiy.h"

extern const EpdFont FiraSans_12;
extern const EpdFont FiraSans_20;
extern const EpdFont FiraSansSB_12;
extern const EpdFont FiraSansSB_20;
extern const EpdFont FiraSansSB_32;
extern const EpdFont FiraSansX_12;
extern const EpdFont FiraSansX_20;

#define FONT_TEXT FiraSans_12
#define FONT_TEXT_B FiraSansSB_12
#define FONT_BIG FiraSansSB_20
#define FONT_HUGE FiraSansSB_32
/* Regular 20 pt: the fallback of FONT_BIG and FONT_HUGE */
#define FONT_BIG_REGULAR FiraSans_20
