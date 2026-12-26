/* Pagination invariants: every byte of text is on exactly one page, in order; page starts are
 * line starts; a position keeps its place across settings changes; page tables reload from
 * the cache unchanged; pages stay inside the text area; pictures are placed whole, fitted
 * and centred. Also times the layout and drawing a page with a picture. */
#include <stdlib.h>
#include <unistd.h>

#include "epdiy.h"
#include "rd_layout_internal.h"
#include "testutil.h"

typedef struct {
    const rd_block_t *bl;
    int nblocks;
    int block;
    uint32_t off;
    int lines;
    bool bad;
    int max_y;
} cover_t;

static bool skippable(const rd_block_t *b, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to;) {
        unsigned char c = (unsigned char)b->text[i];
        if (c == ' ' || c == '\n') {
            i++;
        } else if (c == 0xC2 && (unsigned char)b->text[i + 1] == 0xAD) {
            i += 2; /* soft hyphen */
        } else if (c == 0xE2 && (unsigned char)b->text[i + 1] == 0x80 && (unsigned char)b->text[i + 2] == 0x8B) {
            i += 3; /* zero-width space */
        } else {
            return false;
        }
    }
    return true;
}

static void on_line(int block, uint32_t start, uint32_t end, uint32_t next, int y, void *arg)
{
    cover_t *c = arg;
    c->lines++;
    if (y > c->max_y) {
        c->max_y = y;
    }
    if (c->bad) {
        return;
    }
    if (block != c->block || start != c->off || end < start || next < end || next > c->bl[block].text_len ||
        !skippable(&c->bl[block], end, next)) {
        fprintf(stderr, "line %d:[%u,%u)->%u, expected start %d:%u\n", block, (unsigned)start, (unsigned)end,
                (unsigned)next, c->block, (unsigned)c->off);
        c->bad = true;
        return;
    }
    c->off = next;
    /* the block is done: on to the next (blocks without text have one line) */
    if (next >= c->bl[block].text_len) {
        c->block++;
        c->off = 0;
    }
}

static void check_chapter(rd_book_t *b, int spine, const rd_layout_settings_t *s, const char *what)
{
    rd_page_geom_t g = t_geom();
    rd_chapter_pages_t pages;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, spine, s, &g, &pages), 0);
    const rd_block_t *bl;
    int n = rd_book_load_chapter(b, spine, &bl);
    CHECK(pages.npages >= 1);
    if (pages.npages < 1 || n < 0) {
        return;
    }
    CHECK(pages.starts[0].spine == spine && pages.starts[0].block == 0 && pages.starts[0].offset == 0);
    for (int i = 1; i < pages.npages; i++) {
        const rd_pos_t *a = &pages.starts[i - 1], *c = &pages.starts[i];
        CHECK(c->block > a->block || (c->block == a->block && c->offset > a->offset));
        CHECK(c->block < n && c->offset < (bl[c->block].text_len ? bl[c->block].text_len : 1));
        CHECK(rd_layout_page_of(&pages, c) == i);
    }
    cover_t cov = {.bl = bl, .nblocks = n};
    for (int p = 0; p < pages.npages; p++) {
        /* each page starts exactly where the previous one stopped */
        if (cov.block != pages.starts[p].block || cov.off != pages.starts[p].offset) {
            fprintf(stderr, "%s spine %d page %d starts at %d:%u, text continues at %d:%u\n", what, spine, p,
                    pages.starts[p].block, (unsigned)pages.starts[p].offset, cov.block, (unsigned)cov.off);
            t_failures++;
            break;
        }
        int before = cov.lines;
        CHECK_EQ_INT(rd_layout_walk(b, &pages, spine, p, s, &g, NULL, NULL, on_line, &cov), 0);
        CHECK(cov.lines > before || n == 0);
    }
    if (cov.bad || cov.block != n) {
        fprintf(stderr, "%s spine %d: text covered up to block %d of %d\n", what, spine, cov.block, n);
        t_failures++;
    }
    rd_layout_pages_free(&pages);
}

static rd_layout_settings_t settings(int family, int size, int spacing, int margin, bool justify, bool para, bool hyph)
{
    return (rd_layout_settings_t){(uint8_t)family, (uint8_t)size, (uint8_t)spacing, (uint8_t)margin, justify, para,
                                  hyph};
}

static void test_invariants(rd_book_t *b, const char *name)
{
    rd_layout_settings_t list[] = {
        settings(0, 0, 100, 0, true, false, true),  settings(0, 2, 130, 1, true, false, false),
        settings(0, 4, 175, 2, false, true, true),  settings(1, 1, 115, 0, false, false, false),
        settings(1, 3, 150, 1, true, true, true),   settings(1, 4, 100, 2, true, false, true),
        settings(0, 2, 130, 1, true, false, true),  settings(1, 4, 175, 2, false, false, true),
    };
    char what[64];
    for (size_t k = 0; k < sizeof(list) / sizeof(list[0]); k++) {
        snprintf(what, sizeof(what), "%s/settings %zu", name, k);
        for (int s = 0; s < rd_book_spine_count(b); s++) {
            check_chapter(b, s, &list[k], what);
        }
    }
}

/* A page start under one set of settings lands on the page holding the same text under another. */
static void test_settings_change(rd_book_t *b)
{
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t a = settings(0, 1, 130, 1, true, false, true), c = settings(1, 4, 175, 2, false, true, true);
    rd_chapter_pages_t pa, pc;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &a, &g, &pa), 0);
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &c, &g, &pc), 0);
    CHECK(pc.npages > pa.npages); /* bigger text, wider margins: more pages */
    for (int i = 0; i < pa.npages; i++) {
        const rd_pos_t *p = &pa.starts[i];
        int q = rd_layout_page_of(&pc, p);
        const rd_pos_t *s = &pc.starts[q];
        CHECK(s->block < p->block || (s->block == p->block && s->offset <= p->offset));
        if (q + 1 < pc.npages) {
            const rd_pos_t *e = &pc.starts[q + 1];
            CHECK(e->block > p->block || (e->block == p->block && e->offset > p->offset));
        }
    }
    rd_layout_pages_free(&pa);
    rd_layout_pages_free(&pc);
}

static void test_cache(const char *dir)
{
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    rd_book_t *b = rd_book_open(dir);
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    rd_chapter_pages_t p1, p2, p3;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &p1), 0);
    rd_book_close(b);
    /* the chapter file is gone: only the saved page table can answer */
    char ch[700], keep[720];
    snprintf(ch, sizeof(ch), "%s/ch0002.blk", dir);
    snprintf(keep, sizeof(keep), "%s.keep", ch);
    CHECK(rename(ch, keep) == 0);
    b = rd_book_open(dir);
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &p2), 0);
    CHECK_EQ_INT(p2.npages, p1.npages);
    CHECK(p2.npages == p1.npages && memcmp(p1.starts, p2.starts, (size_t)p1.npages * sizeof(rd_pos_t)) == 0);
    /* other settings: not from that file (and no chapter to lay out) */
    rd_layout_settings_t s2 = s;
    s2.size = 4;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s2, &g, &p3), -1);
    /* other geometry: same */
    rd_page_geom_t g2 = g;
    g2.footer_height = 0;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g2, &p3), -1);
    rd_book_close(b);
    CHECK(rename(keep, ch) == 0);
    rd_layout_pages_free(&p2);

    /* a damaged page table is laid out again, with the same result */
    b = rd_book_open(dir);
    CHECK(b != NULL);
    char pg[800];
    snprintf(pg, sizeof(pg), "ls %s/pages-*-0002.pg > /dev/null 2>&1", dir);
    CHECK(system(pg) == 0);
    snprintf(pg, sizeof(pg), "for f in %s/pages-*-0002.pg; do truncate -s 30 \"$f\"; done", dir);
    CHECK(system(pg) == 0);
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &p2), 0);
    CHECK(p2.npages == p1.npages && memcmp(p1.starts, p2.starts, (size_t)p1.npages * sizeof(rd_pos_t)) == 0);
    rd_layout_pages_free(&p2);

    /* a page table damaged inside (a flipped bit on the card): a page start past its block's
     * text, or out of order, is not used either; the chapter is laid out again, same result */
    for (int k = 0; k < 2; k++) {
        FILE *ls = NULL;
        char cmd[800], path[800] = "";
        snprintf(cmd, sizeof(cmd), "ls %s/pages-*-0002.pg", dir);
        ls = popen(cmd, "r");
        CHECK(ls != NULL);
        if (!ls || !fgets(path, sizeof(path), ls)) {
            if (ls) {
                pclose(ls);
            }
            break;
        }
        pclose(ls);
        path[strcspn(path, "\n")] = 0;
        FILE *f = fopen(path, "r+b");
        CHECK(f != NULL && p1.npages > 3);
        if (!f || p1.npages <= 3) {
            if (f) {
                fclose(f);
            }
            break;
        }
        /* page 2's entry: u32 block, u32 offset after the 24-byte header */
        const uint32_t blk = k ? (uint32_t)p1.starts[0].block : (uint32_t)p1.starts[2].block,
                       off = k ? 0u : 0x40000000u;
        const uint8_t le[8] = {(uint8_t)blk, (uint8_t)(blk >> 8), (uint8_t)(blk >> 16), (uint8_t)(blk >> 24),
                               (uint8_t)off, (uint8_t)(off >> 8), (uint8_t)(off >> 16), (uint8_t)(off >> 24)};
        CHECK(fseek(f, 24 + 8 * (k ? 3 : 2), SEEK_SET) == 0 && fwrite(le, 1, 8, f) == 8);
        fclose(f);
        CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &p2), 0);
        CHECK(p2.npages == p1.npages && memcmp(p1.starts, p2.starts, (size_t)p1.npages * sizeof(rd_pos_t)) == 0);
        static uint8_t fb[HOST_FB_W * HOST_FB_H];
        for (int p = 0; p < p2.npages; p++) {
            CHECK_EQ_INT(rd_layout_render(b, &p2, 2, p, &s, &g, fb, NULL), 0);
        }
        rd_layout_pages_free(&p2);
    }
    rd_layout_pages_free(&p1);
    rd_book_close(b);

    /* where book.idx can't tell (a non-linear chapter's last block), drawing a start past the
     * text is an error, not a read outside it */
    static const char text[] = "Short words in a paragraph";
    static const rd_run_t run0[1] = {{0, 0}};
    const rd_block_t blk = {.kind = RD_BLK_PARA, .text = text, .text_len = sizeof(text) - 1, .runs = run0,
                            .nruns = 1, .cfi_path = ""};
    rd_pos_t bad[2] = {{0, 0, 0}, {0, 0, 0x40000000u}};
    const rd_chapter_pages_t bp = {bad, 2};
    CHECK_EQ_INT(rd_layout_walk_blocks(&blk, 1, &bp, 1, &s, &g, "en", NULL, NULL, NULL), -1);
    CHECK_EQ_INT(rd_layout_walk_blocks(&blk, 1, &bp, 0, &s, &g, "en", NULL, NULL, NULL), 0);
}

/* Ink stays in the text column and above the footer, and every character has a glyph. */
static void test_render_bounds(rd_book_t *b)
{
    rd_page_geom_t g = t_geom();
    static uint8_t fb[HOST_FB_W * HOST_FB_H];
    const int margins[3] = {16, 32, 56};
    for (int k = 0; k < 4; k++) {
        rd_layout_settings_t s = settings(k & 1, k == 3 ? 4 : k, 100, (uint8_t)(k % 3), true, k & 1, k != 1);
        rd_chapter_pages_t pages;
        for (int spine = 0; spine < rd_book_spine_count(b); spine++) {
            CHECK_EQ_INT(rd_layout_chapter(b, NULL, spine, &s, &g, &pages), 0);
            for (int p = 0; p < pages.npages; p++) {
                memset(fb, 255, sizeof(fb));
                host_fb_outside = 0;
                host_glyph_missing = 0;
                CHECK_EQ_INT(rd_layout_render(b, &pages, spine, p, &s, &g, fb, NULL), 0);
                CHECK_EQ_INT(host_fb_outside, 0);
                CHECK_EQ_INT(host_glyph_missing, 0);
                int m = margins[s.margin], bad = 0;
                for (int y = 0; y < g.height; y++) {
                    for (int x = 0; x < g.width; x++) {
                        if (fb[y * HOST_FB_W + x] >= 160) {
                            continue;
                        }
                        /* italic overhang may reach a few pixels past the column */
                        bool in_col = x >= m - 4 && x < g.width - m + 4;
                        bool in_rows = y >= m - 12 && y < g.height - g.footer_height;
                        bad += !(in_col && in_rows);
                    }
                }
                if (bad) {
                    fprintf(stderr, "settings %d spine %d page %d: %d pixels outside the text area\n", k, spine, p,
                            bad);
                    t_failures++;
                }
            }
            rd_layout_pages_free(&pages);
        }
    }
}

static void test_timing(const char *dir)
{
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    char cmd[700];
    snprintf(cmd, sizeof(cmd), "rm -f %s/pages-*.pg", dir);
    CHECK(system(cmd) == 0);
    rd_book_t *b = rd_book_open(dir);
    uint32_t size = rd_book_spine_size(b, 2);
    const rd_block_t *bl;
    rd_book_load_chapter(b, 2, &bl);
    rd_chapter_pages_t pages;
    double t0 = t_now();
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &pages), 0);
    double t1 = t_now();
    static uint8_t fb[HOST_FB_W * HOST_FB_H];
    memset(fb, 255, sizeof(fb));
    rd_layout_render(b, &pages, 2, pages.npages / 2, &s, &g, fb, "A Long Chapter\t42%");
    double t2 = t_now();
    rd_chapter_pages_t again;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &again), 0);
    double t3 = t_now();
    printf("layout: %u bytes of text, %d pages: paginate %.1f ms, render one page %.1f ms, cached reload %.2f ms "
           "(host, ASan build)\n",
           (unsigned)size, pages.npages, (t1 - t0) * 1000, (t2 - t1) * 1000, (t3 - t2) * 1000);
    rd_layout_pages_free(&pages);
    rd_layout_pages_free(&again);
    rd_book_close(b);
}

/* ---- pictures (images.epub) ------------------------------------------------------------------ */

typedef struct {
    int block, y; /* the block looked for, and its line's top (-1: not on the page) */
} find_line_t;

static void on_find(int block, uint32_t start, uint32_t end, uint32_t next, int y, void *arg)
{
    (void)start;
    (void)end;
    (void)next;
    find_line_t *f = arg;
    if (block == f->block) {
        f->y = y;
    }
}

static int block_with(const rd_block_t *bl, int n, const char *text)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(bl[i].text, text) == 0) {
            return i;
        }
    }
    return -1;
}

/* Ink (< 200) bounding box of rows [y0, y1) of the framebuffer; false if there is none. */
static bool ink_box(const uint8_t *fb, int y0, int y1, int *x0, int *x1, int *top, int *bottom)
{
    *x0 = HOST_FB_W;
    *x1 = -1;
    *top = -1;
    *bottom = -1;
    for (int y = y0; y < y1; y++) {
        for (int x = 0; x < HOST_FB_W; x++) {
            if (fb[y * HOST_FB_W + x] < 200) {
                *x0 = x < *x0 ? x : *x0;
                *x1 = x > *x1 ? x : *x1;
                *top = *top < 0 ? y : *top;
                *bottom = y;
            }
        }
    }
    return *x1 >= 0;
}

static void test_pictures(rd_book_t *b)
{
    static uint8_t fb[HOST_FB_W * HOST_FB_H];
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    const rd_block_t *bl;
    rd_chapter_pages_t pages;

    /* a strip taller than the page: fitted to the text area's height, alone on its page */
    int n = rd_book_load_chapter(b, 3, &bl);
    const int strip = block_with(bl, n, "[image: A very tall strip]");
    CHECK(strip > 0);
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 3, &s, &g, &pages), 0);
    int p = rd_layout_page_of(&pages, &(rd_pos_t){3, strip, 0});
    CHECK(pages.starts[p].block == strip && pages.starts[p].offset == 0);
    CHECK(p + 1 < pages.npages && pages.starts[p + 1].block == strip + 1);
    memset(fb, 255, sizeof(fb));
    CHECK_EQ_INT(rd_layout_render(b, &pages, 3, p, &s, &g, fb, NULL), 0);
    int x0, x1, top, bottom;
    CHECK(ink_box(fb, 0, HOST_FB_H, &x0, &x1, &top, &bottom));
    const int text_h = g.height - g.footer_height - 32; /* medium margins */
    CHECK_EQ_INT(top, 32);
    CHECK(bottom - top + 1 >= text_h - 2 && bottom < g.height - g.footer_height);
    CHECK(abs((x0 + x1) / 2 - g.width / 2) <= 1); /* centred */
    rd_layout_pages_free(&pages);

    /* a chapter that is one picture: centred on its page */
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 2, &s, &g, &pages), 0);
    CHECK_EQ_INT(pages.npages, 1);
    memset(fb, 255, sizeof(fb));
    CHECK_EQ_INT(rd_layout_render(b, &pages, 2, 0, &s, &g, fb, NULL), 0);
    CHECK(ink_box(fb, 0, HOST_FB_H, &x0, &x1, &top, &bottom));
    CHECK(abs((top - 32) - (g.height - g.footer_height - 1 - bottom)) <= 2);
    CHECK(abs((x0 + x1) / 2 - g.width / 2) <= 1);
    rd_layout_pages_free(&pages);

    /* wide margins: the photo (stored 508 wide) is drawn at the 428 px column, aspect kept */
    s.margin = 2;
    n = rd_book_load_chapter(b, 1, &bl);
    const int photo = block_with(bl, n, "[image: Harbour at dusk]");
    CHECK(photo > 0);
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 1, &s, &g, &pages), 0);
    p = rd_layout_page_of(&pages, &(rd_pos_t){1, photo, 0});
    memset(fb, 255, sizeof(fb));
    find_line_t f = {photo, -1};
    CHECK_EQ_INT(rd_layout_walk(b, &pages, 1, p, &s, &g, fb, NULL, on_find, &f), 0);
    CHECK(f.y >= 0);
    const int h = 381 * 428 / 508;
    if (f.y >= 0 && ink_box(fb, f.y, f.y + h, &x0, &x1, &top, &bottom)) {
        CHECK(x0 >= 56 && x1 < 540 - 56 && x1 - x0 + 1 >= 420);
        CHECK(top >= f.y && top <= f.y + 3);
    }
    rd_layout_pages_free(&pages);
}

static void test_picture_timing(const char *dir)
{
    static uint8_t fb[HOST_FB_W * HOST_FB_H];
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    rd_layout_settings_t wide = s;
    wide.margin = 2;
    rd_book_t *b = rd_book_open(dir);
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    const rd_block_t *bl;
    int n = rd_book_load_chapter(b, 1, &bl);
    const int photo = block_with(bl, n, "[image: Harbour at dusk]");
    rd_chapter_pages_t pages, pw;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 1, &s, &g, &pages), 0);
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, 1, &wide, &g, &pw), 0);
    const int p = rd_layout_page_of(&pages, &(rd_pos_t){1, photo, 0});
    const int q = rd_layout_page_of(&pw, &(rd_pos_t){1, photo, 0});
    memset(fb, 255, sizeof(fb));
    double t0 = t_now();
    rd_layout_render(b, &pages, 1, p, &s, &g, fb, "Pictures\t10%");
    double t1 = t_now();
    memset(fb, 255, sizeof(fb));
    rd_layout_render(b, &pages, 1, p, &s, &g, fb, "Pictures\t10%");
    double t2 = t_now();
    memset(fb, 255, sizeof(fb));
    rd_layout_render(b, &pw, 1, q, &wide, &g, fb, "Pictures\t10%");
    double t3 = t_now();
    printf("page with a 508 x 381 picture: %.1f ms reading it from the cache dir, %.1f ms from memory, "
           "%.1f ms scaled to 428 px (host, ASan build)\n",
           (t1 - t0) * 1000, (t2 - t1) * 1000, (t3 - t2) * 1000);
    rd_layout_pages_free(&pages);
    rd_layout_pages_free(&pw);
    rd_book_close(b);
}

/* ---- crafted chapters: hyphenation and page-break rules ------------------------------------- */

#define MAXB 96
#define MAXL 4000

typedef struct {
    rd_block_t b[MAXB];
    char *text[MAXB];
    int n;
} chap_t;

static const rd_run_t RUN0[1] = {{0, 0}};

static void add_block(chap_t *c, uint8_t kind, const char *text)
{
    if (c->n >= MAXB) {
        return;
    }
    char *t = strdup(text);
    c->text[c->n] = t;
    c->b[c->n] = (rd_block_t){.kind = kind, .text = t, .text_len = (uint32_t)strlen(t), .runs = RUN0, .nruns = 1,
                              .cfi_path = ""};
    c->n++;
}

static void free_chap(chap_t *c)
{
    for (int i = 0; i < c->n; i++) {
        free(c->text[i]);
    }
    c->n = 0;
}

static uint32_t lcg(uint32_t *st)
{
    *st = *st * 1103515245u + 12345u;
    return (*st >> 16) & 0x7FFF;
}

/* A paragraph of `words` words, long words included so lines stretch and hyphenate. */
static void para(chap_t *c, uint32_t *st, int words)
{
    static const char *const W[] = {"the", "reader", "understanding", "of", "a", "window", "extraordinary",
                                    "and", "morning", "possibility", "was", "beautiful", "in", "neighborhood",
                                    "responsibility", "it", "photographic", "quietly", "characterization",
                                    "letter", "to", "international", "garden", "unbelievable", "afternoon"};
    char buf[4096];
    size_t o = 0;
    for (int w = 0; w < words && o + 40 < sizeof(buf); w++) {
        const char *x = W[lcg(st) % (sizeof(W) / sizeof(W[0]))];
        o += (size_t)snprintf(buf + o, sizeof(buf) - o, "%s%s", w ? " " : "", x);
    }
    o += (size_t)snprintf(buf + o, sizeof(buf) - o, ".");
    add_block(c, RD_BLK_PARA, buf);
}

static void make_chapter(chap_t *c, uint32_t seed)
{
    uint32_t st = seed;
    memset(c, 0, sizeof(*c));
    add_block(c, RD_BLK_PARA, " "); /* a spacer before the title, as some books have */
    add_block(c, RD_BLK_H1, "A Chapter Title");
    for (int i = 0; i < 60 && c->n < MAXB - 4; i++) {
        const uint32_t r = lcg(&st) % 10;
        if (r == 0) {
            add_block(c, RD_BLK_H2, "A Heading Inside the Chapter");
        } else if (r == 1) {
            add_block(c, RD_BLK_PARA, "\xc2\xa0"); /* <p>&nbsp;</p> */
        } else {
            /* one to about twelve lines */
            para(c, &st, 4 + (int)(lcg(&st) % 110));
        }
    }
}

typedef struct {
    int block;
    uint32_t start, end, next;
    int y, page;
} rline_t;

typedef struct {
    rline_t v[MAXL];
    int n;
    int page;
} lines_t;

static void collect(int block, uint32_t start, uint32_t end, uint32_t next, int y, void *arg)
{
    lines_t *l = arg;
    if (l->n < MAXL) {
        l->v[l->n++] = (rline_t){block, start, end, next, y, l->page};
    }
}

static bool blank_text(const rd_block_t *b)
{
    for (uint32_t i = 0; i < b->text_len; i++) {
        const unsigned char ch = (unsigned char)b->text[i];
        if (ch != ' ' && ch != 0xC2 && ch != 0xA0) {
            return false;
        }
    }
    return true;
}

static bool alpha(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

/* Counts the lines that end inside a word, checking each such break keeps 2 letters before
 * and 3 after and that no more than two lines in a row end with one. */
static int check_hyphens(const chap_t *c, const lines_t *l, const char *what)
{
    int count = 0, run = 0;
    for (int i = 0; i < l->n; i++) {
        const rline_t *x = &l->v[i];
        const rd_block_t *b = &c->b[x->block];
        const bool mid = x->end == x->next && x->end > 0 && x->end < b->text_len && alpha(b->text[x->end - 1]) &&
                         alpha(b->text[x->end]);
        if (!mid) {
            run = 0;
            continue;
        }
        count++;
        run++;
        uint32_t w0 = x->end, we = x->end;
        while (w0 > 0 && alpha(b->text[w0 - 1])) {
            w0--;
        }
        while (we < b->text_len && alpha(b->text[we])) {
            we++;
        }
        if (x->end - w0 < 2 || we - x->end < 3 || run > 2) {
            fprintf(stderr, "%s: bad hyphen in block %d at %u (word %u..%u, %d in a row)\n", what, x->block,
                    (unsigned)x->end, (unsigned)w0, (unsigned)we, run);
            t_failures++;
        }
    }
    return count;
}

/* Lays the chapter out and checks the page-break rules on every page break. Returns the
 * number of dictionary hyphens. */
static int check_rules(const chap_t *c, const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *lang,
                       const char *what)
{
    static lines_t l;
    rd_chapter_pages_t pages;
    CHECK_EQ_INT(rd_layout_paginate_blocks(c->b, c->n, s, g, lang, &pages), 0);
    l.n = 0;
    for (int p = 0; p < pages.npages; p++) {
        l.page = p;
        CHECK_EQ_INT(rd_layout_walk_blocks(c->b, c->n, &pages, p, s, g, lang, NULL, collect, &l), 0);
    }
    /* every byte once, in order */
    int blk = 0;
    uint32_t off = 0;
    for (int i = 0; i < l.n; i++) {
        const rline_t *x = &l.v[i];
        if (x->block != blk || x->start != off) {
            fprintf(stderr, "%s: line %d starts at %d:%u, expected %d:%u\n", what, i, x->block, (unsigned)x->start, blk,
                    (unsigned)off);
            t_failures++;
            break;
        }
        off = x->next;
        if (off >= c->b[blk].text_len) {
            blk++;
            off = 0;
        }
    }
    CHECK_EQ_INT(blk, c->n);
    const int margins[3] = {16, 32, 56}, top = margins[s->margin];
    int first = 0; /* first line of the current page */
    for (int i = 0; i <= l.n; i++) {
        if (i < l.n && l.v[i].page == l.v[first].page) {
            continue;
        }
        /* page l.v[first].page is lines [first, i) */
        const rline_t *pf = &l.v[first];
        int j = first;
        while (j < i && blank_text(&c->b[l.v[j].block])) {
            j++;
        }
        if (j < i && l.v[j].y != top) {
            fprintf(stderr, "%s: page %d's first text at y %d, not %d\n", what, pf->page, l.v[j].y, top);
            t_failures++;
        }
        if (i < l.n) {
            const rline_t *last = &l.v[i - 1], *next = &l.v[i];
            const rd_block_t *lb = &c->b[last->block];
            const bool split = next->block == last->block; /* a paragraph goes on over the page */
            int k = 0;
            bool started = false;
            for (int m = first; m < i; m++) {
                if (l.v[m].block == last->block) {
                    k++;
                    started |= l.v[m].start == 0;
                }
            }
            const bool block_starts_page = pf->block == last->block && pf->start == 0;
            int after = 0;
            for (int m = i; m < l.n && l.v[m].block == last->block; m++) {
                after++;
            }
            if (split && lb->kind == RD_BLK_PARA && !block_starts_page) {
                if (started && k < 2) {
                    fprintf(stderr, "%s: orphan at the end of page %d (block %d)\n", what, pf->page, last->block);
                    t_failures++;
                }
                if (after < 2) {
                    fprintf(stderr, "%s: widow at the top of page %d (block %d)\n", what, next->page, last->block);
                    t_failures++;
                }
            }
            /* a heading at the bottom keeps two lines of what follows (or all of it) */
            int h = -1;
            if (lb->kind >= RD_BLK_H1 && lb->kind <= RD_BLK_H6) {
                h = last->block;
            } else if (split && started && k < 2 && last->block > 0) {
                const rd_block_t *pb = &c->b[last->block - 1];
                if (pb->kind >= RD_BLK_H1 && pb->kind <= RD_BLK_H6) {
                    h = last->block - 1;
                }
            }
            if (h >= 0) {
                int hs = h; /* the first heading of a run of headings */
                while (hs > 0 && c->b[hs - 1].kind >= RD_BLK_H1 && c->b[hs - 1].kind <= RD_BLK_H6) {
                    hs--;
                }
                bool at_top = false;
                for (int m = first; m < i && !at_top; m++) {
                    at_top = l.v[m].block >= hs && l.v[m].block <= h && (m == first || blank_text(&c->b[l.v[m - 1].block]));
                    if (!blank_text(&c->b[l.v[m].block]) && !at_top) {
                        break;
                    }
                }
                if (!at_top) {
                    if (getenv("RD_DEBUG")) {
                        for (int m = first; m < i + 3 && m < l.n; m++) {
                            fprintf(stderr, "  p%d b%d kind %d [%u,%u) y %d\n", l.v[m].page, l.v[m].block,
                                    c->b[l.v[m].block].kind, (unsigned)l.v[m].start, (unsigned)l.v[m].end, l.v[m].y);
                        }
                    }
                    fprintf(stderr, "%s: heading %d left at the bottom of page %d\n", what, h, pf->page);
                    t_failures++;
                }
            }
        }
        first = i;
    }
    int n = check_hyphens(c, &l, what);
    rd_layout_pages_free(&pages);
    return n;
}

static void test_page_rules(void)
{
    rd_page_geom_t g = t_geom();
    chap_t c;
    char what[96];
    int hyphens = 0;
    for (uint32_t seed = 1; seed <= 4; seed++) {
        make_chapter(&c, seed);
        for (int h = 420; h <= 960; h += 45) {
            g.height = h;
            for (int k = 0; k < 4; k++) {
                rd_layout_settings_t s = settings(k & 1, (uint8_t)(k + 1), k ? 130 : 100, (uint8_t)(k % 3), k != 2,
                                                  k == 3, true);
                snprintf(what, sizeof(what), "crafted %u, height %d, settings %d", (unsigned)seed, h, k);
                hyphens += check_rules(&c, &s, &g, "en", what);
            }
        }
        /* not English, or hyphenation off: no word is broken (the crafted words all fit a line) */
        g = t_geom();
        rd_layout_settings_t s;
        rd_layout_settings_default(&s);
        CHECK_EQ_INT(check_rules(&c, &s, &g, "fr", "crafted, French"), 0);
        s.hyphenate = false;
        CHECK_EQ_INT(check_rules(&c, &s, &g, "en", "crafted, hyphenation off"), 0);
        s.hyphenate = true;
        CHECK(check_rules(&c, &s, &g, "", "crafted, no language") > 0);
        free_chap(&c);
    }
    printf("crafted chapters: %d hyphenated line ends checked\n", hyphens);
    CHECK(hyphens > 100);
}

/* Words the patterns must leave whole: all capitals, digits, addresses, the book's own soft
 * hyphens, a paragraph's last word. */
static void test_hyphen_exclusions(void)
{
    chap_t c;
    memset(&c, 0, sizeof(c));
    uint32_t st = 7;
    char buf[2048];
    for (int i = 0; i < 30; i++) {
        size_t o = 0;
        for (int w = 0; w < 40; w++) {
            static const char *const W[] = {"a", "an", "the", "of", "INTERNATIONALIZATION", "abc123defghijk",
                                            "example.org/understanding", "re\xc2\xadsponsibility", "UNDERSTANDING",
                                            "to", "and", "it"};
            o += (size_t)snprintf(buf + o, sizeof(buf) - o, "%s%s", w ? " " : "", W[lcg(&st) % 12]);
        }
        snprintf(buf + o, sizeof(buf) - o, " photographic");
        add_block(&c, RD_BLK_PARA, buf);
    }
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    static lines_t l;
    rd_chapter_pages_t pages;
    CHECK_EQ_INT(rd_layout_paginate_blocks(c.b, c.n, &s, &g, "en", &pages), 0);
    l.n = 0;
    for (int p = 0; p < pages.npages; p++) {
        CHECK_EQ_INT(rd_layout_walk_blocks(c.b, c.n, &pages, p, &s, &g, "en", NULL, collect, &l), 0);
    }
    int soft = 0;
    for (int i = 0; i < l.n; i++) {
        const rline_t *x = &l.v[i];
        const rd_block_t *b = &c.b[x->block];
        if (x->end == x->next && x->end > 0 && x->end < b->text_len && alpha(b->text[x->end - 1]) &&
            alpha(b->text[x->end])) {
            fprintf(stderr, "a protected word was broken in block %d at %u: %.20s\n", x->block, (unsigned)x->end,
                    b->text + x->end - 6);
            t_failures++;
        }
        soft += x->next == x->end + 2 && (unsigned char)b->text[x->end] == 0xC2;
    }
    CHECK(soft > 0); /* the book's soft hyphens still break */
    rd_layout_pages_free(&pages);
    free_chap(&c);
}

/* The Text and font sample: drawn only inside its area, in the page's column, with more lines
 * for smaller text; and the progress-bar footer inside the footer strip. PNGs in the work dir. */
static void test_preview_and_bar(void)
{
    static const char t1[] = "It was nearly dark when the letter finally arrived. Mara read it twice by the "
                             "kitchen window, then folded it carefully, wondering how long the extraordinary "
                             "news had been travelling to reach her.";
    static const char t2[] = "Tomorrow, she decided, everything would be different.";
    static const rd_run_t r2[] = {{0, RD_STYLE_ITALIC}, {8, 0}};
    const rd_block_t blocks[2] = {
        {.kind = RD_BLK_PARA, .flags = RD_BLKF_NO_INDENT, .text = t1, .text_len = sizeof(t1) - 1, .runs = RUN0,
         .nruns = 1, .cfi_path = ""},
        {.kind = RD_BLK_PARA, .text = t2, .text_len = sizeof(t2) - 1, .runs = r2, .nruns = 2, .cfi_path = ""},
    };
    static uint8_t fb[HOST_FB_W * HOST_FB_H];
    const rd_page_geom_t g = {.width = 540, .height = 960, .footer_height = 0};
    const int y0 = 600, y1 = 876;
    int prev_ink_rows = 1 << 30;
    for (int size = 0; size < RD_FONT_SIZES; size++) {
        rd_layout_settings_t s = settings(0, size, 130, 1, true, false, true);
        memset(fb, 255, sizeof(fb));
        host_fb_outside = 0;
        CHECK_EQ_INT(rd_layout_preview(&s, &g, blocks, 2, y0, y1, fb), 0);
        CHECK_EQ_INT(host_fb_outside, 0);
        int outside = 0, ink_rows = 0;
        for (int y = 0; y < 960; y++) {
            bool row = false;
            for (int x = 0; x < 540; x++) {
                if (fb[y * HOST_FB_W + x] < 160) {
                    row = true;
                    outside += y < y0 - 4 || y >= y1 || x < 32 - 4 || x >= 540 - 32 + 4;
                }
            }
            ink_rows += row;
        }
        CHECK_EQ_INT(outside, 0);
        CHECK(ink_rows > 0 && ink_rows <= prev_ink_rows + 40);
        prev_ink_rows = ink_rows;
        char path[700];
        snprintf(path, sizeof(path), "%s/preview-size%d.png", t_work, size);
        t_write_png(path, fb, 540, 960);
    }
    /* too small an area: nothing */
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    CHECK_EQ_INT(rd_layout_preview(&s, &g, blocks, 2, 600, 610, fb), -1);

    /* the bar footer: in the footer strip only, filled up to the progress */
    const rd_page_geom_t pg = t_geom();
    const double marks[] = {0.1, 0.35, 0.6, 0.9};
    for (int k = 0; k < 2; k++) {
        memset(fb, 255, sizeof(fb));
        host_fb_outside = 0;
        rd_layout_footer_bar(&s, &pg, fb, 0.5, marks, 4, k ? "Battery 12%" : NULL);
        CHECK_EQ_INT(host_fb_outside, 0);
        int outside = 0, black_left = 0, black_right = 0;
        for (int y = 0; y < 960; y++) {
            for (int x = 0; x < 540; x++) {
                const uint8_t v = fb[y * HOST_FB_W + x];
                if (v < 160) {
                    outside += y < 960 - pg.footer_height;
                }
                if (v == 0 && y == 960 - pg.footer_height / 2) {
                    black_left += x < 200;
                    black_right += x > 300 && x < 380;
                }
            }
        }
        CHECK_EQ_INT(outside, 0);
        CHECK(black_left > 100);  /* the first half is filled */
        CHECK(black_right < 10);  /* the second isn't (a tick at most) */
        char path[700];
        snprintf(path, sizeof(path), "%s/footer-bar%d.png", t_work, k);
        t_write_png(path, fb, 540, 960);
    }
}

static void test_fonts(void)
{
    for (int f = 0; f < 2; f++) {
        int last = 0;
        for (int s = 0; s < RD_FONT_SIZES; s++) {
            const rd_font_set_t *fs = rd_reader_fonts((uint8_t)f, (uint8_t)s);
            CHECK(fs && fs->regular && fs->bold && fs->italic && fs->bold_italic);
            CHECK(fs->regular->advance_y > last);
            last = fs->regular->advance_y;
            /* the characters books use most, all present */
            const uint32_t need[] = {'a', 'Z', '?', 0xE9, 0xA0, 0x2014, 0x2019, 0x201C, 0x2026, 0x2022, 0x153, 0};
            for (int i = 0; need[i]; i++) {
                CHECK(epd_get_glyph(fs->regular, need[i]) != NULL);
                CHECK(epd_get_glyph(fs->bold_italic, need[i]) != NULL);
            }
        }
    }
    CHECK(rd_reader_fonts(9, 9) == rd_reader_fonts(RD_FONT_SERIF, RD_FONT_SIZES - 1));
    rd_layout_settings_t a, c;
    rd_layout_settings_default(&a);
    c = a;
    CHECK(rd_layout_settings_hash(&a) == rd_layout_settings_hash(&c));
    c.justify = !c.justify;
    CHECK(rd_layout_settings_hash(&a) != rd_layout_settings_hash(&c));
}

/* Characters books use that the fonts lack a glyph for, drawn with the letters they look like
 * instead of the "?" fallback: the hyphens U+2010 (Fira Sans has none) and U+2011 (neither
 * font: InDesign writes it for a non-breaking hyphen), and the f-ligatures of books made from
 * PDFs. Each line must draw, and place its words, exactly like the same line written with the
 * plain letters. */
static void test_lookalikes(void)
{
    static const struct {
        const char *text, *plain;
        uint32_t cp;
    } cases[] = {
        {"Write to my e\xe2\x80\x91mail address now", "Write to my e-mail address now", 0x2011},
        {"A well\xe2\x80\x90known face in town", "A well-known face in town", 0x2010},
        {"We could \xef\xac\x81nd the \xef\xac\x82ower and the o\xef\xac\x83" "ce", "We could find the flower and the office",
         0xFB01},
    };
    static uint8_t fa[HOST_FB_W * HOST_FB_H], fb[HOST_FB_W * HOST_FB_H];
    const rd_page_geom_t g = t_geom();
    int compared = 0;
    for (int fam = 0; fam < 2; fam++) {
        for (int size = 0; size < RD_FONT_SIZES; size += 2) {
            rd_layout_settings_t s = settings(fam, size, 130, 1, false, false, true);
            for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
                if (epd_get_glyph(rd_reader_fonts((uint8_t)fam, (uint8_t)size)->regular, cases[k].cp)) {
                    continue; /* this font draws it itself */
                }
                const rd_block_t ba = {.kind = RD_BLK_PARA, .flags = RD_BLKF_NO_INDENT, .text = cases[k].text,
                                       .text_len = (uint32_t)strlen(cases[k].text), .runs = RUN0, .nruns = 1,
                                       .cfi_path = ""};
                rd_block_t bb = ba;
                bb.text = cases[k].plain;
                bb.text_len = (uint32_t)strlen(cases[k].plain);
                rd_chapter_pages_t pa, pb;
                CHECK_EQ_INT(rd_layout_paginate_blocks(&ba, 1, &s, &g, "en", &pa), 0);
                CHECK_EQ_INT(rd_layout_paginate_blocks(&bb, 1, &s, &g, "en", &pb), 0);
                memset(fa, 255, sizeof(fa));
                memset(fb, 255, sizeof(fb));
                CHECK_EQ_INT(rd_layout_walk_blocks(&ba, 1, &pa, 0, &s, &g, "en", fa, NULL, NULL), 0);
                CHECK_EQ_INT(rd_layout_walk_blocks(&bb, 1, &pb, 0, &s, &g, "en", fb, NULL, NULL), 0);
                if (memcmp(fa, fb, sizeof(fa)) != 0) {
                    fprintf(stderr, "U+%04X in family %d size %d isn't drawn like \"%s\"\n", (unsigned)cases[k].cp,
                            fam, size, cases[k].plain);
                    t_failures++;
                }
                /* the last word's box is where the plain line has it */
                const int x = 540 - 40, y = 32 + 10;
                rd_word_hit_t ha, hb;
                const int ra = rd_layout_word_at_blocks(&ba, 1, &pa, 0, &s, &g, "en", x, y, &ha);
                const int rb = rd_layout_word_at_blocks(&bb, 1, &pb, 0, &s, &g, "en", x, y, &hb);
                CHECK_EQ_INT(ra, rb);
                if (ra == 1 && rb == 1) {
                    CHECK_EQ_INT(ha.x, hb.x);
                    CHECK_EQ_INT(ha.w, hb.w);
                }
                compared++;
                rd_layout_pages_free(&pa);
                rd_layout_pages_free(&pb);
            }
        }
    }
    CHECK(compared >= 9);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_fonts();
    test_lookalikes();
    test_page_rules();
    test_hyphen_exclusions();
    test_preview_and_bar();
    char dir[512], dir2[512];
    rd_book_t *b = t_open("basic.epub", dir, sizeof(dir));
    rd_book_t *b2 = t_open("ncx.epub", dir2, sizeof(dir2));
    CHECK(b && b2);
    if (b && b2) {
        test_invariants(b, "basic");
        test_invariants(b2, "ncx");
        test_settings_change(b);
        test_render_bounds(b);
        test_render_bounds(b2);
        rd_book_close(b);
        rd_book_close(b2);
        test_cache(dir);
        test_timing(dir);
    }
    char dir3[512];
    rd_book_t *b3 = t_open("images.epub", dir3, sizeof(dir3));
    CHECK(b3 != NULL);
    if (b3) {
        test_invariants(b3, "images");
        test_render_bounds(b3);
        test_pictures(b3);
        rd_book_close(b3);
        test_picture_timing(dir3);
    }
    T_DONE();
}
