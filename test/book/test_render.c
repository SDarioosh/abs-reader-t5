/* Renders pages to PNG for a look (RD_RENDER_DIR, default <work>/render): each font family and
 * size, plus a few formatting variants. Checks only that drawing works; the pictures are for
 * people (docs/TESTING.md). */
#include <stdlib.h>

#include "epdiy.h"
#include "testutil.h"

static uint8_t fb[HOST_FB_W * HOST_FB_H];

static void render(rd_book_t *b, const char *dir, const char *tag, const rd_layout_settings_t *s, int spine,
                   int page)
{
    rd_page_geom_t g = t_geom();
    rd_chapter_pages_t pages;
    CHECK_EQ_INT(rd_layout_chapter(b, NULL, spine, s, &g, &pages), 0);
    if (page >= pages.npages) {
        page = pages.npages - 1;
    }
    rd_pos_t at = pages.starts[page];
    char footer[160];
    snprintf(footer, sizeof(footer), "%s\t%d%%", spine == 1 ? "Chapter One" : "A Long Chapter With a Title That Is Far Too Long for the Footer Line",
             (int)(rd_book_progress_of(b, &at) * 100 + 0.5));
    memset(fb, 255, sizeof(fb));
    host_glyph_missing = 0;
    host_fb_outside = 0;
    CHECK_EQ_INT(rd_layout_render(b, &pages, spine, page, s, &g, fb, footer), 0);
    CHECK_EQ_INT(host_glyph_missing, 0);
    CHECK_EQ_INT(host_fb_outside, 0);
    char path[700];
    snprintf(path, sizeof(path), "%s/%s-ch%d-p%d.png", dir, tag, spine, page);
    CHECK_EQ_INT(t_write_png(path, fb, HOST_FB_W, HOST_FB_H), 0);
    rd_layout_pages_free(&pages);
}

int main(int argc, char **argv)
{
    t_setup(argc, argv);
    const char *env = getenv("RD_RENDER_DIR");
    char dir[600];
    snprintf(dir, sizeof(dir), "%s", env ? env : "render");
    if (!env) {
        snprintf(dir, sizeof(dir), "%s/render", t_work);
    }
    t_mkdir_p(dir);
    char cache[512];
    rd_book_t *b = t_open("basic.epub", cache, sizeof(cache));
    CHECK(b != NULL);
    if (!b) {
        T_DONE();
    }
    const char *fam[2] = {"serif", "sans"};
    for (int f = 0; f < 2; f++) {
        for (int z = 0; z < RD_FONT_SIZES; z++) {
            rd_layout_settings_t s;
            rd_layout_settings_default(&s);
            s.family = (uint8_t)f;
            s.size = (uint8_t)z;
            char tag[64];
            snprintf(tag, sizeof(tag), "%s-size%d", fam[f], z);
            render(b, dir, tag, &s, 1, 0);
            render(b, dir, tag, &s, 1, 1);
            render(b, dir, tag, &s, 2, 3);
        }
    }
    rd_layout_settings_t s;
    rd_layout_settings_default(&s);
    s.para_spacing = true;
    s.justify = false;
    s.margin = 2;
    render(b, dir, "serif-ragged-spaced-wide", &s, 2, 1);
    rd_layout_settings_default(&s);
    s.line_spacing = 100;
    s.margin = 0;
    render(b, dir, "serif-tight", &s, 2, 1);
    s.line_spacing = 175;
    s.family = RD_FONT_SANS;
    render(b, dir, "sans-loose", &s, 1, 2);
    rd_book_close(b);

    /* every page of the picture book, at medium and wide margins */
    b = t_open("images.epub", cache, sizeof(cache));
    CHECK(b != NULL);
    for (int m = 1; b && m <= 2; m += 1) {
        rd_layout_settings_default(&s);
        s.margin = (uint8_t)m;
        rd_page_geom_t g = t_geom();
        for (int spine = 0; spine < rd_book_spine_count(b); spine++) {
            rd_chapter_pages_t pages;
            CHECK_EQ_INT(rd_layout_chapter(b, NULL, spine, &s, &g, &pages), 0);
            for (int p = 0; p < pages.npages; p++) {
                char tag[64];
                snprintf(tag, sizeof(tag), "pictures-margin%d", m);
                render(b, dir, tag, &s, spine, p);
            }
            rd_layout_pages_free(&pages);
        }
    }
    rd_book_close(b);
    printf("pages written to %s\n", dir);
    T_DONE();
}
