/* What the Continue reading panel and the Asleep screen say about a book (main/book/rd_bookinfo.c):
 * the chapter at a position, the words left, and the "% read" line. */
#include "rd_bookinfo.h"
#include "rd_pace.h"
#include "testutil.h"

static void test_chapter(void)
{
    const rd_toc_entry_t toc[] = {
        {"One", 1, 0, 0}, {"One, part two", 1, 9, 1}, {"Two", 2, 0, 0}, {"Three", 4, 3, 0},
    };
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 0, 5), "");          /* before the first entry */
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 1, 0), "One");
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 1, 8), "One");
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 1, 9), "One, part two");
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 3, 0), "Two");       /* a file with no entry */
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 4, 2), "Two");       /* before its entry's block */
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 4, 3), "Three");
    CHECK_EQ_STR(rd_bookinfo_chapter(toc, 4, 99, 0), "Three");
    CHECK_EQ_STR(rd_bookinfo_chapter(NULL, 0, 1, 0), "");
}

static void test_progress_text(void)
{
    char t[64];
    rd_bookinfo_progress_text(0.47, false, 0, t, sizeof(t));
    CHECK_EQ_STR(t, "47% read");
    rd_bookinfo_progress_text(0.996, false, 0, t, sizeof(t));
    CHECK_EQ_STR(t, "99% read"); /* never 100 % before the end */
    rd_bookinfo_progress_text(0.0, false, 0, t, sizeof(t));
    CHECK_EQ_STR(t, "0% read");
    rd_bookinfo_progress_text(1.4, false, 0, t, sizeof(t));
    CHECK_EQ_STR(t, "100% read");
    rd_bookinfo_progress_text(0.47, false, 5 * 3600 + 10 * 60, t, sizeof(t));
    CHECK_EQ_STR(t, "47% read \xc2\xb7 5 h 10 min left");
    rd_bookinfo_progress_text(0.47, true, 600, t, sizeof(t));
    CHECK_EQ_STR(t, "Finished");
    /* a short buffer is cut, never overrun */
    char s[8];
    rd_bookinfo_progress_text(0.47, false, 600, s, sizeof(s));
    CHECK(strlen(s) < sizeof(s));
}

static void test_real_book(void)
{
    char cache[512];
    rd_book_t *b = t_open("basic.epub", cache, sizeof(cache));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    uint64_t total = 0;
    for (int i = 0; i < rd_book_spine_count(b); i++) {
        total += rd_book_spine_size(b, i);
    }
    CHECK(total > 0);
    CHECK_EQ_INT(rd_bookinfo_words_left(b, 0), total / RD_PACE_BYTES_PER_WORD);
    CHECK_EQ_INT(rd_bookinfo_words_left(b, 1), 0);
    CHECK_EQ_INT(rd_bookinfo_words_left(b, -3), total / RD_PACE_BYTES_PER_WORD);
    const uint32_t half = rd_bookinfo_words_left(b, 0.5);
    CHECK(half + 1 >= total / RD_PACE_BYTES_PER_WORD / 2 && half <= total / RD_PACE_BYTES_PER_WORD / 2 + 1);
    rd_book_close(b);

    rd_bookinfo_t info;
    /* the position names its chapter: the contents entry of that block */
    CHECK(rd_bookinfo_read(cache, "1:9:0", 0.2, &info));
    CHECK_EQ_STR(info.chapter, "Second Section");
    CHECK(rd_bookinfo_read(cache, "1:3:12", 0.1, &info));
    CHECK_EQ_STR(info.chapter, "Chapter One");
    CHECK(rd_bookinfo_read(cache, "3:0:0", 0.9, &info));
    CHECK_EQ_STR(info.chapter, "Chapter Three & Last");
    /* no locator (a position from another device): the chapter at the progress */
    CHECK(rd_bookinfo_read(cache, "", 0.999, &info));
    CHECK_EQ_STR(info.chapter, "Chapter Three & Last");
    CHECK(rd_bookinfo_read(cache, NULL, 0.0, &info));
    CHECK(info.words_left > 0);
    /* a locator past the spine is not trusted */
    CHECK(rd_bookinfo_read(cache, "999:0:0", 0.999, &info));
    CHECK_EQ_STR(info.chapter, "Chapter Three & Last");
    /* no cache */
    char missing[600];
    snprintf(missing, sizeof(missing), "%s/nothing-here", t_work);
    CHECK(!rd_bookinfo_read(missing, "1:0:0", 0.5, &info));
    CHECK_EQ_STR(info.chapter, "");
    CHECK_EQ_INT(info.words_left, 0);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_chapter();
    test_progress_text();
    test_real_book();
    T_DONE();
}
