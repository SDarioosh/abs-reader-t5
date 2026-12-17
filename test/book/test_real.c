/* A real EPUB (not committed): converts it, paginates every chapter with the default settings,
 * checks page starts, CFI round trips and progress, renders a few pages, and prints timings.
 *   test_book_real <book.epub> <work dir> [<png dir>] */
#include <stdlib.h>

#include "epdiy.h"
#include "testutil.h"

static uint8_t fb[HOST_FB_W * HOST_FB_H];

static bool progress_cb(int done, int total, void *arg)
{
    (void)arg;
    (void)done;
    (void)total;
    return true;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s book.epub work-dir [png-dir]\n", argv[0]);
        return 2;
    }
    const char *epub = argv[1];
    char *targs[] = {argv[0], (char *)".", argv[2]};
    t_setup(3, targs);
    const char *pngdir = argc > 3 ? argv[3] : NULL;
    if (pngdir) {
        t_mkdir_p(pngdir);
    }
    char cache[600], err[128] = "";
    snprintf(cache, sizeof(cache), "%s/cache", t_work);
    double t0 = t_now();
    int r = rd_book_convert(epub, cache, progress_cb, NULL, err, sizeof(err));
    double t1 = t_now();
    CHECK_EQ_INT(r, 0);
    if (r != 0) {
        fprintf(stderr, "convert: %s\n", err);
        T_DONE();
    }
    rd_book_t *b = rd_book_open(cache);
    CHECK(b != NULL);
    if (!b) {
        T_DONE();
    }
    const rd_toc_entry_t *toc;
    int ntoc = rd_book_toc(b, &toc);
    uint32_t total = 0;
    int nblocks = 0;
    for (int s = 0; s < rd_book_spine_count(b); s++) {
        total += rd_book_spine_size(b, s);
        const rd_block_t *bl;
        int n = rd_book_load_chapter(b, s, &bl);
        CHECK(n >= 0);
        nblocks += n > 0 ? n : 0;
    }
    printf("\"%s\" by %s: %d spine items, %d TOC entries, %d blocks, %u text bytes\n", rd_book_title(b),
           rd_book_author(b), rd_book_spine_count(b), ntoc, nblocks, (unsigned)total);
    printf("convert: %.0f ms (host)\n", (t1 - t0) * 1000);

    rd_page_geom_t g = t_geom();
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    int pages_total = 0, rendered = 0;
    double worst = 0, sum = 0, render_ms = 0;
    uint32_t worst_size = 0;
    for (int sp = 0; sp < rd_book_spine_count(b); sp++) {
        rd_chapter_pages_t pages;
        double a = t_now();
        CHECK_EQ_INT(rd_layout_chapter(b, NULL, sp, &s, &g, &pages), 0);
        double d = t_now() - a;
        sum += d;
        if (d > worst) {
            worst = d;
            worst_size = rd_book_spine_size(b, sp);
        }
        pages_total += pages.npages;
        for (int p = 1; p < pages.npages; p++) {
            const rd_pos_t *x = &pages.starts[p - 1], *y = &pages.starts[p];
            CHECK(y->block > x->block || (y->block == x->block && y->offset > x->offset));
        }
        /* each page start: CFI -> same block (or the first one sharing its element path) */
        const rd_block_t *bl;
        rd_book_load_chapter(b, sp, &bl);
        for (int p = 0; p < pages.npages; p++) {
            char cfi[300];
            rd_pos_t q;
            rd_book_cfi_of(b, &pages.starts[p], cfi, sizeof(cfi));
            double pr = rd_book_progress_of(b, &pages.starts[p]);
            CHECK(rd_book_pos_of_cfi(b, cfi, pr, &q));
            CHECK(q.spine == sp && q.block <= pages.starts[p].block);
        }
        if (pages.npages > 2 && rendered < 12 && rd_book_spine_size(b, sp) > 2000) {
            /* the chapter's first page (heading) and a plain text page */
            for (int pg = 0; pg < 2; pg++) {
                memset(fb, 255, sizeof(fb));
                host_glyph_missing = 0;
                double ra = t_now();
                CHECK_EQ_INT(rd_layout_render(b, &pages, sp, pg, &s, &g, fb, rd_book_title(b)), 0);
                render_ms += (t_now() - ra) * 1000;
                CHECK_EQ_INT(host_glyph_missing, 0);
                if (pngdir) {
                    char path[800];
                    snprintf(path, sizeof(path), "%s/real-ch%d-p%d.png", pngdir, sp, pg);
                    t_write_png(path, fb, HOST_FB_W, HOST_FB_H);
                }
                rendered++;
            }
        }
        rd_layout_pages_free(&pages);
    }
    printf("paginate all: %.0f ms, %d pages; slowest chapter %.1f ms (%u bytes); render %.1f ms/page (host)\n",
           sum * 1000, pages_total, worst * 1000, (unsigned)worst_size, rendered ? render_ms / rendered : 0);
    rd_book_close(b);
    T_DONE();
}
