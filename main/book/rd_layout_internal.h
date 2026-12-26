/* Test hook into the layout (not a public API). */
#pragma once

#include "rd_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Called for each line of a page, in order: the block, the text [start, end) drawn, where the
 * next line starts, and the line's top y on the screen. */
typedef void (*rd_line_cb)(int block, uint32_t start, uint32_t end, uint32_t next, int y, void *arg);

/* Walks page `page` like rd_layout_render (drawing only when fb is not NULL) and reports its
 * lines. Returns 0; -1 on error; -2 if the page ran out of room before reaching the next
 * page's start (a page table that doesn't match the layout). */
int rd_layout_walk(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                   const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb, const char *footer,
                   rd_line_cb cb, void *arg);

/* The same over blocks made by a test (no book or cache): paginate them with the book
 * language lang, and walk page `page` of the result. */
int rd_layout_paginate_blocks(const rd_block_t *blocks, int nblocks, const rd_layout_settings_t *s,
                              const rd_page_geom_t *g, const char *lang, rd_chapter_pages_t *out);
int rd_layout_walk_blocks(const rd_block_t *blocks, int nblocks, const rd_chapter_pages_t *pages, int page,
                          const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *lang, uint8_t *fb,
                          rd_line_cb cb, void *arg);

/* rd_layout_word_at over blocks made by a test. */
int rd_layout_word_at_blocks(const rd_block_t *blocks, int nblocks, const rd_chapter_pages_t *pages, int page,
                             const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *lang, int x, int y,
                             rd_word_hit_t *out);

#ifdef __cplusplus
}
#endif
