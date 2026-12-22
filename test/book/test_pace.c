/* Reading pace (main/book/rd_pace.c): the default, learning from steady page turns, ignoring
 * flips, short pages and pages left open, clamping, the NVS number and the footer text. */
#include "rd_pace.h"
#include "testutil.h"

/* ms for `words` at `wpm` */
static uint32_t ms_at(uint32_t words, uint32_t wpm)
{
    return words * 60000u / wpm;
}

static void test_learning(void)
{
    rd_pace_t p;
    rd_pace_init(&p);
    CHECK_EQ_INT(p.wpm, RD_PACE_DEFAULT_WPM);
    CHECK_EQ_INT(rd_pace_seconds(&p, 250), 60);
    /* a slow, steady reader: 150 wpm on 300-word pages */
    for (int i = 0; i < 40; i++) {
        CHECK(rd_pace_page(&p, 300, ms_at(300, 150)));
    }
    CHECK(p.wpm >= 145 && p.wpm <= 165);
    CHECK_EQ_INT(p.samples, 40);
    /* the first few pages move it most */
    rd_pace_t q;
    rd_pace_init(&q);
    rd_pace_page(&q, 300, ms_at(300, 400));
    CHECK(q.wpm > 300);
    /* a fast reader: up to the maximum, never past it */
    rd_pace_init(&q);
    for (int i = 0; i < 60; i++) {
        rd_pace_page(&q, 400, ms_at(400, 1200));
    }
    CHECK(q.wpm <= RD_PACE_MAX_WPM && q.wpm > 600);
}

static void test_outliers(void)
{
    rd_pace_t p;
    rd_pace_init(&p);
    for (int i = 0; i < 10; i++) {
        rd_pace_page(&p, 300, ms_at(300, 240));
    }
    const rd_pace_t before = p;
    /* a page left open for ten minutes, a flip, a short page, a too-quick tap */
    CHECK(!rd_pace_page(&p, 300, 10 * 60 * 1000));
    CHECK(!rd_pace_page(&p, 300, 800));
    CHECK(!rd_pace_page(&p, 12, 5000));
    CHECK(!rd_pace_page(&p, 300, 1000));
    /* four times off the settled pace: ignored */
    CHECK(!rd_pace_page(&p, 300, ms_at(300, 1000)));
    CHECK(!rd_pace_page(&p, 300, ms_at(300, 55)));
    CHECK_EQ_INT(p.wpm, before.wpm);
    CHECK_EQ_INT(p.samples, before.samples);
    /* a page twice as slow still counts (a hard passage) */
    CHECK(rd_pace_page(&p, 300, ms_at(300, 120)));
    CHECK(p.wpm < before.wpm);
}

static void test_pack(void)
{
    rd_pace_t p = {.wpm = 312, .samples = 77}, q;
    rd_pace_unpack(rd_pace_pack(&p), &q);
    CHECK_EQ_INT(q.wpm, 312);
    CHECK_EQ_INT(q.samples, 77);
    rd_pace_unpack(0, &q); /* nothing stored */
    CHECK_EQ_INT(q.wpm, RD_PACE_DEFAULT_WPM);
    rd_pace_unpack(5, &q); /* out of range */
    CHECK_EQ_INT(q.wpm, RD_PACE_DEFAULT_WPM);
    rd_pace_unpack(-1, &q);
    CHECK_EQ_INT(q.wpm, RD_PACE_DEFAULT_WPM);
}

static void test_format(void)
{
    char s[32];
    rd_pace_format(0, s, sizeof(s));
    CHECK_EQ_STR(s, "1 min left");
    rd_pace_format(89, s, sizeof(s));
    CHECK_EQ_STR(s, "1 min left");
    rd_pace_format(12 * 60 + 10, s, sizeof(s));
    CHECK_EQ_STR(s, "12 min left");
    rd_pace_format(60 * 60, s, sizeof(s));
    CHECK_EQ_STR(s, "1 h left");
    rd_pace_format(65 * 60, s, sizeof(s));
    CHECK_EQ_STR(s, "1 h 5 min left");
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_learning();
    test_outliers();
    test_pack();
    test_format();
    T_DONE();
}
