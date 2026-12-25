/* Text layout: chapter blocks -> pages for one set of formatting options, and drawing a page
 * into the epdiy framebuffer. Pure C over epdiy's font structs (EpdFont); on the host the
 * tests use test/host/epdiy.h (a stand-in, as in Athena's PDA tests) and render pages to PNG.
 *
 * Page tables are cached per chapter and settings hash in the book's cache dir
 * ("pages-<hash>-<spine>.pg"), so reopening a book or turning back a chapter is instant. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "epdiy.h"
#include "rd_book.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RD_FONT_SERIF = 0, RD_FONT_SANS = 1 } rd_font_family_t;
#define RD_FONT_SIZES 5

typedef struct {
    uint8_t family;        /* rd_font_family_t */
    uint8_t size;          /* 0..RD_FONT_SIZES-1 */
    uint8_t line_spacing;  /* percent: 100, 115, 130, 150, 175 */
    uint8_t margin;        /* 0 small, 1 medium, 2 large */
    bool justify;
    bool para_spacing;     /* true: blank line between paragraphs, false: first-line indent */
    bool hyphenate;        /* English hyphenation where a line would stretch badly (rd_hyph.c) */
} rd_layout_settings_t;

void rd_layout_settings_default(rd_layout_settings_t *s);
uint32_t rd_layout_settings_hash(const rd_layout_settings_t *s);

/* The four styles of one family at one size (main/fonts/reader_fonts.c). */
typedef struct {
    const EpdFont *regular, *bold, *italic, *bold_italic;
} rd_font_set_t;
/* Supplied by the font table (device: compiled-in fonts; host: test fonts). */
const rd_font_set_t *rd_reader_fonts(uint8_t family, uint8_t size);

/* The text area: the page minus margins and the footer line (book progress). */
typedef struct {
    int width, height;     /* screen in pixels, portrait 540 x 960 */
    int footer_height;     /* reserved at the bottom for page number / percent */
} rd_page_geom_t;

/* A page starts at a position; the last page of a chapter ends at the chapter's end. */
typedef struct {
    rd_pos_t *starts;      /* page i starts at starts[i] (spine is the chapter) */
    int npages;
} rd_chapter_pages_t;

/* Paginate chapter `spine` (loading cache if present, else laying out and saving it). */
int rd_layout_chapter(rd_book_t *b, const char *cache_dir, int spine, const rd_layout_settings_t *s,
                      const rd_page_geom_t *g, rd_chapter_pages_t *out);
void rd_layout_pages_free(rd_chapter_pages_t *p);
/* Page index in a paginated chapter that contains pos (the last page starting at or before). */
int rd_layout_page_of(const rd_chapter_pages_t *p, const rd_pos_t *pos);

/* Draw page `page` of chapter `spine` into fb (epdiy 4-bit framebuffer, already cleared,
 * drawn in the rotated portrait frame through epdiy's draw calls). footer: drawn as
 * given at the bottom (e.g. "Chapter 3 · 42%"), NULL for none. */
int rd_layout_render(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                     const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb,
                     const char *footer);

/* The word under a finger at (x, y) on a page as rd_layout_render draws it: the letters
 * around the nearest letter on that line (a few pixels beside a word still count), whole
 * also where the line breaks inside it. word: as in the book (soft hyphens, curly
 * apostrophes); compound: the hyphen-joined words around it ("well-known"), the same as
 * word when there are none. The box is the word's part on the touched line. */
typedef struct {
    int block;
    uint32_t start, end;   /* the word's bytes in the block's text */
    uint32_t cstart, cend; /* the compound's */
    int x, y, w, h;        /* screen box */
    char word[64], compound[64];
} rd_word_hit_t;
/* 1 found, 0 no word there (a margin, a picture, between paragraphs), -1 error. */
int rd_layout_word_at(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                      const rd_layout_settings_t *s, const rd_page_geom_t *g, int x, int y, rd_word_hit_t *out);

/* A footer drawn as a thin bar of the book's progress (0..1) across the text column, with a
 * tick at each of `marks` (chapter starts, 0..1); right: text at the right end (a low
 * battery), NULL for none. Draws into the footer strip of a page rendered without a footer. */
void rd_layout_footer_bar(const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb, double progress,
                          const double *marks, int nmarks, const char *right);

/* Text settings preview: lays the blocks out with settings s in the page's own column (its
 * margins) between y0 and y1, as English text, and draws them; lines that don't fit are left
 * out. Returns 0, -1 when the area is too small. */
int rd_layout_preview(const rd_layout_settings_t *s, const rd_page_geom_t *g, const rd_block_t *blocks, int nblocks,
                      int y0, int y1, uint8_t *fb);

/* Byte offset of p's text in its chapter (0..rd_book_spine_size): pages' sizes, time left. */
uint32_t rd_layout_text_offset(rd_book_t *b, const rd_pos_t *p);

#ifdef __cplusplus
}
#endif
