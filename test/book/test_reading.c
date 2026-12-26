/* Reading page policies (main/book/rd_reading.c): the footer's cycle and wording, the "Back to
 * where I was" offer after a jump and when it goes stale, which pages hold a picture, and when
 * a page turn flashes clean. */
#include "epdiy.h"
#include "rd_bookinfo.h"
#include "rd_reading.h"
#include "testutil.h"

static uint8_t fb[HOST_FB_W * HOST_FB_H];

static rd_pos_t P(int spine, int block, uint32_t offset)
{
    return (rd_pos_t){.spine = spine, .block = block, .offset = offset};
}

static void test_footer_cycle(void)
{
    /* every choice is reached once, Nothing is last, and the cycle comes back round */
    int seen[RD_FOOTER_COUNT] = {0};
    int f = RD_FOOTER_CHAPTER;
    for (int i = 0; i < RD_FOOTER_COUNT; i++) {
        CHECK(f >= 0 && f < RD_FOOTER_COUNT);
        seen[f]++;
        const int next = rd_footer_next(f);
        if (i == RD_FOOTER_COUNT - 2) {
            CHECK_EQ_INT(next, RD_FOOTER_NONE);
        }
        f = next;
    }
    CHECK_EQ_INT(f, RD_FOOTER_CHAPTER);
    for (int i = 0; i < RD_FOOTER_COUNT; i++) {
        CHECK_EQ_INT(seen[i], 1);
        CHECK(rd_footer_name(i)[0] != '\0');
    }
    CHECK_EQ_INT(rd_footer_next(RD_FOOTER_CHAPTER), RD_FOOTER_SPLIT);
    CHECK_EQ_INT(rd_footer_next(RD_FOOTER_NONE), RD_FOOTER_CHAPTER);
    /* a stored value from nowhere: the default */
    CHECK_EQ_INT(rd_footer_next(99), RD_FOOTER_CHAPTER);
    CHECK_EQ_INT(rd_footer_next(-1), RD_FOOTER_CHAPTER);
    CHECK_EQ_STR(rd_footer_name(99), "Chapter and %");
    /* the numbers kept in NVS by older builds keep their meaning */
    CHECK_EQ_INT(RD_FOOTER_CHAPTER, 0);
    CHECK_EQ_INT(RD_FOOTER_PAGES, 1);
    CHECK_EQ_INT(RD_FOOTER_TIME, 2);
    CHECK_EQ_INT(RD_FOOTER_BAR, 3);
    CHECK_EQ_INT(RD_FOOTER_NONE, 4);
}

static void test_footer_text(void)
{
    char s[240];
    rd_footer_in_t in = {.chapter = "The Storm", .page = 2, .npages = 12, .progress = 0.427,
                         .chapter_secs = 12 * 60, .book_secs = 185 * 60, .low_battery = -1,
                         .back_pct = -1};
    CHECK(rd_footer_text(RD_FOOTER_CHAPTER, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "The Storm\t42%");
    CHECK(rd_footer_text(RD_FOOTER_PAGES, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "The Storm\tPage 3 of 12");
    CHECK(rd_footer_text(RD_FOOTER_TIME, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "The Storm\t12 min left in chapter");
    CHECK(rd_footer_text(RD_FOOTER_SPLIT, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "12 min left \xc2\xb7 The Storm\t42%");
    CHECK(rd_footer_text(RD_FOOTER_BOOK_TIME, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "The Storm\t3 h 5 min left in book");
    CHECK(rd_footer_text(RD_FOOTER_NONE, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "");
    CHECK(!rd_footer_text(RD_FOOTER_BAR, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "");
    /* no chapter title: no stray separator */
    in.chapter = "";
    rd_footer_text(RD_FOOTER_SPLIT, &in, s, sizeof(s));
    CHECK_EQ_STR(s, "12 min left\t42%");
    in.chapter = NULL;
    rd_footer_text(RD_FOOTER_CHAPTER, &in, s, sizeof(s));
    CHECK_EQ_STR(s, "\t42%");
    in.chapter = "The Storm";
    /* a low battery joins the right part, and shows even with Nothing or the bar */
    in.low_battery = 12;
    rd_footer_text(RD_FOOTER_CHAPTER, &in, s, sizeof(s));
    CHECK_EQ_STR(s, "The Storm\t42% \xc2\xb7 Battery 12%");
    CHECK(rd_footer_text(RD_FOOTER_NONE, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "\tBattery 12%");
    CHECK(!rd_footer_text(RD_FOOTER_BAR, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "Battery 12%");
    in.low_battery = -1;
    /* the Back chip takes the left part, whatever the choice; the bar becomes text */
    in.back_pct = 34;
    rd_footer_text(RD_FOOTER_PAGES, &in, s, sizeof(s));
    CHECK_EQ_STR(s, "\xe2\x80\xb9 Back to 34%\tPage 3 of 12");
    CHECK(rd_footer_text(RD_FOOTER_BAR, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "\xe2\x80\xb9 Back to 34%\t42%");
    CHECK(rd_footer_text(RD_FOOTER_NONE, &in, s, sizeof(s)));
    CHECK_EQ_STR(s, "\xe2\x80\xb9 Back to 34%\t");
    /* a bad stored value draws the default; a long title is cut, never overflowing */
    in.back_pct = -1;
    char longt[400];
    memset(longt, 'a', sizeof(longt) - 1);
    longt[sizeof(longt) - 1] = '\0';
    in.chapter = longt;
    CHECK(rd_footer_text(42, &in, s, sizeof(s)));
    CHECK(strlen(s) < sizeof(s));
    CHECK_CONTAINS(s, "\t42%");
    char tiny[8];
    rd_footer_text(RD_FOOTER_SPLIT, &in, tiny, sizeof(tiny));
    CHECK(strlen(tiny) < sizeof(tiny));
    /* a page exactly 29 % into the book (29,000 of 100,000 bytes, which is 28.999... in
     * floating point) reads 29 %, as the Continue reading panel says it, never one less */
    in.chapter = "The Storm";
    in.progress = 29000.0 / 100000.0;
    rd_footer_text(RD_FOOTER_CHAPTER, &in, s, sizeof(s));
    CHECK_EQ_STR(s, "The Storm\t29%");
    char panel[64];
    rd_bookinfo_progress_text(in.progress, false, 0, panel, sizeof(panel));
    CHECK_EQ_STR(panel, "29% read");
    in.progress = 57.0 / 100.0;
    rd_footer_text(RD_FOOTER_SPLIT, &in, s, sizeof(s));
    CHECK_CONTAINS(s, "\t57%");
    /* ... and still never 100 % before the end */
    in.progress = 0.9996;
    rd_footer_text(RD_FOOTER_CHAPTER, &in, s, sizeof(s));
    CHECK_EQ_STR(s, "The Storm\t99%");
}

static void test_back(void)
{
    rd_back_t b;
    rd_back_clear(&b);
    rd_pos_t out;
    CHECK(!rd_back_live(&b));
    CHECK(!rd_back_take(&b, &out));
    /* a jump from 3:4:120 offers the way back with its percent */
    rd_back_jumped(&b, P(3, 4, 120), 0.347, P(9, 0, 0));
    CHECK(rd_back_live(&b));
    CHECK_EQ_INT(b.pct, 34);
    {
        /* the chip's percent is the page's, as the footer shows it (0.57 is 56.99... * 100) */
        rd_back_t b2;
        rd_back_clear(&b2);
        rd_back_jumped(&b2, P(3, 4, 120), 57.0 / 100.0, P(9, 0, 0));
        CHECK_EQ_INT(b2.pct, 57);
    }
    /* a few pages read around the new place keep it ... */
    for (int i = 0; i < RD_BACK_TURNS - 1; i++) {
        rd_back_turned(&b);
        CHECK(rd_back_live(&b));
    }
    /* ... then it goes */
    rd_back_turned(&b);
    CHECK(!rd_back_live(&b));
    CHECK(!rd_back_take(&b, &out));

    /* taking it gives the old page and ends the offer (no ping-pong) */
    rd_back_jumped(&b, P(3, 4, 120), 0.347, P(9, 0, 0));
    CHECK(rd_back_take(&b, &out));
    CHECK(rd_pos_same(&out, &(rd_pos_t){3, 4, 120}));
    CHECK(!rd_back_live(&b));

    /* a jump to the same page offers nothing */
    rd_back_jumped(&b, P(2, 0, 0), 0.2, P(2, 0, 0));
    CHECK(!rd_back_live(&b));

    /* jumping around keeps the first place, and the turns start again from the last jump */
    rd_back_jumped(&b, P(1, 2, 0), 0.10, P(5, 0, 0));
    rd_back_turned(&b);
    rd_back_turned(&b);
    rd_back_jumped(&b, P(5, 3, 0), 0.50, P(7, 0, 0));
    CHECK(rd_back_live(&b));
    CHECK_EQ_INT(b.pct, 10);
    CHECK_EQ_INT(b.turns, 0);
    CHECK(rd_back_take(&b, &out));
    CHECK(rd_pos_same(&out, &(rd_pos_t){1, 2, 0}));

    /* jumping back to the place by hand ends the offer */
    rd_back_jumped(&b, P(1, 2, 0), 0.10, P(5, 0, 0));
    rd_back_jumped(&b, P(5, 0, 0), 0.50, P(1, 2, 0));
    CHECK(!rd_back_live(&b));
    /* turns with no offer do nothing */
    rd_back_turned(&b);
    CHECK(!rd_back_live(&b));
}

static void test_picture_pages(void)
{
    rd_block_t bl[6] = {0};
    for (int i = 0; i < 6; i++) {
        bl[i].kind = RD_BLK_PARA;
        bl[i].image = RD_IMG_NONE;
    }
    bl[2].kind = RD_BLK_IMAGE;
    bl[2].image = 0;
    bl[4].kind = RD_BLK_IMAGE; /* not decoded: its alt text is drawn, no picture */
    bl[4].image = RD_IMG_NONE;
    bl[5].kind = RD_BLK_IMAGE; /* a spacer pixel */
    bl[5].image = RD_IMG_HIDDEN;
    const rd_pos_t p0 = P(0, 0, 0), p1 = P(0, 1, 40), p2 = P(0, 2, 0), p3 = P(0, 3, 0);
    /* a page ending where the picture starts the next one: no picture */
    CHECK(!rd_page_has_picture(bl, 6, &p0, &p2));
    /* the page that starts with it, or runs over it */
    CHECK(rd_page_has_picture(bl, 6, &p2, &p3));
    CHECK(rd_page_has_picture(bl, 6, &p1, &p3));
    /* the next page starting inside block 2's text would still include block 2 */
    const rd_pos_t mid = P(0, 2, 10);
    CHECK(rd_page_has_picture(bl, 6, &p0, &mid));
    /* to the chapter's end: only undecoded and hidden pictures */
    CHECK(!rd_page_has_picture(bl, 6, &p3, NULL));
    CHECK(!rd_page_has_picture(NULL, 0, &p0, NULL));
    CHECK(!rd_page_has_picture(bl, -1, &p0, NULL));
    const rd_pos_t past = P(0, 9, 0);
    CHECK(rd_page_has_picture(bl, 6, &p0, &past)); /* a next page past the end: clamped */
}

static void test_turn_clean(void)
{
    /* an ordinary turn: the every-N-pages rule alone */
    CHECK(!rd_turn_clean(false, false, false, false, 10));
    CHECK(!rd_turn_clean(false, false, false, true, 10));
    /* a new chapter and a picture page flash, in both modes */
    CHECK(rd_turn_clean(true, false, false, false, 10));
    CHECK(rd_turn_clean(true, false, false, true, 10));
    CHECK(rd_turn_clean(false, true, false, false, 10));
    CHECK(rd_turn_clean(false, true, false, true, 10));
    /* leaving a picture: only black-and-white turns leave its shadow */
    CHECK(rd_turn_clean(false, false, true, true, 10));
    CHECK(!rd_turn_clean(false, false, true, false, 10));
    /* every turn is clean already: nothing extra */
    CHECK(!rd_turn_clean(true, true, true, true, 1));
}

/* Every footer, the Back chip included, draws with glyphs the reader fonts have, inside the
 * footer strip; a PNG of the two-part footer with the chip for a look. */
static void test_footer_render(void)
{
    char cache[512];
    rd_book_t *b = t_open("basic.epub", cache, sizeof(cache));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    rd_page_geom_t g = t_geom();
    for (int fam = 0; fam < 2; fam++) {
        rd_layout_settings_t s;
        rd_layout_settings_default(&s);
        s.family = (uint8_t)fam;
        rd_chapter_pages_t pages;
        CHECK_EQ_INT(rd_layout_chapter(b, NULL, 1, &s, &g, &pages), 0);
        for (int f = 0; f < RD_FOOTER_COUNT; f++) {
            for (int chip = 0; chip < 2; chip++) {
                const rd_footer_in_t in = {.chapter = "A Long Chapter With a Title That Is Far Too Long", .page = 0,
                                           .npages = pages.npages, .progress = 0.5, .chapter_secs = 600,
                                           .book_secs = 4000, .low_battery = 9, .back_pct = chip ? 34 : -1};
                char ft[240];
                const bool text = rd_footer_text(f, &in, ft, sizeof(ft));
                memset(fb, 255, sizeof(fb));
                host_glyph_missing = 0;
                host_fb_outside = 0;
                CHECK_EQ_INT(rd_layout_render(b, &pages, 1, 0, &s, &g, fb, text && ft[0] ? ft : NULL), 0);
                if (!text) {
                    const double marks[2] = {0.25, 0.5};
                    rd_layout_footer_bar(&s, &g, fb, 0.5, marks, 2, ft[0] ? ft : NULL);
                }
                CHECK_EQ_INT(host_glyph_missing, 0);
                CHECK_EQ_INT(host_fb_outside, 0);
                if (fam == 0 && f == RD_FOOTER_SPLIT) {
                    char path[700];
                    snprintf(path, sizeof(path), "%s/footer-split%s.png", t_work, chip ? "-back" : "");
                    CHECK_EQ_INT(t_write_png(path, fb, HOST_FB_W, HOST_FB_H), 0);
                }
            }
        }
        rd_layout_pages_free(&pages);
    }
    rd_book_close(b);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_footer_cycle();
    test_footer_text();
    test_back();
    test_picture_pages();
    test_turn_clean();
    test_footer_render();
    T_DONE();
}
