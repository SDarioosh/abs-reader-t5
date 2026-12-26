/* EPUB -> cache conversion: metadata, spine, blocks (kind, text, style runs, flags, epub.js
 * element paths), TOC mapping, pictures, broken and DRM books, cache validity. */
#include <dirent.h>
#include <stdlib.h>
#include <unistd.h>

#include "rd_cover.h"
#include "testutil.h"

/* The style of the byte at `at` in block b. */
static uint8_t style_at(const rd_block_t *b, uint32_t at)
{
    uint8_t s = 0;
    for (int i = 0; i < b->nruns && b->runs[i].start <= at; i++) {
        s = b->runs[i].style;
    }
    return s;
}

/* Style of the first occurrence of `word` in block b, or 0xFF if missing. */
static uint8_t style_of(const rd_block_t *b, const char *word)
{
    const char *p = strstr(b->text, word);
    return p ? style_at(b, (uint32_t)(p - b->text)) : 0xFF;
}

static void check_block(const rd_block_t *bl, int n, int i, int kind, const char *text, const char *path)
{
    if (i >= n) {
        fprintf(stderr, "block %d missing (have %d)\n", i, n);
        t_failures++;
        return;
    }
    const rd_block_t *b = &bl[i];
    if (b->kind != kind || strcmp(b->text, text) != 0 || strcmp(b->cfi_path, path) != 0) {
        fprintf(stderr, "block %d: kind %d text \"%s\" path %s; want kind %d \"%s\" %s\n", i, b->kind, b->text,
                b->cfi_path, kind, text, path);
        t_failures++;
    }
    CHECK(b->text_len == strlen(b->text));
    CHECK(b->nruns >= 1 && b->runs[0].start == 0);
    for (int r = 1; r < b->nruns; r++) {
        CHECK(b->runs[r].start > b->runs[r - 1].start && b->runs[r].start < b->text_len);
        CHECK(b->runs[r].style != b->runs[r - 1].style);
    }
}

static void test_basic(void)
{
    char dir[512];
    rd_book_t *b = t_open("basic.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    CHECK(rd_book_cache_ok(dir));
    CHECK_EQ_STR(rd_book_title(b), "The Lantern Keeper");
    CHECK_EQ_STR(rd_book_author(b), "Ada Testwriter");
    CHECK_EQ_INT(rd_book_spine_count(b), 4);
    CHECK_EQ_STR(rd_book_spine_idref(b, 0), "cover");
    CHECK_EQ_STR(rd_book_spine_idref(b, 1), "chap01");
    CHECK_EQ_STR(rd_book_spine_idref(b, 3), "chap03");
    CHECK_EQ_INT(rd_book_spine_size(b, 0), 0); /* linear="no" */
    CHECK(rd_book_spine_size(b, 1) > 500);
    CHECK(rd_book_spine_size(b, 2) > 50000);

    /* the non-linear cover is still converted (a TOC or CFI may point at it) */
    const rd_block_t *bl;
    int n = rd_book_load_chapter(b, 0, &bl);
    CHECK_EQ_INT(n, 1);
    check_block(bl, n, 0, RD_BLK_IMAGE, "[image: Cover]", "/4/2/2");

    n = rd_book_load_chapter(b, 1, &bl);
    CHECK_EQ_INT(n, 22);
    check_block(bl, n, 0, RD_BLK_H1, "Chapter One", "/4/2/2");
    CHECK(bl[0].flags & RD_BLKF_NO_INDENT);
    check_block(bl, n, 1, RD_BLK_PARA, "The first paragraph of the first chapter, short and plain.", "/4/2/4");
    CHECK(bl[1].flags & RD_BLKF_NO_INDENT); /* after a heading */
    check_block(bl, n, 2, RD_BLK_PARA,
                "Second paragraph with bold words, italic words and emphasis mixed, E = mc2 and H2O.", "/4/2/6");
    CHECK(!(bl[2].flags & RD_BLKF_NO_INDENT));
    CHECK_EQ_INT(style_of(&bl[2], "Second"), 0);
    CHECK_EQ_INT(style_of(&bl[2], "bold words"), RD_STYLE_BOLD);
    CHECK_EQ_INT(style_of(&bl[2], "italic words"), RD_STYLE_ITALIC);
    CHECK_EQ_INT(style_of(&bl[2], "emphasis"), RD_STYLE_ITALIC);
    CHECK_EQ_INT(style_of(&bl[2], "mixed"), RD_STYLE_ITALIC | RD_STYLE_BOLD);
    CHECK_EQ_INT(style_of(&bl[2], "2 and"), RD_STYLE_SUP);
    CHECK_EQ_INT(style_of(&bl[2], "2O"), RD_STYLE_SUB);
    CHECK_EQ_INT(style_of(&bl[2], "O."), 0);
    check_block(bl, n, 3, RD_BLK_PARA, "A centred line", "/4/2/8");
    CHECK(bl[3].flags & RD_BLKF_CENTER);
    check_block(bl, n, 4, RD_BLK_PARA, "Direct text in a div", "/4/2/10");
    check_block(bl, n, 5, RD_BLK_PARA, "inner div text", "/4/2/10/2");
    check_block(bl, n, 6, RD_BLK_PARA, "tail text after the inner div", "/4/2/10");
    check_block(bl, n, 7, RD_BLK_PARA, "Line one\nLine two\n\nLine after a gap", "/4/2/12");
    check_block(bl, n, 8, RD_BLK_PARA, "Some <raw> CDATA text", "/4/2/14");
    /* /4/2/16 is the <script>: counted as an element, no text */
    check_block(bl, n, 9, RD_BLK_H2, "Second Section", "/4/2/18");
    check_block(bl, n, 10, RD_BLK_QUOTE, "A quoted paragraph, wise and short.", "/4/2/20/2");
    CHECK_EQ_INT(bl[10].depth, 1);
    check_block(bl, n, 11, RD_BLK_LIST_ITEM, "\xE2\x80\xA2\xC2\xA0" "Apple", "/4/2/22/2");
    CHECK_EQ_INT(bl[11].depth, 1);
    check_block(bl, n, 12, RD_BLK_LIST_ITEM, "\xE2\x80\xA2\xC2\xA0Pear", "/4/2/22/4");
    check_block(bl, n, 13, RD_BLK_LIST_ITEM, "3.\xC2\xA0Third item", "/4/2/24/2");
    check_block(bl, n, 14, RD_BLK_LIST_ITEM, "4.\xC2\xA0" "Fourth item in a paragraph", "/4/2/24/4/2");
    check_block(bl, n, 15, RD_BLK_HR, "", "/4/2/26");
    check_block(bl, n, 16, RD_BLK_IMAGE, "[image: A small picture]", "/4/2/28/2");
    check_block(bl, n, 17, RD_BLK_PRE, "  code line one\n    code line two", "/4/2/30");
    check_block(bl, n, 18, RD_BLK_PARA,
                "Entities: caf\xC3\xA9 \xE2\x80\x94 it\xE2\x80\x99s \xE2\x80\xA6 & <tag> a\xC2\xA0" "b &unknown; end",
                "/4/2/32");
    CHECK(strstr(bl[19].text, "extra\xC2\xADordinary") != NULL); /* soft hyphens kept */
    CHECK_EQ_STR(bl[19].cfi_path, "/4/2/34");
    CHECK(strncmp(bl[20].text, "Long: Pneumono", 14) == 0);
    check_block(bl, n, 21, RD_BLK_PARA, "Inline link text", "/4/2/38");

    /* TOC: nav (not NCX, not the landmarks nav); an entry without a link is skipped */
    const rd_toc_entry_t *toc;
    int nt = rd_book_toc(b, &toc);
    CHECK_EQ_INT(nt, 5);
    if (nt == 5) {
        CHECK_EQ_STR(toc[0].title, "Chapter One");
        CHECK_EQ_INT(toc[0].spine_index, 1);
        CHECK_EQ_INT(toc[0].block, 0);
        CHECK_EQ_INT(toc[0].level, 0);
        CHECK_EQ_STR(toc[1].title, "Second Section");
        CHECK_EQ_INT(toc[1].spine_index, 1);
        CHECK_EQ_INT(toc[1].block, 9);
        CHECK_EQ_INT(toc[1].level, 1);
        CHECK_EQ_STR(toc[2].title, "An anchor");
        CHECK_EQ_INT(toc[2].block, 21); /* id on an inline <a> inside the last paragraph */
        CHECK_EQ_STR(toc[3].title, "A Long Chapter");
        CHECK_EQ_INT(toc[3].spine_index, 2);
        CHECK_EQ_STR(toc[4].title, "Chapter Three & Last");
        CHECK_EQ_INT(toc[4].spine_index, 3);
        CHECK_EQ_INT(toc[4].level, 1);
    }
    /* the data-descriptor entry (ch3) */
    n = rd_book_load_chapter(b, 3, &bl);
    CHECK_EQ_INT(n, 7);
    check_block(bl, n, 0, RD_BLK_H1, "Chapter Three", "/4/2");
    rd_book_close(b);
}

static void test_ncx(void)
{
    char dir[512];
    rd_book_t *b = t_open("ncx.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    CHECK_EQ_STR(rd_book_title(b), "Old Style");
    CHECK_EQ_STR(rd_book_author(b), "First Author, Second Author");
    CHECK_EQ_INT(rd_book_spine_count(b), 3);
    CHECK_EQ_INT(rd_book_spine_size(b, 1), 0); /* missing file: empty chapter */
    CHECK_EQ_INT(rd_book_spine_size(b, 2), 0); /* linear="no" */
    const rd_block_t *bl;
    int n = rd_book_load_chapter(b, 0, &bl);
    CHECK_EQ_INT(n, 6);
    /* no <head>: <body> is /2; unclosed <P>s nest (XML rules, as epub.js parses XHTML) */
    check_block(bl, n, 0, RD_BLK_H1, "Opening", "/2/2");
    check_block(bl, n, 1, RD_BLK_PARA, "An unclosed paragraph with \xC3\xA9t\xC3\xA9 and \xE2\x80\x9Cquotes\xE2\x80\x9D",
                "/2/4");
    check_block(bl, n, 2, RD_BLK_PARA, "Another one \xE2\x80\x94 also unclosed, with a stray end tag", "/2/4/2");
    check_block(bl, n, 3, RD_BLK_PARA, "Deeply nested text", "/2/4/2/2/2/2");
    check_block(bl, n, 4, RD_BLK_PARA, "Text with lots of white space and tabs", "/2/4/2/4");
    check_block(bl, n, 5, RD_BLK_PARA,
                "\xE2\x80\x93 a cp1252 dash via a numeric reference, and a raw \xE2\x80\x93 byte", "/2/4/2/6");
    CHECK_EQ_INT(rd_book_load_chapter(b, 1, &bl), 0);
    CHECK_EQ_INT(rd_book_load_chapter(b, 2, &bl), 2);
    CHECK_EQ_INT(rd_book_load_chapter(b, 3, &bl), -1);

    const rd_toc_entry_t *toc;
    int nt = rd_book_toc(b, &toc);
    CHECK_EQ_INT(nt, 3); /* the entry for a file that isn't in the spine is dropped */
    if (nt == 3) {
        CHECK_EQ_STR(toc[0].title, "Opening");
        CHECK_EQ_INT(toc[0].level, 0);
        CHECK_EQ_STR(toc[1].title, "Inside the Opening");
        CHECK_EQ_INT(toc[1].spine_index, 0);
        CHECK_EQ_INT(toc[1].block, 4);
        CHECK_EQ_INT(toc[1].level, 1);
        CHECK_EQ_STR(toc[2].title, "Notes");
        CHECK_EQ_INT(toc[2].spine_index, 2);
    }
    rd_book_close(b);
}

/* ---- TOC entries inside chapters (toc.epub, tools/make_test_epubs.py) ------------------------- */

/* The TOC entry titled `title`, or NULL. */
static const rd_toc_entry_t *toc_entry(rd_book_t *b, const char *title)
{
    const rd_toc_entry_t *toc;
    const int nt = rd_book_toc(b, &toc);
    for (int i = 0; i < nt; i++) {
        if (strcmp(toc[i].title, title) == 0) {
            return &toc[i];
        }
    }
    fprintf(stderr, "no TOC entry \"%s\"\n", title);
    t_failures++;
    return NULL;
}

/* The text of the block a TOC entry lands on ("" if it is out of range). */
static const char *toc_text(rd_book_t *b, const rd_toc_entry_t *e)
{
    const rd_block_t *bl;
    const int n = e ? rd_book_load_chapter(b, e->spine_index, &bl) : -1;
    return e && e->block >= 0 && e->block < n ? bl[e->block].text : "";
}

/* One file with 90 sections in the TOC: every entry finds its own heading, not only the first
 * few dozen (the rest used to open the chapter at its start). */
static void test_toc_many(void)
{
    char dir[512];
    rd_book_t *b = t_open("toc.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    int wrong = 0;
    for (int i = 0; i < 90; i++) {
        char title[32];
        snprintf(title, sizeof(title), "Milestone %d", i);
        const rd_toc_entry_t *e = toc_entry(b, title);
        CHECK(e && e->spine_index == 0);
        if (strcmp(toc_text(b, e), title) != 0) {
            if (!wrong++) {
                fprintf(stderr, "\"%s\" lands on \"%s\"\n", title, toc_text(b, e));
            }
        }
    }
    CHECK_EQ_INT(wrong, 0);
    rd_book_close(b);
}

static void test_toc_after_div_text(void)
{
    char dir[512];
    rd_book_t *b = t_open("toc.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    /* the heading's id is seen while the div's text is still being collected: the entry
     * is the heading, not the text before it */
    const rd_toc_entry_t *e = toc_entry(b, "The Second Part");
    CHECK(e && e->spine_index == 1);
    CHECK_EQ_STR(toc_text(b, e), "The Second Part");
    CHECK_EQ_STR(toc_text(b, toc_entry(b, "Div")), "A note written straight into the div.");
    rd_book_close(b);
}

/* A damaged chapter, then one over 4 MB: the big one still keeps its first part (it used to
 * be left empty, judged by the first damaged chapter's reason). */
static void test_bad_then_huge(void)
{
    char dir[512], err[160];
    CHECK_EQ_INT(t_convert("bad-then-huge.epub", dir, sizeof(dir), err, sizeof(err)), 0);
    CHECK_CONTAINS(err, "2 chapters left empty or cut short");
    rd_book_t *b = rd_book_open(dir);
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    const rd_block_t *bl;
    CHECK_EQ_INT(rd_book_load_chapter(b, 0, &bl), 0); /* damaged: empty */
    const int n = rd_book_load_chapter(b, 1, &bl);
    CHECK(n > 1000 && n < 80001);
    if (n > 1) {
        CHECK_EQ_STR(bl[0].text, "Chapter 2 text.");
        CHECK_CONTAINS(bl[n - 1].text, "far too big.");
    }
    CHECK_EQ_INT(rd_book_load_chapter(b, 2, &bl), 1);
    rd_book_close(b);
}

static void test_unclosed_head(void)
{
    char dir[512];
    rd_book_t *b = t_open("toc.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    /* <head> never closed (HTML lets the end tag out): <body> still starts the text, as an
     * HTML parser reads it (a sibling of <head>, so /4) */
    const rd_block_t *bl;
    const int n = rd_book_load_chapter(b, 2, &bl);
    CHECK_EQ_INT(n, 1);
    if (n == 1) {
        check_block(bl, n, 0, RD_BLK_PARA, "Text after a head that is never closed.", "/4/2");
    }
    CHECK(rd_book_spine_size(b, 2) > 0);
    rd_book_close(b);
}

static void test_toc_percent_fragment(void)
{
    char dir[512];
    rd_book_t *b = t_open("toc.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    /* href="many.xhtml#caf%C3%A9" is the element with id="café" */
    CHECK_EQ_STR(toc_text(b, toc_entry(b, "The Caf\xC3\xA9")), "The Caf\xC3\xA9");
    rd_book_close(b);
}

static void expect_error(const char *name, const char *want)
{
    char dir[512], err[128] = "";
    int r = t_convert(name, dir, sizeof(dir), err, sizeof(err));
    CHECK_EQ_INT(r, -1);
    if (!strstr(err, want)) {
        fprintf(stderr, "%s: error \"%s\", want \"%s\"\n", name, err, want);
        t_failures++;
    }
    CHECK(!rd_book_cache_ok(dir));
    CHECK(rd_book_open(dir) == NULL);
}

static bool cancel_at_2(int done, int total, void *arg)
{
    (void)total;
    (*(int *)arg)++;
    return done < 2;
}

static bool count_progress(int done, int total, void *arg)
{
    int *v = arg;
    CHECK(done >= 0 && done <= total && total == 4);
    CHECK(done >= v[0]);
    v[0] = done;
    v[1]++;
    return true;
}

/* stops at the second call: the first comes before the only chapter, the second from inside it */
static bool cancel_in_chapter(int done, int total, void *arg)
{
    (void)done;
    (void)total;
    return ++*(int *)arg < 2;
}

static void test_errors_and_cache(void)
{
    expect_error("drm.epub", "DRM-protected");
    expect_error("encrypted-entry.epub", "DRM-protected");
    expect_error("malformed.epub", "not an EPUB");
    expect_error("truncated.epub", "not an EPUB");
    expect_error("badcrc.epub", "corrupt");
    expect_error("does-not-exist.epub", "can't open");

    char dir[512], err[128];
    /* one damaged or oversized chapter is left empty; the rest of the book still reads */
    const char *partial[2][2] = {{"one-bad-chapter.epub", "corrupt"}, {"one-huge-chapter.epub", "too large"}};
    for (int k = 0; k < 2; k++) {
        CHECK_EQ_INT(t_convert(partial[k][0], dir, sizeof(dir), err, sizeof(err)), 0);
        CHECK_CONTAINS(err, "1 chapter left empty or cut short");
        CHECK_CONTAINS(err, partial[k][1]);
        rd_book_t *pb = rd_book_open(dir);
        CHECK(pb != NULL);
        if (pb) {
            const rd_block_t *bl;
            CHECK_EQ_INT(rd_book_load_chapter(pb, 0, &bl), 1);
            CHECK_EQ_STR(bl[0].text, "Chapter 1 text.");
            if (k == 0) {
                CHECK_EQ_INT(rd_book_load_chapter(pb, 1, &bl), 0); /* damaged: empty */
            } else {
                /* too big: its first part, up to a whole paragraph */
                const int n = rd_book_load_chapter(pb, 1, &bl);
                CHECK(n > 1000 && n < 80001);
                if (n > 1) {
                    CHECK_EQ_STR(bl[0].text, "Chapter 2 text.");
                    CHECK_CONTAINS(bl[n - 1].text, "far too big.");
                }
            }
            CHECK_EQ_INT(rd_book_load_chapter(pb, 2, &bl), 1);
            CHECK_EQ_STR(bl[0].text, "Chapter 3 text.");
            rd_book_close(pb);
        }
    }
    CHECK_EQ_INT(t_convert("fontobf.epub", dir, sizeof(dir), err, sizeof(err)), 0); /* obfuscated font: fine */
    CHECK_EQ_STR(err, "");
    CHECK_EQ_INT(t_convert("nocontainer.epub", dir, sizeof(dir), err, sizeof(err)), 0);
    rd_book_t *b = rd_book_open(dir);
    CHECK(b && strcmp(rd_book_title(b), "Small") == 0);
    rd_book_close(b);

    /* cancel half way: no book.idx, so the cache isn't valid */
    char epub[600];
    snprintf(epub, sizeof(epub), "%s/basic.epub", t_epubs);
    snprintf(dir, sizeof(dir), "%s/cancel.cache", t_work);
    int calls = 0;
    CHECK_EQ_INT(rd_book_convert(epub, dir, cancel_at_2, &calls, err, sizeof(err)), -1);
    CHECK_EQ_STR(err, "cancelled");
    CHECK_EQ_INT(calls, 4); /* before each chapter, and before decoding the cover chapter's picture */
    CHECK(!rd_book_cache_ok(dir));
    /* a cancel lands inside one long chapter too, not only between chapters */
    snprintf(epub, sizeof(epub), "%s/big-chapter.epub", t_epubs);
    snprintf(dir, sizeof(dir), "%s/big.cache", t_work);
    calls = 0;
    CHECK_EQ_INT(rd_book_convert(epub, dir, cancel_in_chapter, &calls, err, sizeof(err)), -1);
    CHECK_EQ_STR(err, "cancelled");
    CHECK_EQ_INT(calls, 2);
    CHECK(!rd_book_cache_ok(dir));
    CHECK_EQ_INT(rd_book_convert(epub, dir, NULL, NULL, err, sizeof(err)), 0);
    CHECK(rd_book_cache_ok(dir));
    snprintf(epub, sizeof(epub), "%s/basic.epub", t_epubs);
    snprintf(dir, sizeof(dir), "%s/cancel.cache", t_work);

    /* converting again over the half cache works, progress counts up to total */
    int prog[2] = {0, 0};
    CHECK_EQ_INT(rd_book_convert(epub, dir, count_progress, prog, err, sizeof(err)), 0);
    CHECK_EQ_INT(prog[0], 4);
    CHECK_EQ_INT(prog[1], 6); /* 4 chapters, the picture, the end */
    CHECK(rd_book_cache_ok(dir));
    /* and over a complete one */
    CHECK_EQ_INT(rd_book_convert(epub, dir, NULL, NULL, err, sizeof(err)), 0);
    CHECK(rd_book_cache_ok(dir));

    /* a truncated book.idx or chapter file is detected */
    char idx[700];
    snprintf(idx, sizeof(idx), "%s/book.idx", dir);
    FILE *f = fopen(idx, "r+b");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fclose(f);
        CHECK(truncate(idx, len - 3) == 0);
        CHECK(!rd_book_cache_ok(dir));
        CHECK(rd_book_open(dir) == NULL);
    }
    CHECK_EQ_INT(rd_book_convert(epub, dir, NULL, NULL, err, sizeof(err)), 0);
    char ch[700];
    snprintf(ch, sizeof(ch), "%s/ch0001.blk", dir);
    CHECK(truncate(ch, 100) == 0);
    b = rd_book_open(dir);
    CHECK(b != NULL);
    const rd_block_t *bl;
    CHECK_EQ_INT(rd_book_load_chapter(b, 1, &bl), -1);
    CHECK_EQ_INT(rd_book_load_chapter(b, 2, &bl) > 0, 1);
    rd_book_close(b);
}

/* ---- pictures (images.epub, tools/make_test_epubs.py) ---------------------------------------- */

static const rd_block_t *find_text(const rd_block_t *bl, int n, const char *text)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(bl[i].text, text) == 0) {
            return &bl[i];
        }
    }
    fprintf(stderr, "no block \"%s\"\n", text);
    t_failures++;
    return NULL;
}

/* A picture block decoded into the cache at the expected stored size; returns its id. */
static int check_picture(const char *dir, const rd_block_t *b, int w, int h)
{
    if (!b) {
        return -1;
    }
    CHECK_EQ_INT(b->kind, RD_BLK_IMAGE);
    if (b->image < 0) {
        fprintf(stderr, "\"%s\": no picture (%d)\n", b->text, (int)b->image);
        t_failures++;
        return -1;
    }
    CHECK_EQ_INT(b->img_w, w);
    CHECK_EQ_INT(b->img_h, h);
    char path[700];
    snprintf(path, sizeof(path), "%s/img%04d.rdc", dir, (int)b->image);
    rd_cover_img_t img;
    CHECK_EQ_INT(rd_cover_load(path, &img), 0);
    CHECK_EQ_INT(img.w, w);
    CHECK_EQ_INT(img.h, h);
    rd_cover_free(&img);
    return (int)b->image;
}

static void check_text_only(const rd_block_t *b)
{
    if (b) {
        CHECK_EQ_INT(b->kind, RD_BLK_IMAGE);
        CHECK_EQ_INT(b->image, RD_IMG_NONE);
    }
}

/* Mean grey (0..15) of a rectangle of a stored picture. */
static double mean_grey(const char *dir, int id, int x0, int y0, int w, int h)
{
    char path[700];
    snprintf(path, sizeof(path), "%s/img%04d.rdc", dir, id);
    rd_cover_img_t img;
    if (rd_cover_load(path, &img) != 0) {
        return -1;
    }
    long sum = 0;
    for (int y = y0; y < y0 + h; y++) {
        for (int x = x0; x < x0 + w; x++) {
            sum += rd_cover_get(&img, x, y);
        }
    }
    rd_cover_free(&img);
    return (double)sum / (w * h);
}

static int count_rdc(const char *dir)
{
    int n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *de; d && (de = readdir(d)) != NULL;) {
        size_t l = strlen(de->d_name);
        n += strncmp(de->d_name, "img", 3) == 0 && l > 4 && strcmp(de->d_name + l - 4, ".rdc") == 0;
    }
    if (d) {
        closedir(d);
    }
    return n;
}

static void test_images(void)
{
    char dir[512], err[160] = "x";
    double t0 = t_now();
    CHECK_EQ_INT(t_convert("images.epub", dir, sizeof(dir), err, sizeof(err)), 0);
    printf("images.epub: converted in %.0f ms (host, ASan)\n", (t_now() - t0) * 1000);
    CHECK_EQ_STR(err, ""); /* pictures that can't be shown are no damage to report */
    rd_book_t *b = rd_book_open(dir);
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    const rd_block_t *bl;
    /* a cover in an <svg><image xlink:href> wrapper; the box is 508 x 904, at most twice the
     * picture's own size */
    int n = rd_book_load_chapter(b, 0, &bl);
    CHECK_EQ_INT(n, 1);
    check_block(bl, n, 0, RD_BLK_IMAGE, "[image]", "/4/2/2");
    check_picture(dir, &bl[0], 508, 762);

    n = rd_book_load_chapter(b, 1, &bl);
    const int photo = check_picture(dir, find_text(bl, n, "[image: Harbour at dusk]"), 508, 381);
    check_picture(dir, find_text(bl, n, "[image: A small sketch]"), 240, 180);       /* grey JPEG, 2x */
    const int pal = check_picture(dir, find_text(bl, n, "[image: Palette squares]"), 400, 300);
    const int alpha = check_picture(dir, find_text(bl, n, "[image: A soft disc]"), 320, 320);
    check_picture(dir, find_text(bl, n, "[image: Sixteen-bit grey]"), 200, 600);
    check_picture(dir, find_text(bl, n, "[image: RGB 16]"), 180, 120);
    check_picture(dir, find_text(bl, n, "[image: An oval]"), 480, 240);
    check_picture(dir, find_text(bl, n, "[image: Four-bit palette]"), 128, 128);
    /* the grey + alpha picture has no alt text; the spacer pixel takes no room */
    int ga = 0, hidden = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(bl[i].text, "[image]") == 0) {
            if (bl[i].image == RD_IMG_HIDDEN) {
                hidden++;
            } else {
                check_picture(dir, &bl[i], 240, 160);
                ga++;
            }
        }
    }
    CHECK_EQ_INT(ga, 1);
    CHECK_EQ_INT(hidden, 1);
    /* text around an inline picture goes on in blocks of its own */
    CHECK(find_text(bl, n, "A sketch inline") != NULL);
    CHECK(find_text(bl, n, "in the middle of a sentence.") != NULL);
    /* transparency is white: the palette's last colour and the disc's corners */
    if (pal >= 0 && alpha >= 0) {
        CHECK(mean_grey(dir, alpha, 0, 0, 20, 20) > 14.9);
        CHECK(mean_grey(dir, alpha, 140, 140, 20, 20) < 14);
        /* palette index 15 (transparent) is at square (x/20 + y/15) % 16 == 15: x 0..19, y 225 */
        CHECK(mean_grey(dir, pal, 0, 0, 40, 30) < 12);
    }

    n = rd_book_load_chapter(b, 2, &bl); /* a chapter that is one plate */
    CHECK_EQ_INT(n, 1);
    check_picture(dir, &bl[0], 480, 720);

    n = rd_book_load_chapter(b, 3, &bl); /* ../../Images/ from Text/part/ */
    check_picture(dir, find_text(bl, n, "[image: Interlaced rings]"), 260, 194);
    const int big = check_picture(dir, find_text(bl, n, "[image: A big chequerboard]"), 508, 677);
    check_picture(dir, find_text(bl, n, "[image: A very tall strip]"), 45, 904);
    check_text_only(find_text(bl, n, "[image: Cut short]"));
    check_text_only(find_text(bl, n, "[image: Cut short too]"));
    check_text_only(find_text(bl, n, "[image: Too many pixels]"));
    check_text_only(find_text(bl, n, "[image: Too wide]"));
    check_text_only(find_text(bl, n, "[image: Not in the book]"));
    check_text_only(find_text(bl, n, "[image: A GIF]"));
    check_text_only(find_text(bl, n, "[image: On the web]"));
    check_text_only(find_text(bl, n, "[image]")); /* an SVG drawing */
    /* the same picture twice is decoded and stored once */
    const rd_block_t *again = find_text(bl, n, "[image: Harbour again]");
    CHECK(again && again->image == photo && photo >= 0);
    if (big >= 0) {
        /* reduced, not lost: the chequerboard's 100 px squares are still dark and light */
        const double sq = 508.0 / 24;
        CHECK(mean_grey(dir, big, 2, 2, (int)sq - 4, (int)sq - 4) < 3);
        CHECK(mean_grey(dir, big, (int)sq + 2, 2, (int)sq - 4, (int)sq - 4) > 12);
    }
    /* 14 pictures: the cover, 9 in chapter 1, the plate, 3 in chapter 2 (the photo again is
     * chapter 1's) */
    CHECK_EQ_INT(count_rdc(dir), 14);
    rd_book_close(b);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_basic();
    test_ncx();
    test_images();
    test_errors_and_cache();
    test_toc_many();
    test_toc_after_div_text();
    test_bad_then_huge();
    test_unclosed_head();
    test_toc_percent_fragment();
    T_DONE();
}
