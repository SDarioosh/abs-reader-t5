/* PNG to 8-bit grey, for pictures inside books (main/book/rd_images.c). Same contract as
 * rd_jpeg_decode_grey (rd_jpeg.h): the output is reduced while decoding, so a big picture
 * never needs its full size in memory.
 *
 * Supported: every PNG colour type (grey, grey + alpha, RGB, RGBA, palette) at every bit depth
 * (1, 2, 4, 8, 16), tRNS transparency, and Adam7 interlacing (for pictures up to
 * RD_PNG_MAX_INTERLACED pixels, which need a full-size grey buffer). Transparent pixels are
 * composited on white, the page colour. Ancillary chunks (gamma, colour profiles, text) are
 * ignored; chunk CRCs are not checked (the zip entry's CRC already was).
 *
 * Memory: the IDAT stream is inflated with miniz's tinfl through a 32 KB circular window
 * and unfiltered a row at a time (two rows of the source), and every `r` source rows are
 * box-averaged into one output row, r being the largest whole reduction that keeps the
 * output at least the size fitted into box_w x box_h. Big buffers come from rd_cover_malloc
 * (PSRAM on the device). Pure C: built on the host and the device. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "rd_jpeg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RD_PNG_MAX_DIM 8192
/* Source pixels a picture may have: decoding time grows with it (about 1 s per 8 M pixels
 * on the device is a guess, to be measured), memory does not. */
#define RD_PNG_MAX_PIXELS (24u * 1024u * 1024u)
/* Interlaced pictures are put together at full size before they are reduced. */
#define RD_PNG_MAX_INTERLACED (4u * 1024u * 1024u)

/* Size from the IHDR. RD_JPEG_OK, or RD_JPEG_E_FORMAT (not a PNG) / RD_JPEG_E_UNSUPPORTED. */
int rd_png_probe(const uint8_t *png, size_t len, int *w, int *h);

/* Decodes to grey, reduced by the largest whole factor that keeps the image at least the size
 * fitted into box_w x box_h. Returns an rd_jpeg_err_t (RD_JPEG_E_TOO_BIG beyond the limits
 * above); out->px is from rd_cover_malloc, free it with rd_grey_free. */
int rd_png_decode_grey(const uint8_t *png, size_t len, int box_w, int box_h, rd_grey_t *out);

/* The reduction both decoders of book pictures use for a w x h source and a box: the largest
 * whole r with ceil(w / r) and ceil(h / r) still covering the fitted size (at least 1). */
int rd_png_pick_reduce(int w, int h, int box_w, int box_h);

#ifdef __cplusplus
}
#endif
