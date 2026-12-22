/* Small policies of the reading page, kept pure so they are host-tested (test/book
 * test_reading.c): what the footer says and the order a tap on it cycles through, the
 * "Back to where I was" offer after a jump, which pages hold a picture, and when a page turn
 * should flash the screen clean. The reader (ui/ui_reader.c) does the drawing and the input. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rd_book.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the reading page's footer shows (Text and font > Page footer, or a tap on the footer).
 * The numbers are kept in NVS: new choices go at the end, the cycle order is rd_footer_next. */
typedef enum {
    RD_FOOTER_CHAPTER = 0, /* the chapter's title and the book's percent (the default) */
    RD_FOOTER_PAGES,       /* the chapter's title and "Page 3 of 12" in the chapter */
    RD_FOOTER_TIME,        /* the chapter's title and the time left in it, at the learnt pace */
    RD_FOOTER_BAR,         /* a thin bar of the book's progress with chapter marks */
    RD_FOOTER_NONE,        /* nothing (the battery still shows when it runs low) */
    RD_FOOTER_SPLIT,       /* "12 min left · chapter title" on the left, the book's percent right */
    RD_FOOTER_BOOK_TIME,   /* the chapter's title and the time left in the whole book */
    RD_FOOTER_COUNT
} rd_footer_t;

/* The choice after f in the cycle (Nothing last, then back to the first); a bad value gives
 * the default. */
rd_footer_t rd_footer_next(int f);
/* The choice's name in Text and font ("Chapter and %"). */
const char *rd_footer_name(int f);

typedef struct {
    const char *chapter;   /* the chapter's title ("" if none) */
    int page, npages;      /* page in the chapter, 0-based, and the chapter's page count */
    double progress;       /* the book's progress, 0..1 */
    uint32_t chapter_secs; /* time left in the chapter at the learnt pace */
    uint32_t book_secs;    /* time left in the book */
    int low_battery;       /* the battery percent to show, or -1 */
    int back_pct;          /* the "Back to" chip's percent (rd_back_t), or -1 */
} rd_footer_in_t;

/* The footer for rd_layout_render: "left\tright" (either may be empty; out is "" for none).
 * Returns false for the bar footer, which is drawn by rd_layout_footer_bar; out is then only
 * the bar's right-hand text (the low battery, or ""). While the Back chip shows, the left part
 * is "‹ Back to 34%" whatever the choice, and the footer is text. */
bool rd_footer_text(int f, const rd_footer_in_t *in, char *out, size_t len);

/* ---- Back to where I was ---- */

/* The offer lasts this many page turns after the last jump (looking something up and reading
 * a page or two around it), then it goes. */
#define RD_BACK_TURNS 5

typedef struct {
    bool live;
    rd_pos_t pos; /* the page start that was on screen before the jump */
    int pct;      /* its place in the book, for the label */
    uint8_t turns;
} rd_back_t;

void rd_back_clear(rd_back_t *b);
/* A jump (Chapters, Jump to a place, the server's position) from page `from` to page `to`
 * (both page starts). A jump while the offer is live keeps the older place: that is where the
 * reading was, the later jumps were looking around. Landing on the same page, or on the
 * offered place itself, makes no offer. */
void rd_back_jumped(rd_back_t *b, rd_pos_t from, double from_progress, rd_pos_t to);
/* A page turn: the offer goes after RD_BACK_TURNS of them. */
void rd_back_turned(rd_back_t *b);
bool rd_back_live(const rd_back_t *b);
/* Take the offered place (and end the offer); false when there is none. */
bool rd_back_take(rd_back_t *b, rd_pos_t *out);

bool rd_pos_same(const rd_pos_t *a, const rd_pos_t *b);

/* ---- pictures and the clean refresh ---- */

/* Does the page from `start` to `next` (the next page's start, NULL: the chapter's end) show a
 * decoded picture? A picture block is always entered at offset 0, so one that starts the next
 * page is not on this one. */
bool rd_page_has_picture(const rd_block_t *blocks, int nblocks, const rd_pos_t *start, const rd_pos_t *next);

/* Should this page turn be a clean (flashing) refresh on top of the every-N-pages one? Yes for
 * the first page of a chapter reached by turning forward, a page with a picture (in Faster
 * mode the only way it gets its greys), and in Faster mode the page after a picture (black and
 * white updates leave its shadow). No when every turn is clean already (clean_every 1). */
bool rd_turn_clean(bool chapter_start, bool picture, bool left_picture, bool fast, int clean_every);

#ifdef __cplusplus
}
#endif
