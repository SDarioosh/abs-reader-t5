/* English hyphenation (main/book/rd_hyph.c): known words against TeX's en-us results, the
 * minimums (2 letters before a break, 3 after), case, words it must leave alone, the book
 * languages that turn it on, and how long a word takes. */
#include <stdlib.h>

#include "rd_hyph.h"
#include "testutil.h"

/* The word with "-" at each break point. */
static void hyph(const char *w, char *out, size_t cap)
{
    bool brk[RD_HYPH_MAX_WORD + 8];
    const int n = (int)strlen(w);
    rd_hyph_points(w, n, brk);
    size_t o = 0;
    for (int k = 0; k < n && o + 3 < cap; k++) {
        if (n <= RD_HYPH_MAX_WORD && brk[k]) {
            out[o++] = '-';
        }
        out[o++] = w[k];
    }
    out[o] = 0;
}

static void check_word(const char *w, const char *want)
{
    char got[128];
    hyph(w, got, sizeof(got));
    CHECK_EQ_STR(got, want);
}

static void test_words(void)
{
    /* what TeX gives with the same patterns (hyph-en-us, left 2, right 3) */
    check_word("hyphenation", "hy-phen-ation");
    check_word("computer", "com-puter");
    check_word("table", "ta-ble");             /* an exception in the pattern file */
    check_word("associate", "as-so-ciate");    /* another */
    check_word("project", "project");          /* an exception with no breaks */
    check_word("algorithm", "al-go-rithm");
    check_word("typesetting", "type-set-ting");
    check_word("extraordinary", "ex-tra-or-di-nary");
    check_word("dictionary", "dic-tio-nary");
    check_word("concatenation", "con-cate-na-tion");
    check_word("understanding", "un-der-stand-ing");
    check_word("beautiful", "beau-ti-ful");
    check_word("possibility", "pos-si-bil-ity");
    check_word("morning", "morn-ing");
    check_word("window", "win-dow");
    /* case doesn't matter, and the result keeps the word's own letters */
    check_word("Hyphenation", "Hy-phen-ation");
    check_word("HYPHENATION", "HY-PHEN-ATION");
    /* too short to break with 2 + 3 letters, or no point inside the minimums */
    check_word("cat", "cat");
    check_word("into", "into");
    check_word("about", "about");
    check_word("the", "the");
}

static void test_limits(void)
{
    bool brk[64];
    /* not letters: left alone */
    CHECK_EQ_INT(rd_hyph_points("comp1ter", 8, brk), 0);
    CHECK_EQ_INT(rd_hyph_points("don't-go", 8, brk), 0);
    CHECK_EQ_INT(rd_hyph_points("caf\xc3\xa9s", 6, brk), 0);
    CHECK_EQ_INT(rd_hyph_points("", 0, brk), 0);
    /* longer than RD_HYPH_MAX_WORD: left alone (and brk cleared) */
    char longw[RD_HYPH_MAX_WORD + 2];
    memset(longw, 'a', sizeof(longw));
    memcpy(longw, "pneumonoultramicroscopicsilicovolcanoconiosis", sizeof(longw));
    bool big[RD_HYPH_MAX_WORD + 2];
    memset(big, 1, sizeof(big));
    CHECK_EQ_INT(rd_hyph_points(longw, (int)sizeof(longw), big), 0);
    for (size_t i = 0; i < sizeof(big); i++) {
        CHECK(!big[i]);
    }
    /* the minimums hold for every word of a sample text */
    const char *words[] = {"responsibility", "international", "photographic", "dangerously", "hyphenated",
                           "characterization", "unbelievable", "neighborhood", "everything", "somewhere"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        const int n = (int)strlen(words[i]);
        CHECK(rd_hyph_points(words[i], n, brk) > 0);
        CHECK(!brk[0] && !brk[1]);
        CHECK(!brk[n - 2] && !brk[n - 1]);
    }
}

static void test_language(void)
{
    CHECK(rd_hyph_language_ok(NULL));
    CHECK(rd_hyph_language_ok(""));
    CHECK(rd_hyph_language_ok("en"));
    CHECK(rd_hyph_language_ok("EN"));
    CHECK(rd_hyph_language_ok("en-US"));
    CHECK(rd_hyph_language_ok("en-GB"));
    CHECK(rd_hyph_language_ok("en_us"));
    CHECK(rd_hyph_language_ok("eng"));
    CHECK(rd_hyph_language_ok("und"));
    CHECK(!rd_hyph_language_ok("fr"));
    CHECK(!rd_hyph_language_ok("de-DE"));
    CHECK(!rd_hyph_language_ok("es"));
    CHECK(!rd_hyph_language_ok("enm")); /* Middle English: not these patterns */
    CHECK(!rd_hyph_language_ok("el"));
}

static void test_speed(void)
{
    const char *words[] = {"hyphenation", "extraordinary", "responsibility", "understanding", "photographic"};
    bool brk[64];
    int points = 0;
    double t0 = t_now();
    for (int r = 0; r < 2000; r++) {
        for (int i = 0; i < 5; i++) {
            points += rd_hyph_points(words[i], (int)strlen(words[i]), brk);
        }
    }
    double t1 = t_now();
    CHECK(points > 0);
    printf("hyphenation: %.2f us per word (host, ASan build)\n", (t1 - t0) * 1e6 / 10000);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_words();
    test_limits();
    test_language();
    test_speed();
    T_DONE();
}
