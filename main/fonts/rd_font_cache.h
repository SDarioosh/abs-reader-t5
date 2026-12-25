/* Glyphs unpacked once (docs/DESIGN.md "Drawing text").
 *
 * The fonts are stored zlib-compressed (fontconvert.py --compress), and epdiy inflates a glyph
 * every time it draws one: two mallocs (an 11 KB inflater state, the bitmap) and an inflate per
 * character, about 1,500 of them on a page of book text. rd_font_write() draws with a copy of the
 * font whose glyphs are unpacked into PSRAM the first time each one is drawn, so later pages
 * only copy pixels. Only the glyphs used take memory (a book in English touches a fraction of
 * each font), within a fixed budget; the least recently drawn font gives its glyphs back when
 * that runs out.
 *
 * Draws exactly what epd_write_string() draws with the original font. Glyph lookups and
 * metrics (epd_get_glyph, advances, gfx_fallback's font identities) keep using the original
 * fonts: only the drawing call goes through here. If memory runs out, it draws with the
 * original font. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "epdiy.h"

/* epd_write_string(f, ...) with f's glyphs unpacked once. */
enum EpdDrawError rd_font_write(const EpdFont *f, const char *s, int *cursor_x, int *cursor_y, uint8_t *fb,
                                const EpdFontProperties *props);

typedef struct {
    int fonts;          /* fonts with unpacked glyphs */
    long glyphs;        /* glyphs unpacked, all fonts */
    size_t bytes;       /* memory held (bitmaps and glyph tables) */
    long unpacks;       /* glyphs inflated since boot (or the last reset) */
    long fallbacks;     /* calls drawn with the original font (out of memory) */
    long evictions;     /* fonts that gave their glyphs back to stay within the budget */
} rd_font_cache_stats_t;

void rd_font_cache_stats(rd_font_cache_stats_t *st);

/* Frees everything (tests; also safe on the device, e.g. before a big allocation). */
void rd_font_cache_reset(void);

/* Tests: the memory budget in bytes (0 = the default). */
void rd_font_cache_set_budget(size_t bytes);
