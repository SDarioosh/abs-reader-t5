/* The word under a finger (rd_layout_word_at): sweeping a finger along every line of a page
 * finds that line's words in order, each whole and with its box under the finger; a word
 * split across lines (soft hyphen, hyphenation) is found whole from either part; compounds,
 * apostrophes and punctuation; margins and the space between paragraphs find nothing. Also
 * the same through a converted book (rd_layout_word_at). */
#include <stdlib.h>

#include "rd_layout_internal.h"
#include "testutil.h"

#define MAXB 16
#define MAXL 400

typedef struct {
    rd_block_t b[MAXB];
    char *text[MAXB];
    int n;
} chap_t;

static const rd_run_t RUN0[1] = {{0, 0}};

static void add_block(chap_t *c, uint8_t kind, const char *text)
{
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

typedef struct {
    int block;
    uint32_t start, end, next;
    int y;
} line_t;

typedef struct {
    line_t v[MAXL];
    int n;
} lines_t;

static void collect(int block, uint32_t start, uint32_t end, uint32_t next, int y, void *arg)
{
    lines_t *l = arg;
    if (l->n < MAXL) {
        l->v[l->n++] = (line_t){block, start, end, next, y};
    }
}

static uint32_t cp_at(const char *t, uint32_t i, uint32_t *n)
{
    const unsigned char c = (unsigned char)t[i];
    if (c < 0x80) {
        *n = 1;
        return c;
    }
    if ((c & 0xE0) == 0xC0) {
        *n = 2;
        return ((uint32_t)(c & 0x1F) << 6) | (t[i + 1] & 0x3F);
    }
    *n = 3;
    return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(t[i + 1] & 0x3F) << 6) | (t[i + 2] & 0x3F);
}

static bool letter(uint32_t cp)
{
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') ||
           (cp >= 0xC0 && cp < 0x250 && cp != 0xD7 && cp != 0xF7);
}

static bool inner(uint32_t cp)
{
    return cp == '\'' || cp == 0x2019 || cp == 0xAD;
}

/* The words of [start, end) as the test sees them: runs of letters with apostrophes and soft
 * hyphens between letters, made whole where they run over the line's ends. */
static int words_of(const rd_block_t *b, uint32_t start, uint32_t end, char out[][64], int max)
{
    const char *t = b->text;
    /* code points of the whole block */
    static uint32_t cps[8192], at[8192];
    int ncp = 0;
    for (uint32_t i = 0, n; i < b->text_len && ncp < 8191; i += n) {
        at[ncp] = i;
        cps[ncp++] = cp_at(t, i, &n);
    }
    at[ncp] = b->text_len;
    int n = 0;
    for (int k = 0; k < ncp && n < max;) {
        if (at[k] < start || at[k] >= end || !letter(cps[k])) {
            k++;
            continue;
        }
        int s0 = k, e0 = k + 1;
        while (s0 > 0 && (letter(cps[s0 - 1]) || (inner(cps[s0 - 1]) && s0 > 1 && letter(cps[s0 - 2])))) {
            s0 -= letter(cps[s0 - 1]) ? 1 : 2;
        }
        while (e0 < ncp && (letter(cps[e0]) || (inner(cps[e0]) && e0 + 1 < ncp && letter(cps[e0 + 1])))) {
            e0 += letter(cps[e0]) ? 1 : 2;
        }
        snprintf(out[n++], 64, "%.*s", (int)(at[e0] - at[s0]), t + at[s0]);
        k = e0;
    }
    return n;
}

/* Sweeps a finger along the middle of each line, 2 px at a time, and checks the words it
 * finds are the line's words in order and the box is under the finger. */
static void sweep(const chap_t *c, const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *what,
                  int *splits)
{
    rd_chapter_pages_t pages;
    CHECK_EQ_INT(rd_layout_paginate_blocks(c->b, c->n, s, g, "en", &pages), 0);
    for (int p = 0; p < pages.npages; p++) {
        static lines_t l;
        l.n = 0;
        CHECK_EQ_INT(rd_layout_walk_blocks(c->b, c->n, &pages, p, s, g, "en", NULL, collect, &l), 0);
        for (int k = 0; k < l.n; k++) {
            const line_t *ln = &l.v[k];
            const rd_block_t *b = &c->b[ln->block];
            char want[64][64], got[64][64];
            const int nw = words_of(b, ln->start, ln->end, want, 64);
            int ng = 0;
            const int y = ln->y + 6;
            for (int x = 0; x < g->width; x += 2) {
                rd_word_hit_t h;
                const int rc = rd_layout_word_at_blocks(c->b, c->n, &pages, p, s, g, "en", x, y, &h);
                CHECK(rc >= 0);
                if (rc != 1) {
                    continue;
                }
                CHECK_EQ_INT(h.block, ln->block);
                CHECK(h.y == ln->y && h.h > 0 && h.w > 0);
                /* the finger is on the word or a few pixels beside it */
                if (x < h.x - 12 || x > h.x + h.w + 12) {
                    fprintf(stderr, "%s: finger at %d, box %d+%d for \"%s\"\n", what, x, h.x, h.w, h.word);
                    t_failures++;
                }
                if (!ng || strcmp(got[ng - 1], h.word) != 0) {
                    if (ng < 64) {
                        snprintf(got[ng++], 64, "%s", h.word);
                    }
                }
                if (h.start < ln->start || h.end > ln->end) {
                    (*splits)++; /* a word that runs over the line's edge, found whole */
                }
            }
            bool same = ng == nw;
            for (int i = 0; same && i < nw; i++) {
                same = strcmp(want[i], got[i]) == 0;
            }
            if (!same) {
                fprintf(stderr, "%s: page %d line %d: expected %d words, swept %d:", what, p, k, nw, ng);
                for (int i = 0; i < ng; i++) {
                    fprintf(stderr, " [%s]", got[i]);
                }
                fprintf(stderr, "\n  want:");
                for (int i = 0; i < nw; i++) {
                    fprintf(stderr, " [%s]", want[i]);
                }
                fprintf(stderr, "\n");
                t_failures++;
            }
        }
    }
    rd_layout_pages_free(&pages);
}

static const char *const TEXTS[] = {
    "The well-known house stood by the river's edge, quietly; nobody (not even Ma\xC3\xAFt\xC3\xA9) went in.",
    "Extraordinary responsibilities, unbelievable possibilities and photographic characterizations "
    "filled the international neighborhood every afternoon and every beautiful morning.",
    "She said \xE2\x80\x9CI don\xE2\x80\x99t know\xE2\x80\x9D \xE2\x80\x94 and left. Hy\xC2\xADphen\xC2\xAD" "ated "
    "in\xC2\xAD\xC2\xADter\xC2\xADna\xC2\xADtion\xC2\xAD" "al\xC2\xADi\xC2\xADza\xC2\xADtion words, 42 times.",
};

static void test_sweep(void)
{
    chap_t c = {0};
    add_block(&c, RD_BLK_H1, "Chapter One");
    for (int r = 0; r < 3; r++) {
        for (size_t i = 0; i < sizeof TEXTS / sizeof TEXTS[0]; i++) {
            add_block(&c, RD_BLK_PARA, TEXTS[i]);
        }
    }
    rd_page_geom_t g = t_geom();
    int splits = 0;
    for (int justify = 0; justify < 2; justify++) {
        for (int size = 0; size < RD_FONT_SIZES; size += 2) {
            rd_layout_settings_t s;
            rd_layout_settings_default(&s);
            s.justify = justify;
            s.size = (uint8_t)size;
            s.hyphenate = true;
            s.margin = (uint8_t)(size / 2);
            char what[64];
            snprintf(what, sizeof what, "justify %d size %d", justify, size);
            sweep(&c, &s, &g, what, &splits);
        }
    }
    CHECK(splits > 0); /* some words ran over a line's end and were still found whole */
    free_chap(&c);
}

static int hit(const chap_t *c, const rd_chapter_pages_t *p, const rd_layout_settings_t *s, const rd_page_geom_t *g,
               int x, int y, rd_word_hit_t *h)
{
    return rd_layout_word_at_blocks(c->b, c->n, p, 0, s, g, "en", x, y, h);
}

/* Finds the word containing `needle` on page 0 by sweeping, returns its hit. */
static bool find(const chap_t *c, const rd_chapter_pages_t *p, const rd_layout_settings_t *s, const rd_page_geom_t *g,
                 const char *word, rd_word_hit_t *out)
{
    static lines_t l;
    l.n = 0;
    rd_layout_walk_blocks(c->b, c->n, p, 0, s, g, "en", NULL, collect, &l);
    for (int k = 0; k < l.n; k++) {
        for (int x = 0; x < g->width; x += 2) {
            if (hit(c, p, s, g, x, l.v[k].y + 4, out) == 1 && !strcmp(out->word, word)) {
                return true;
            }
        }
    }
    return false;
}

static void test_details(void)
{
    chap_t c = {0};
    add_block(&c, RD_BLK_PARA, TEXTS[0]);
    add_block(&c, RD_BLK_PARA, "Second paragraph with a self-evident well-to-do word.");
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    s.para_spacing = true;
    rd_chapter_pages_t p;
    CHECK_EQ_INT(rd_layout_paginate_blocks(c.b, c.n, &s, &g, "en", &p), 0);
    rd_word_hit_t h;
    CHECK(find(&c, &p, &s, &g, "well", &h));
    CHECK_EQ_STR(h.compound, "well-known");
    CHECK(find(&c, &p, &s, &g, "river's", &h));
    CHECK_EQ_STR(h.compound, "river's");
    CHECK(find(&c, &p, &s, &g, "Ma\xC3\xAFt\xC3\xA9", &h));
    CHECK(find(&c, &p, &s, &g, "to", &h));
    CHECK_EQ_STR(h.compound, "well-to-do");
    /* margins, above the text and the gap between the paragraphs: nothing */
    CHECK_EQ_INT(hit(&c, &p, &s, &g, 2, h.y + 4, &h), 0);
    CHECK_EQ_INT(hit(&c, &p, &s, &g, g.width - 2, 60, &h), 0);
    CHECK_EQ_INT(hit(&c, &p, &s, &g, 200, 1, &h), 0);
    static lines_t l;
    l.n = 0;
    rd_layout_walk_blocks(c.b, c.n, &p, 0, &s, &g, "en", NULL, collect, &l);
    int gap_y = -1;
    for (int k = 1; k < l.n; k++) {
        if (l.v[k].block != l.v[k - 1].block) {
            gap_y = l.v[k].y - 3; /* just above the second paragraph's first line */
        }
    }
    CHECK(gap_y > 0);
    CHECK_EQ_INT(hit(&c, &p, &s, &g, 200, gap_y, &h), 0);
    CHECK_EQ_INT(hit(&c, &p, &s, &g, 200, g.height - 10, &h), 0); /* the footer */
    /* a bad page */
    CHECK_EQ_INT(rd_layout_word_at_blocks(c.b, c.n, &p, 5, &s, &g, "en", 100, 100, &h), -1);
    rd_layout_pages_free(&p);
    free_chap(&c);
}

/* Through a converted book, as the reader calls it. */
static void test_book(void)
{
    char dir[512];
    rd_book_t *b = t_open("basic.epub", dir, sizeof(dir));
    CHECK(b != NULL);
    if (!b) {
        return;
    }
    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    int found = 0;
    for (int sp = 0; sp < rd_book_spine_count(b) && sp < 3; sp++) {
        rd_chapter_pages_t pages;
        if (rd_layout_chapter(b, NULL, sp, &s, &g, &pages) != 0) {
            continue;
        }
        for (int y = 40; y < 900; y += 37) {
            rd_word_hit_t h;
            const int rc = rd_layout_word_at(b, &pages, sp, 0, &s, &g, 270, y, &h);
            CHECK(rc >= 0);
            if (rc == 1) {
                found++;
                CHECK(h.word[0] != 0 && h.w > 0 && y >= h.y && y < h.y + h.h);
            }
        }
        rd_word_hit_t h;
        CHECK_EQ_INT(rd_layout_word_at(b, &pages, sp, pages.npages, &s, &g, 270, 100, &h), -1);
        rd_layout_pages_free(&pages);
    }
    CHECK(found > 10);
    rd_book_close(b);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    test_sweep();
    test_details();
    test_book();
    T_DONE();
}
