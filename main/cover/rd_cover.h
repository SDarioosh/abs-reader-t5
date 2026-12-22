/* Cover art: from a JPEG to pre-rendered 16-grey images on the SD card, ready to copy into
 * the framebuffer (docs/DESIGN.md "Cover art").
 *
 * The pipeline (rd_cover_make): decode to grey (rd_jpeg.h, reduced by 1/2..1/8 while
 * decoding when the target is much smaller), stretch the levels a little and lift the
 * mid-tones for e-paper, resample to the target box (aspect kept, area averaging when
 * shrinking, bilinear when growing), and Floyd-Steinberg dither to 16 levels.
 *
 * The file format (.rdc), little-endian:
 *
 *   offset  size  field
 *   0       4     magic "RDC4"
 *   4       2     width in pixels (1..2048)
 *   6       2     height in pixels (1..2048)
 *   8       1     version, 1
 *   9       1     bits per pixel, 4
 *   10      2     reserved, 0
 *   12      ...   height rows of (width + 1) / 2 bytes, top row first
 *
 * Each row byte holds two pixels in epdiy's framebuffer order: the even (left) pixel in the
 * low nibble, the odd (right) pixel in the high nibble; 0 is black, 15 white. A row with an
 * odd width ends with a 0xF high nibble. Pure C (stdio); built on the host and the device. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rd_jpeg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RD_COVER_MAGIC "RDC4"
#define RD_COVER_HEADER 12
#define RD_COVER_MAX_DIM 2048

typedef enum {
    RD_COVER_OK = 0,
    /* rd_jpeg_err_t values (-1..-4) pass through */
    RD_COVER_E_IO = -10,     /* file missing, unreadable or not written */
    RD_COVER_E_BADFILE = -11, /* not an .rdc file, or a damaged one */
    RD_COVER_E_ARG = -12,
} rd_cover_err_t;

typedef struct rd_cover_img {
    int w, h;
    uint8_t *px; /* h rows of rd_cover_stride(w) bytes */
} rd_cover_img_t;

/* One rendition of a cover: where it goes and the box it is fitted into. */
typedef struct {
    const char *path;
    int box_w, box_h;
} rd_cover_target_t;

static inline int rd_cover_stride(int w)
{
    return (w + 1) / 2;
}

/* Pixel value 0..15 at x, y. */
static inline uint8_t rd_cover_get(const rd_cover_img_t *img, int x, int y)
{
    const uint8_t b = img->px[y * rd_cover_stride(img->w) + x / 2];
    return (x & 1) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0F);
}

/* Largest w x h with the aspect of src_w x src_h inside box_w x box_h (at least 1 x 1). */
void rd_cover_fit(int src_w, int src_h, int box_w, int box_h, int *w, int *h);

/* Tone, resample and dither src into a new image fitted into box_w x box_h. */
int rd_cover_render(const rd_grey_t *src, int box_w, int box_h, rd_cover_img_t *out);

/* src at half its width and height (rounded up), each pixel the mean of the 2 x 2 it covers:
 * the book screen's cover as a library-sized one without a JPEG decode. */
int rd_cover_half(const rd_cover_img_t *src, rd_cover_img_t *out);

/* Write through path + ".tmp" and a rename. */
int rd_cover_save(const char *path, const rd_cover_img_t *img);
int rd_cover_load(const char *path, rd_cover_img_t *img);
void rd_cover_free(rd_cover_img_t *img);

/* The edges that bars would touch are mostly dark: the top and bottom rows (bars above and
 * below) or the left and right columns (bars at the sides). */
bool rd_cover_edges_dark(const rd_cover_img_t *img, bool top_bottom);

/* Decode a JPEG once and write each target (the decode is reduced for the largest one).
 * Returns RD_COVER_OK when every target was written, else the first error. */
int rd_cover_make(const uint8_t *jpg, size_t len, const rd_cover_target_t *targets, int n);
/* The same from a JPEG file (at most 4 MB). */
int rd_cover_make_file(const char *jpg_path, const rd_cover_target_t *targets, int n);

const char *rd_cover_err_str(int err);

#ifdef __cplusplus
}
#endif
