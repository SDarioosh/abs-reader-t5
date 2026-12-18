/* Positions, overall progress and epub.js CFIs (what ABS's web reader and abs-reader store as
 * ebookLocation): formats, round trips, foreign CFIs, fallbacks. */
#include <math.h>
#include <stdlib.h>

#include "testutil.h"

static rd_pos_t P(int s, int b, uint32_t o)
{
    return (rd_pos_t){s, b, o};
}

static void test_pos_strings(void)
{
    char buf[64];
    rd_pos_t p = P(3, 41, 1234), q;
    rd_pos_format(&p, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "3:41:1234");
    CHECK(rd_pos_parse(buf, &q) && q.spine == 3 && q.block == 41 && q.offset == 1234);
    CHECK(rd_pos_parse("0:0:0", &q) && q.spine == 0 && q.block == 0 && q.offset == 0);
    CHECK(!rd_pos_parse("", &q));
    CHECK(!rd_pos_parse(NULL, &q));
    CHECK(!rd_pos_parse("1:2", &q));
    CHECK(!rd_pos_parse("1:2:x", &q));
    CHECK(!rd_pos_parse("1:2:3:4", &q));
    CHECK(!rd_pos_parse("-1:2:3", &q));
    CHECK(!rd_pos_parse("1:-2:3", &q));
    CHECK(!rd_pos_parse("1:2:-3", &q));
    CHECK(!rd_pos_parse("epubcfi(/6/4!/4)", &q));
}

static void cfi_is(rd_book_t *b, const char *cfi, double progress, bool ok, int spine, int block)
{
    rd_pos_t p = P(-1, -1, 99);
    bool r = rd_book_pos_of_cfi(b, cfi, progress, &p);
    if (r != ok || (ok && (p.spine != spine || p.block != block || p.offset != 0))) {
        fprintf(stderr, "%s -> %d (%d:%d:%u), want %d (%d:%d)\n", cfi, r, p.spine, p.block, (unsigned)p.offset, ok,
                spine, block);
        t_failures++;
    }
}

static void test_cfis(rd_book_t *b)
{
    char cfi[256];
    rd_pos_t p = P(1, 4, 7);
    rd_book_cfi_of(b, &p, cfi, sizeof(cfi));
    CHECK_EQ_STR(cfi, "epubcfi(/6/4[chap01]!/4/2/10)");
    p = P(1, 16, 0);
    rd_book_cfi_of(b, &p, cfi, sizeof(cfi));
    CHECK_EQ_STR(cfi, "epubcfi(/6/4[chap01]!/4/2/28/2)");
    p = P(0, 0, 0);
    rd_book_cfi_of(b, &p, cfi, sizeof(cfi));
    CHECK_EQ_STR(cfi, "epubcfi(/6/2[cover]!/4/2/2)");
    p = P(1, 999, 0); /* clamped to the last block */
    rd_book_cfi_of(b, &p, cfi, sizeof(cfi));
    CHECK_EQ_STR(cfi, "epubcfi(/6/4[chap01]!/4/2/38)");

    /* what this device, abs-reader and the web reader write */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/10)", -1, true, 1, 4);
    cfi_is(b, "epubcfi(/6/4!/4/2/10)", -1, true, 1, 4);
    cfi_is(b, " epubcfi(/6/4[chap01]!/4/2/10) ", -1, true, 1, 4);
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/10/2/1:5)", -1, true, 1, 5);      /* text node + offset */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/20/2/1:0)", -1, true, 1, 10);     /* quote paragraph */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2[c1]/6/3:12)", -1, true, 1, 2);    /* element id assertion */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/38/2/2/1:3)", -1, true, 1, 21);   /* inside an inline <a> */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/22,/2/1:0,/4/1:3)", -1, true, 1, 11); /* range: parent <ul> */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/16)", -1, true, 1, 9);            /* <script>: next text */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/40)", -1, true, 1, 21);           /* past the end: last text */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4)", -1, true, 1, 0);                 /* body */
    cfi_is(b, "epubcfi(/6/4[chap01;s=a]!/4/2/4/1:3)", -1, true, 1, 1);     /* side bias on the id */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/4/1:3[;s=b])", -1, true, 1, 1);   /* ...and on the offset */
    cfi_is(b, "epubcfi(/6/8[chap03]!/4/2/1:0)", -1, true, 3, 0);
    /* the id assertion wins over the step when it names a spine item */
    cfi_is(b, "epubcfi(/6/2[chap02]!/4/6)", -1, true, 2, 2);
    /* ^-escaped assertion that names nothing: the step counts */
    cfi_is(b, "epubcfi(/6/4[chap^]01]!/4/2/10)", -1, true, 1, 4);
    /* web reader style CFI into a spine item this book doesn't have */
    cfi_is(b, "epubcfi(/6/14[chap05]!/4/2/10/1:120)", -1, false, 0, 0);
    /* malformed */
    cfi_is(b, "epubcfi(/6/4[chap01]!/4/2/x)", -1, false, 0, 0);
    cfi_is(b, "/6/4!/4/2", -1, false, 0, 0);
    cfi_is(b, "epubcfi(/4/4!/4)", -1, false, 0, 0);
    cfi_is(b, "epubcfi(/6/3!/4)", -1, false, 0, 0);
    cfi_is(b, "epubcfi(/6/4[chap01!/4)", -1, false, 0, 0);
    cfi_is(b, "epubcfi()", -1, false, 0, 0);
    cfi_is(b, "", -1, false, 0, 0);
    cfi_is(b, NULL, -1, false, 0, 0);
    cfi_is(b, "3", -1, false, 0, 0); /* a PDF page number */

    /* no element path, or a path from another document structure: the progress decides */
    rd_pos_t mid = P(2, 120, 0);
    double pr = rd_book_progress_of(b, &mid);
    cfi_is(b, "epubcfi(/6/6[chap02]!)", pr, true, 2, 120);
    cfi_is(b, "epubcfi(/6/6[chap02]!/8/2/1:0)", pr, true, 2, 120);
    cfi_is(b, "epubcfi(/6/6[chap02]!/8/2/1:0)", -1, true, 2, 0);
    /* progress outside the chapter is clamped into it */
    cfi_is(b, "epubcfi(/6/6[chap02]!)", 0.0, true, 2, 0);
    const rd_block_t *bl;
    int n2 = rd_book_load_chapter(b, 2, &bl);
    cfi_is(b, "epubcfi(/6/6[chap02]!)", 1.0, true, 2, n2 - 1);

    /* round trip for every block: back to that block, or to the first block with the same
     * element path (text after a nested block shares its parent's path) */
    for (int s = 0; s < rd_book_spine_count(b); s++) {
        int n = rd_book_load_chapter(b, s, &bl);
        for (int i = 0; i < n; i++) {
            /* bl stays valid: CFI calls use the book's internal chapter slot */
            rd_pos_t q = P(s, i, 3), r;
            rd_book_cfi_of(b, &q, cfi, sizeof(cfi));
            CHECK(rd_book_pos_of_cfi(b, cfi, -1, &r));
            CHECK_EQ_INT(r.spine, s);
            CHECK(r.block <= i);
            CHECK_EQ_STR(bl[r.block].cfi_path, bl[i].cfi_path);
        }
    }
}

static void test_progress(rd_book_t *b)
{
    rd_pos_t p = P(1, 0, 0);
    CHECK(rd_book_progress_of(b, &p) == 0.0); /* the cover is non-linear */
    p = P(0, 0, 0);
    CHECK(rd_book_progress_of(b, &p) == 0.0);
    rd_pos_t q = rd_book_pos_at_progress(b, 0.0);
    CHECK(q.spine == 1 && q.block == 0 && q.offset == 0);
    q = rd_book_pos_at_progress(b, 1.0);
    const rd_block_t *bl;
    int n3 = rd_book_load_chapter(b, 3, &bl);
    CHECK(q.spine == 3 && q.block == n3 - 1);
    q = rd_book_pos_at_progress(b, 7.0);
    CHECK(q.spine == 3 && q.block == n3 - 1);
    q = rd_book_pos_at_progress(b, -1);
    CHECK(q.spine == 1 && q.block == 0);
    q = rd_book_pos_at_progress(b, NAN);
    CHECK(q.spine == 1 && q.block == 0);

    /* monotonic, and pos -> progress -> pos lands on the same block (for blocks with text) */
    double last = -1;
    for (int s = 1; s < rd_book_spine_count(b); s++) {
        int n = rd_book_load_chapter(b, s, &bl);
        for (int i = 0; i < n; i++) {
            for (uint32_t off = 0; off <= bl[i].text_len; off += bl[i].text_len / 3 + 1) {
                rd_pos_t x = P(s, i, off);
                double v = rd_book_progress_of(b, &x);
                CHECK(v >= last && v >= 0 && v <= 1);
                last = v;
                if (bl[i].text_len > 0 && off < bl[i].text_len) {
                    rd_pos_t y = rd_book_pos_at_progress(b, v);
                    if (y.spine != s || y.block != i || y.offset != 0) {
                        fprintf(stderr, "%d:%d:%u -> %f -> %d:%d:%u\n", s, i, (unsigned)off, v, y.spine, y.block,
                                (unsigned)y.offset);
                        t_failures++;
                    }
                }
            }
        }
    }
    /* the sizes add up */
    uint32_t total = 0;
    for (int s = 0; s < rd_book_spine_count(b); s++) {
        total += rd_book_spine_size(b, s);
    }
    p = P(2, 0, 0);
    double v = rd_book_progress_of(b, &p);
    CHECK(fabs(v - (double)rd_book_spine_size(b, 1) / total) < 1e-9);
    /* past the end of a block: clamped to the block's end */
    p = P(2, 0, 1000000);
    rd_pos_t p2 = P(2, 1, 0);
    CHECK(fabs(rd_book_progress_of(b, &p) - rd_book_progress_of(b, &p2)) < 1e-9);
}

/* A book without TOC entries or idrefs that pass the CFI id pattern still gets CFIs. */
static void test_ncx_cfi(void)
{
    char dir[512], cfi[256];
    rd_book_t *b = t_open("ncx.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    rd_pos_t p = P(0, 3, 0), r;
    rd_book_cfi_of(b, &p, cfi, sizeof(cfi));
    CHECK_EQ_STR(cfi, "epubcfi(/6/2[c1]!/2/4/2/2/2/2)");
    CHECK(rd_book_pos_of_cfi(b, cfi, -1, &r) && r.spine == 0 && r.block == 3);
    p = P(1, 0, 0); /* empty chapter */
    rd_book_cfi_of(b, &p, cfi, sizeof(cfi));
    CHECK_EQ_STR(cfi, "epubcfi(/6/4[gone]!/4)");
    CHECK(rd_book_pos_of_cfi(b, cfi, 0.5, &r) && r.spine == 1 && r.block == 0);
    rd_book_close(b);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_pos_strings();
    char dir[512];
    rd_book_t *b = t_open("basic.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (b) {
        test_cfis(b);
        test_progress(b);
        rd_book_close(b);
    }
    test_ncx_cfi();
    T_DONE();
}
