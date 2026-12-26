/* Reading page policies (see rd_reading.h). */
#include "rd_reading.h"

#include <stdio.h>
#include <string.h>

#include "rd_pace.h"

#define DOT " \xc2\xb7 "            /* " · " between two parts of one side */
#define BACK_ARROW "\xe2\x80\xb9 " /* "‹ " */

/* The cycle a tap on the footer goes through: the text choices from the fullest to the
 * plainest, then the bar, then nothing, and round again. */
static const uint8_t ORDER[RD_FOOTER_COUNT] = {
    RD_FOOTER_CHAPTER, RD_FOOTER_SPLIT, RD_FOOTER_PAGES, RD_FOOTER_TIME,
    RD_FOOTER_BOOK_TIME, RD_FOOTER_BAR, RD_FOOTER_NONE,
};

static const char *const NAMES[RD_FOOTER_COUNT] = {
    [RD_FOOTER_CHAPTER] = "Chapter and %",
    [RD_FOOTER_PAGES] = "Page in chapter",
    [RD_FOOTER_TIME] = "Chapter time left",
    [RD_FOOTER_BAR] = "Progress bar",
    [RD_FOOTER_NONE] = "Nothing",
    [RD_FOOTER_SPLIT] = "Time left and %",
    [RD_FOOTER_BOOK_TIME] = "Book time left",
};

rd_footer_t rd_footer_next(int f)
{
    for (int i = 0; i < RD_FOOTER_COUNT; i++) {
        if (ORDER[i] == f) {
            return (rd_footer_t)ORDER[(i + 1) % RD_FOOTER_COUNT];
        }
    }
    return RD_FOOTER_CHAPTER;
}

const char *rd_footer_name(int f)
{
    return f >= 0 && f < RD_FOOTER_COUNT ? NAMES[f] : NAMES[RD_FOOTER_CHAPTER];
}

/* The book's percent as the reader shows it everywhere (rd_bookinfo_progress_text too):
 * rounded down, so 99.6 % is never 100 % before the end, but 0.29 (28.999... * 100 in
 * floating point) is 29. */
static int percent(double progress)
{
    const int pct = (int)(progress * 100.0 + 1e-6);
    return pct < 0 ? 0 : pct > 100 ? 100 : pct;
}

/* The right-hand part of a text footer for choice f. */
static void right_part(int f, const rd_footer_in_t *in, char *out, size_t len)
{
    char t[32];
    out[0] = '\0';
    switch (f) {
    case RD_FOOTER_PAGES:
        snprintf(out, len, "Page %d of %d", in->page + 1, in->npages);
        break;
    case RD_FOOTER_TIME:
        rd_pace_format(in->chapter_secs, t, sizeof(t));
        snprintf(out, len, "%s in chapter", t);
        break;
    case RD_FOOTER_BOOK_TIME:
        rd_pace_format(in->book_secs, t, sizeof(t));
        snprintf(out, len, "%s in book", t);
        break;
    case RD_FOOTER_NONE:
        break;
    default: /* chapter and %, time left and %, and the bar when the Back chip replaces it */
        snprintf(out, len, "%d%%", percent(in->progress));
        break;
    }
}

bool rd_footer_text(int f, const rd_footer_in_t *in, char *out, size_t len)
{
    if (f < 0 || f >= RD_FOOTER_COUNT) {
        f = RD_FOOTER_CHAPTER;
    }
    const bool back = in->back_pct >= 0;
    char low[24] = "";
    if (in->low_battery >= 0) {
        snprintf(low, sizeof(low), "Battery %d%%", in->low_battery);
    }
    if (f == RD_FOOTER_BAR && !back) {
        snprintf(out, len, "%s", low);
        return false;
    }
    char right[64];
    right_part(f, in, right, sizeof(right));
    if (low[0]) {
        const size_t n = strlen(right);
        snprintf(right + n, sizeof(right) - n, "%s%s", n ? DOT : "", low);
    }
    const char *chapter = in->chapter ? in->chapter : "";
    if (back) {
        /* the chip stands where the chapter's title is, so it is in the same place on every
         * page; the right part stays as chosen */
        snprintf(out, len, BACK_ARROW "Back to %d%%\t%s", in->back_pct, right);
    } else if (f == RD_FOOTER_NONE) {
        snprintf(out, len, "%s%s", low[0] ? "\t" : "", low);
    } else if (f == RD_FOOTER_SPLIT) {
        /* the time first: rd_layout cuts the left part's end with an ellipsis, which then
         * shortens the title and never the time */
        char t[32];
        rd_pace_format(in->chapter_secs, t, sizeof(t));
        snprintf(out, len, "%s%s%.150s\t%s", t, chapter[0] ? DOT : "", chapter, right);
    } else {
        snprintf(out, len, "%.150s\t%s", chapter, right);
    }
    return true;
}

/* ---- Back to where I was ---- */

bool rd_pos_same(const rd_pos_t *a, const rd_pos_t *b)
{
    return a->spine == b->spine && a->block == b->block && a->offset == b->offset;
}

void rd_back_clear(rd_back_t *b)
{
    memset(b, 0, sizeof(*b));
}

void rd_back_jumped(rd_back_t *b, rd_pos_t from, double from_progress, rd_pos_t to)
{
    if (b->live) {
        /* still looking around: the place to go back to stays, the turns start again */
        if (rd_pos_same(&b->pos, &to)) {
            rd_back_clear(b); /* jumped back there by hand */
        } else {
            b->turns = 0;
        }
        return;
    }
    if (rd_pos_same(&from, &to)) {
        return;
    }
    b->live = true;
    b->pos = from;
    b->pct = percent(from_progress);
    b->turns = 0;
}

void rd_back_turned(rd_back_t *b)
{
    if (b->live && ++b->turns >= RD_BACK_TURNS) {
        rd_back_clear(b);
    }
}

bool rd_back_live(const rd_back_t *b)
{
    return b->live;
}

bool rd_back_take(rd_back_t *b, rd_pos_t *out)
{
    if (!b->live) {
        return false;
    }
    *out = b->pos;
    rd_back_clear(b);
    return true;
}

/* ---- pictures and the clean refresh ---- */

bool rd_page_has_picture(const rd_block_t *blocks, int nblocks, const rd_pos_t *start, const rd_pos_t *next)
{
    if (!blocks || nblocks <= 0 || !start) {
        return false;
    }
    int last = nblocks - 1;
    if (next) {
        last = next->offset > 0 ? next->block : next->block - 1;
    }
    if (last >= nblocks) {
        last = nblocks - 1;
    }
    for (int i = start->block < 0 ? 0 : start->block; i <= last; i++) {
        if (blocks[i].kind == RD_BLK_IMAGE && blocks[i].image >= 0) {
            return true;
        }
    }
    return false;
}

bool rd_turn_clean(bool chapter_start, bool picture, bool left_picture, bool fast, int clean_every)
{
    if (clean_every <= 1) {
        return false; /* every turn is a clean refresh already */
    }
    return chapter_start || picture || (fast && left_picture);
}
