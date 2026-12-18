/* Host stand-in for the parts of epdiy (vroland/epdiy 2.x) that the reader's layout and drawing
 * use, so host tests can render pages into a plain 8-bit portrait image. Adapted from the
 * owner's Athena PDA host tests (firmware/pda/test/host). The font types are epdiy's own
 * (epd_internals.h, included from the vendored component), so the generated font headers in
 * main/fonts/ compile and load unchanged; the drawing calls are written from epdiy's public API. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "../../components/epdiy/src/epd_internals.h" /* EpdGlyph, EpdUnicodeInterval, EpdFont */

typedef struct {
    int x, y, width, height;
} EpdRect;

enum EpdDrawError {
    EPD_DRAW_SUCCESS = 0x0,
    EPD_DRAW_STRING_INVALID = 0x4,
    EPD_DRAW_NO_DRAWABLE_CHARACTERS = 0x8,
    EPD_DRAW_FAILED_ALLOC = 0x10,
    EPD_DRAW_GLYPH_FALLBACK_FAILED = 0x20,
};

enum EpdFontFlags {
    EPD_DRAW_BACKGROUND = 0x1,
    EPD_DRAW_ALIGN_LEFT = 0x2,
    EPD_DRAW_ALIGN_RIGHT = 0x4,
    EPD_DRAW_ALIGN_CENTER = 0x8,
};

/* Same layout as epdiy.h's EpdFontProperties. */
typedef struct {
    uint8_t fg_color : 4;
    uint8_t bg_color : 4;
    uint32_t fallback_glyph;
    enum EpdFontFlags flags;
} EpdFontProperties;

EpdFontProperties epd_font_properties_default(void);
const EpdGlyph *epd_get_glyph(const EpdFont *font, uint32_t code_point);
enum EpdDrawError epd_write_string(const EpdFont *font, const char *string, int *cursor_x, int *cursor_y,
                                   uint8_t *framebuffer, const EpdFontProperties *properties);
void epd_draw_hline(int x, int y, int length, uint8_t color, uint8_t *framebuffer);
void epd_fill_rect(EpdRect rect, uint8_t color, uint8_t *framebuffer);
void epd_draw_rect(EpdRect rect, uint8_t color, uint8_t *framebuffer);
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t *framebuffer);
void epd_draw_line(int x0, int y0, int x1, int y1, uint8_t color, uint8_t *framebuffer);
void epd_draw_circle(int x, int y, int r, uint8_t color, uint8_t *framebuffer);
void epd_fill_circle(int x, int y, int r, uint8_t color, uint8_t *framebuffer);

/* Host only: the image is HOST_FB_W x HOST_FB_H bytes, one per pixel (0 black .. 255 white),
 * portrait as the UI draws it. Pixels drawn outside it are counted, not drawn; so are
 * characters that had no glyph and no fallback glyph, and glyphs drawn (for tests). */
#define HOST_FB_W 540
#define HOST_FB_H 960
extern int host_fb_outside;
extern int host_glyph_missing;
extern long host_glyphs_drawn;
