/* Dictionary lookups (rd_dict.c) over the dictionaries test/book/make_test_dicts.py makes:
 * a WordNet-made one (tools/make_dict.py: dictzip, .syn, .rdx), the same in small dictzip
 * chunks and as a plain .dict, a stale .rdx, HTML and multi-field entries with 64-bit
 * offsets, a long entry, broken ones; every headword found; words as they stand in books
 * (inflections, possessives, curly apostrophes, ligatures, case). */
#include <stdlib.h>
#include <unistd.h>

#include "rd_dict.h"
#include "testutil.h"

static char dicts[512];

static const char *dir_of(const char *name)
{
    static char p[600];
    snprintf(p, sizeof p, "%s/%s", dicts, name);
    return p;
}

static char text[4096];

/* Looks a word up; returns the result code, the head in head. */
static int look(rd_dict_t *d, const char *word, rd_dict_result_t *r)
{
    char err[128] = "";
    int rc = rd_dict_lookup(d, word, text, sizeof text, r, err, sizeof err);
    if (rc < 0) {
        fprintf(stderr, "lookup %s: %s\n", word, err);
    }
    return rc;
}

#define EXPECT_HEAD(d, word, want)                                                                 \
    do {                                                                                           \
        rd_dict_result_t r_;                                                                       \
        CHECK_EQ_INT(look((d), (word), &r_), 1);                                                   \
        CHECK_EQ_STR(r_.head, (want));                                                             \
        CHECK_EQ_INT(r_.len, strlen(text));                                                        \
    } while (0)

static void test_words(void)
{
    char out[RD_DICT_WORD_MAX];
    rd_dict_clean_word("don\xE2\x80\x99t", 7, out, sizeof out);
    CHECK_EQ_STR(out, "don't");
    rd_dict_clean_word("\xEF\xAC\x81nest", 7, out, sizeof out); /* the "fi" ligature */
    CHECK_EQ_STR(out, "finest");
    rd_dict_clean_word("hy\xC2\xADphen\xE2\x80\x8B", 11, out, sizeof out);
    CHECK_EQ_STR(out, "hyphen");
    rd_dict_clean_word("well\xE2\x80\x91known", 12, out, sizeof out);
    CHECK_EQ_STR(out, "well-known");
    rd_dict_clean_word("'tis.", 5, out, sizeof out);
    CHECK_EQ_STR(out, "tis");
    rd_dict_clean_word("Ma\xC3\xAFt\xC3\xA9", 7, out, sizeof out);
    CHECK_EQ_STR(out, "Ma\xC3\xAFt\xC3\xA9");
    char longw[200];
    memset(longw, 'a', sizeof longw);
    rd_dict_clean_word(longw, sizeof longw, out, sizeof out);
    CHECK_EQ_INT(strlen(out), RD_DICT_WORD_MAX - 1);

    char c[RD_DICT_MAX_CANDIDATES][RD_DICT_WORD_MAX];
    int own = 0;
    int n = rd_dict_candidates("Running", c, RD_DICT_MAX_CANDIDATES, &own);
    CHECK_EQ_INT(own, 2);
    CHECK_EQ_STR(c[0], "Running");
    CHECK_EQ_STR(c[1], "running");
    bool run = false;
    for (int i = own; i < n; i++) {
        run = run || !strcmp(c[i], "run");
        for (int k = 0; k < i; k++) {
            CHECK(strcmp(c[i], c[k]) != 0); /* no form twice */
        }
    }
    CHECK(run);
    n = rd_dict_candidates("John's", c, RD_DICT_MAX_CANDIDATES, &own);
    CHECK_EQ_INT(own, 4);
    CHECK_EQ_STR(c[2], "John");
    CHECK_EQ_STR(c[3], "john");
    n = rd_dict_candidates("glass", c, RD_DICT_MAX_CANDIDATES, &own);
    for (int i = 0; i < n; i++) {
        CHECK(strcmp(c[i], "glas") != 0);
    }
    n = rd_dict_candidates("finest", c, RD_DICT_MAX_CANDIDATES, &own);
    int fine = -1, fin = -1;
    for (int i = 0; i < n; i++) {
        fine = !strcmp(c[i], "fine") && fine < 0 ? i : fine;
        fin = !strcmp(c[i], "fin") && fin < 0 ? i : fin;
    }
    CHECK(fine >= 0 && fin > fine); /* a stem + e before the bare stem */
    CHECK(rd_dict_candidates("Houses", c, 3, NULL) == 3);

    CHECK(rd_dict_cmp("apple", "Banana") < 0);
    CHECK(rd_dict_cmp("Apple", "apple") < 0); /* same ignoring case: byte order */
    CHECK(rd_dict_cmp("apple", "apple") == 0);
    CHECK(rd_dict_cmp("a", "ab") < 0);
}

static void test_wordnet(const char *name, int built)
{
    char err[128] = "";
    rd_dict_t *d = rd_dict_open(dir_of(name), err, sizeof err);
    CHECK(d != NULL);
    if (!d) {
        fprintf(stderr, "%s: %s\n", name, err);
        return;
    }
    if (built >= 0) {
        CHECK_EQ_INT(rd_dict_index_built(d), built);
    }
    CHECK(rd_dict_word_count(d) >= 590);
    rd_dict_result_t r;
    CHECK_EQ_INT(look(d, "house", &r), 1);
    CHECK_EQ_STR(r.head, "house");
    CHECK_CONTAINS(text, "noun\n1. a building where people live\n\"a house by the sea\"\n2. a family line");
    CHECK_CONTAINS(text, "\n\nverb\n1. to give a place to live");
    CHECK(!r.cut);
    EXPECT_HEAD(d, "Houses", "house");
    EXPECT_HEAD(d, "HOUSE", "house");
    EXPECT_HEAD(d, "ran", "run");           /* the .syn */
    EXPECT_HEAD(d, "running", "running");   /* its own entry first */
    EXPECT_HEAD(d, "runs", "run");
    EXPECT_HEAD(d, "geese", "goose");
    EXPECT_HEAD(d, "mice", "mouse");
    EXPECT_HEAD(d, "children's", "child");
    EXPECT_HEAD(d, "John\xE2\x80\x99s", "John");
    EXPECT_HEAD(d, "\xEF\xAC\x81nest", "fine"); /* not "fin" */
    EXPECT_HEAD(d, "bigger", "big");
    EXPECT_HEAD(d, "stopped", "stop");
    EXPECT_HEAD(d, "stopping", "stop");
    EXPECT_HEAD(d, "carried", "carry");
    EXPECT_HEAD(d, "happily", "happy");
    EXPECT_HEAD(d, "boxes", "box");
    EXPECT_HEAD(d, "well-known", "well-known");
    EXPECT_HEAD(d, "well\xE2\x80\x90known", "well-known"); /* U+2010 hyphen, as typeset books have it */
    EXPECT_HEAD(d, "Well\xE2\x80\x91known", "well-known"); /* U+2011 non-breaking hyphen */
    /* a compound the dictionary has open, as books often hyphenate it */
    EXPECT_HEAD(d, "ice-cream", "ice cream");
    EXPECT_HEAD(d, "Ice\xE2\x80\x91" "creams", "ice cream");
    EXPECT_HEAD(d, "paris", "Paris");
    EXPECT_HEAD(d, "A", "a");
    EXPECT_HEAD(d, "caf\xC3\xA9", "caf\xC3\xA9");
    EXPECT_HEAD(d, "CAF\xC3\x89", "caf\xC3\xA9");
    /* the ligatures \xC5\x93 and \xC3\xA6 of older and British books, spelt out in the dictionary */
    EXPECT_HEAD(d, "\xC5\x93uvre", "oeuvre");
    EXPECT_HEAD(d, "\xC5\x92uvre", "oeuvre");
    EXPECT_HEAD(d, "\xC5\x93uvres", "oeuvre");
    EXPECT_HEAD(d, "Encyclop\xC3\xA6" "dia", "encyclopaedia");
    EXPECT_HEAD(d, "encyclop\xC3\xA6" "dia\xE2\x80\x99s", "encyclopaedia");
    EXPECT_HEAD(d, "ENCYCLOP\xC3\x86" "DIAS", "encyclopaedia");
    /* "saw": its own entry and the verb it's a form of */
    CHECK_EQ_INT(look(d, "saw", &r), 1);
    CHECK_EQ_STR(r.head, "saw");
    CHECK_CONTAINS(text, "a tool with a toothed blade");
    CHECK_CONTAINS(text, "\n\nsee\nverb\n1. to notice with the eyes");
    /* "leaves": both words the .syn points to, leaf first */
    CHECK_EQ_INT(look(d, "leaves", &r), 1);
    CHECK_EQ_STR(r.head, "leaf");
    CHECK_CONTAINS(text, "(also foliage)");
    CHECK_CONTAINS(text, "\n\nleave\nnoun\n1. time off from work");
    CHECK_EQ_INT(look(d, "xyzzy", &r), 0);
    CHECK_EQ_INT(look(d, "", &r), 0);
    CHECK_EQ_INT(look(d, "'", &r), 0);
    CHECK_EQ_INT(look(d, "zzzzzzzzzz", &r), 0); /* past the last entry */
    CHECK_EQ_INT(look(d, "0", &r), 0);          /* before the first */
    /* exact: no other forms */
    CHECK_EQ_INT(rd_dict_lookup_exact(d, "houses", text, sizeof text, &r, err, sizeof err), 0);
    CHECK_EQ_INT(rd_dict_lookup_exact(d, "HOUSE", text, sizeof text, &r, err, sizeof err), 1);
    CHECK_EQ_STR(r.head, "house");
    /* a small buffer: cut at a character, with "…" */
    char small[40];
    CHECK_EQ_INT(rd_dict_lookup(d, "house", small, sizeof small, &r, err, sizeof err), 1);
    CHECK(r.cut && r.len < sizeof small && strlen(small) == r.len);
    CHECK(r.len >= 3 && !strcmp(small + r.len - 3, "\xE2\x80\xA6"));
    /* every headword, by its exact form */
    char path[700];
    snprintf(path, sizeof path, "%s/words.txt", dir_of("wn"));
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    int words = 0, found = 0;
    char line[128];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        words++;
        if (rd_dict_lookup_exact(d, line, text, sizeof text, &r, err, sizeof err) == 1 && !strcmp(r.head, line)) {
            found++;
        } else {
            fprintf(stderr, "%s: \"%s\" not found\n", name, line);
        }
    }
    if (f) {
        fclose(f);
    }
    CHECK(words >= 590);
    CHECK_EQ_INT(found, words);
    rd_dict_close(d);
}

/* The same text from the dictzip, the small-chunk dictzip and the plain .dict. */
static void test_same_text(void)
{
    char err[128];
    rd_dict_t *a = rd_dict_open(dir_of("wn"), err, sizeof err);
    rd_dict_t *b = rd_dict_open(dir_of("wn_small"), err, sizeof err);
    rd_dict_t *c = rd_dict_open(dir_of("plain"), err, sizeof err);
    CHECK(a && b && c);
    if (a && b && c) {
        static char ta[4096], tb[4096], tc[4096];
        const char *words[] = {"house", "leaves", "saw", "zygote", "a", "well-known", "paris", "children"};
        for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
            rd_dict_result_t ra, rb, rc;
            int x = rd_dict_lookup(a, words[i], ta, sizeof ta, &ra, err, sizeof err);
            int y = rd_dict_lookup(b, words[i], tb, sizeof tb, &rb, err, sizeof err);
            int z = rd_dict_lookup(c, words[i], tc, sizeof tc, &rc, err, sizeof err);
            CHECK(x == y && y == z);
            CHECK_EQ_STR(ta, tb);
            CHECK_EQ_STR(ta, tc);
        }
        /* every filler entry through the small chunks (most cross a chunk boundary) */
        char path[700];
        snprintf(path, sizeof path, "%s/words.txt", dir_of("wn"));
        FILE *f = fopen(path, "r");
        char line[128];
        int diff = 0;
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = 0;
            rd_dict_result_t ra, rb;
            rd_dict_lookup_exact(a, line, ta, sizeof ta, &ra, err, sizeof err);
            rd_dict_lookup_exact(b, line, tb, sizeof tb, &rb, err, sizeof err);
            diff += strcmp(ta, tb) != 0;
        }
        if (f) {
            fclose(f);
        }
        CHECK_EQ_INT(diff, 0);
    }
    rd_dict_close(a);
    rd_dict_close(b);
    rd_dict_close(c);
}

static void copy_file(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    char buf[4096];
    size_t n;
    while (a && b && (n = fread(buf, 1, sizeof buf, a)) > 0) {
        fwrite(buf, 1, n, b);
    }
    if (a) {
        fclose(a);
    }
    if (b) {
        fclose(b);
    }
}

/* No .rdx: built on the first open and saved; the next open reads it. */
static void test_rdx(void)
{
    char work[600], from[700], to[700];
    snprintf(work, sizeof work, "%s/plain", t_work);
    t_mkdir_p(work);
    const char *ext[] = {".ifo", ".idx", ".syn", ".dict"};
    for (int i = 0; i < 4; i++) {
        snprintf(from, sizeof from, "%s/mini%s", dir_of("plain"), ext[i]);
        snprintf(to, sizeof to, "%s/mini%s", work, ext[i]);
        copy_file(from, to);
    }
    snprintf(to, sizeof to, "%s/mini.rdx", work);
    unlink(to);
    CHECK(rd_dict_needs_index(work));
    char err[128];
    rd_dict_t *d = rd_dict_open(work, err, sizeof err);
    CHECK(d && rd_dict_index_built(d));
    rd_dict_close(d);
    CHECK(access(to, F_OK) == 0);
    CHECK(!rd_dict_needs_index(work));
    CHECK(!rd_dict_needs_index("/nonexistent/dict"));
    CHECK(rd_dict_present(work));
    CHECK(!rd_dict_present("/nonexistent/dict"));
    d = rd_dict_open(work, err, sizeof err);
    CHECK(d && !rd_dict_index_built(d));
    rd_dict_result_t r;
    if (d) {
        EXPECT_HEAD(d, "geese", "goose");
    }
    rd_dict_close(d);
    /* the .idx changed under the .rdx: built again */
    FILE *f = fopen(to, "r+b");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 8, SEEK_SET);
        fputc(0x7f, f); /* the .idx size it was made for */
        fclose(f);
    }
    d = rd_dict_open(work, err, sizeof err);
    CHECK(d && rd_dict_index_built(d));
    rd_dict_close(d);
    (void)r;
}

static void test_formats(void)
{
    char err[128];
    rd_dict_result_t r;
    /* a copy, since opening saves a new .rdx */
    char work[600], from[700], to[700];
    snprintf(work, sizeof work, "%s/stale", t_work);
    t_mkdir_p(work);
    const char *ext[] = {".ifo", ".idx", ".syn", ".dict.dz", ".rdx"};
    for (int i = 0; i < 5; i++) {
        snprintf(from, sizeof from, "%s/mini%s", dir_of("stale"), ext[i]);
        snprintf(to, sizeof to, "%s/mini%s", work, ext[i]);
        copy_file(from, to);
    }
    rd_dict_t *d = rd_dict_open(work, err, sizeof err);
    CHECK(d && rd_dict_index_built(d));
    if (d) {
        EXPECT_HEAD(d, "ran", "run");
        rd_dict_close(d);
    }
    d = rd_dict_open(dir_of("html"), err, sizeof err);
    CHECK(d != NULL);
    if (d) {
        CHECK_EQ_STR(rd_dict_name(d), "Html");
        CHECK_EQ_INT(look(d, "alpha", &r), 1);
        CHECK_EQ_STR(text, "al\xC2\xB7pha noun\nthe first letter & more text\nSecond <para>\n\xE2\x80\xA2 one\n"
                           "\xE2\x80\xA2 two\n\xE2\x80\x94" "end \xE2\x98\xBA");
        CHECK_EQ_INT(look(d, "beta", &r), 1);
        CHECK_EQ_STR(text, "plain spaced text");
        rd_dict_close(d);
    }
    d = rd_dict_open(dir_of("multi"), err, sizeof err);
    CHECK(d != NULL);
    if (d) {
        CHECK_EQ_INT(look(d, "Hello", &r), 1);
        CHECK_EQ_STR(text, "/\xCB\x88h\xC9\x9bl\xC9\x99u/\na greeting\nsaid on meeting");
        rd_dict_close(d);
    }
    /* capitals beyond Latin-1 (a word that starts a sentence, or set in capitals) */
    d = rd_dict_open(dir_of("intl"), err, sizeof err);
    CHECK(d != NULL);
    if (d) {
        EXPECT_HEAD(d, "\xC5\x81\xC4\x85ka", "\xC5\x82\xC4\x85ka");             /* Łąka */
        EXPECT_HEAD(d, "\xC5\x81\xC4\x84KA", "\xC5\x82\xC4\x85ka");             /* ŁĄKA */
        EXPECT_HEAD(d, "\xD0\xA1\xD0\xBB\xD0\xBE\xD0\xB2\xD0\xBE", "\xD1\x81\xD0\xBB\xD0\xBE\xD0\xB2\xD0\xBE"); /* Слово */
        EXPECT_HEAD(d, "\xD0\xA1\xD0\x9B\xD0\x9E\xD0\x92\xD0\x9E", "\xD1\x81\xD0\xBB\xD0\xBE\xD0\xB2\xD0\xBE"); /* СЛОВО */
        EXPECT_HEAD(d, "\xD0\x81\xD0\xBB\xD0\xBA\xD0\xB0", "\xD1\x91\xD0\xBB\xD0\xBA\xD0\xB0"); /* Ёлка */
        EXPECT_HEAD(d, "\xCE\x9B\xCF\x8C\xCE\xB3\xCE\xBF\xCF\x82", "\xCE\xBB\xCF\x8C\xCE\xB3\xCE\xBF\xCF\x82"); /* Λόγος */
        EXPECT_HEAD(d, "\xCE\x9B\xCE\x8C\xCE\x93\xCE\x9F\xCE\xA3", "\xCE\xBB\xCF\x8C\xCE\xB3\xCE\xBF\xCF\x82"); /* ΛΌΓΟΣ */
        EXPECT_HEAD(d, "\xC5\x92UVRE", "\xC5\x93uvre");                         /* ŒUVRE */
        rd_dict_close(d);
    }
    d = rd_dict_open(dir_of("long"), err, sizeof err);
    CHECK(d != NULL);
    if (d) {
        CHECK_EQ_INT(look(d, "long", &r), 1);
        CHECK(r.cut && r.len < sizeof text && r.len > sizeof text - 8);
        CHECK(!strcmp(text + r.len - 3, "\xE2\x80\xA6"));
        static char big[16384];
        CHECK_EQ_INT(rd_dict_lookup(d, "long", big, sizeof big, &r, err, sizeof err), 1);
        CHECK(!r.cut);
        CHECK(r.len > 12000 && !strcmp(big + r.len - 5, "\xC3\xA9t\xC3\xA9"));
        rd_dict_close(d);
    }
    struct {
        const char *dir, *err;
    } bad[] = {
        {"unsorted", "isn't sorted"},
        {"gzip", "isn't a dictzip"},
        {"empty", "no dictionary"},
        {"no-such-folder", "no dictionary"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = 0;
        d = rd_dict_open(dir_of(bad[i].dir), err, sizeof err);
        CHECK(d == NULL);
        CHECK_CONTAINS(err, bad[i].err);
        rd_dict_close(d);
    }
    /* NULL is safe */
    CHECK_EQ_INT(rd_dict_lookup(NULL, "a", text, sizeof text, &r, err, sizeof err), 0);
    CHECK_EQ_INT(rd_dict_word_count(NULL), 0);
}

/* Timing: open (with .rdx) and a lookup, for docs/TESTING.md. */
static void test_timing(void)
{
    char err[128];
    double t0 = t_now();
    rd_dict_t *d = rd_dict_open(dir_of("wn"), err, sizeof err);
    double t1 = t_now();
    rd_dict_result_t r;
    for (int i = 0; i < 100 && d; i++) {
        look(d, i % 2 ? "leaves" : "stopped", &r);
    }
    double t2 = t_now();
    printf("dict: open %.2f ms, lookup %.3f ms\n", (t1 - t0) * 1000, (t2 - t1) * 10);
    rd_dict_close(d);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    snprintf(dicts, sizeof dicts, "%s/../dicts", t_epubs);
    test_words();
    test_wordnet("wn", false);
    test_wordnet("wn_small", false);
    test_wordnet("plain", -1); /* built on its first open (test_rdx checks that) */
    test_same_text();
    test_rdx();
    test_formats();
    test_timing();
    T_DONE();
}
