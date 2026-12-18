/* Pagination invariants: every byte of text is on exactly one page, in order; page starts are
 * line starts; a position keeps its place across settings changes; page tables reload from
 * the cache unchanged; pages stay inside the text area. Also times the layout. */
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

static rd_layout_settings_t settings(int family, int size, int spacing, int margin, bool justify, bool para)
{
    return (rd_layout_settings_t){(uint8_t)family, (uint8_t)size, (uint8_t)spacing, (uint8_t)margin, justify, para};
}

static void test_invariants(rd_book_t *b, const char *name)
{
    rd_layout_settings_t list[] = {
        settings(0, 0, 100, 0, true, false), settings(0, 2, 130, 1, true, false),
        settings(0, 4, 175, 2, false, true), settings(1, 1, 115, 0, false, false),
        settings(1, 3, 150, 1, true, true), settings(1, 4, 100, 2, true, false),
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
    rd_layout_settings_t a = settings(0, 1, 130, 1, true, false), c = settings(1, 4, 175, 2, false, true);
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
    rd_layout_pages_free(&p1);
    rd_book_close(b);
}

/* Ink stays in the text column and above the footer, and every character has a glyph. */
static void test_render_bounds(rd_book_t *b)
{
    rd_page_geom_t g = t_geom();
    static uint8_t fb[HOST_FB_W * HOST_FB_H];
    const int margins[3] = {16, 32, 56};
    for (int k = 0; k < 4; k++) {
        rd_layout_settings_t s = settings(k & 1, k == 3 ? 4 : k, 100, (uint8_t)(k % 3), true, k & 1);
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

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_fonts();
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
    T_DONE();
}
