/* JPEG to 8-bit grey for the cover pipeline (rd_cover.h).
 *
 * Audiobookshelf serves covers as JPEG or WebP; the reader always asks for JPEG
 * (GET /api/items/:id/cover?width=W&format=jpeg). ABS resizes with ffmpeg, which writes
 * baseline JPEGs: 4:2:0 for covers that were JPEGs, and its 4:4:4 layout (every component
 * sampled 1x2) for PNG covers. Only the luminance is needed, since the panel is grey.
 *
 * Three decoders sit behind one call, rd_jpeg_decode_grey():
 * - on the device (rd_jpeg_esp.c), the ESP32-S3 ROM's TJpgDec for what it supports (baseline,
 *   three components, 4:4:4 / 4:2:2 / 4:2:0 with 1x1 chroma), and the small built-in decoder
 *   below for everything else that is baseline (ffmpeg's 1x2 layout, greyscale JPEGs);
 * - on the host (test/host/rd_jpeg_libjpeg.c), libjpeg.
 * Progressive, arithmetic-coded, 12-bit, lossless and CMYK JPEGs fail cleanly with
 * RD_JPEG_E_UNSUPPORTED everywhere (the UI then shows the placeholder).
 *
 * All decoders reduce by 1/2, 1/4 or 1/8 while decoding (the largest reduction that keeps
 * the image at least as big as the fitted size in box_w x box_h, rd_jpeg_pick_scale), so a
 * 540 px cover becomes a thumbnail cheaply. Pure C: built on the host and the device. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RD_JPEG_OK = 0,
    RD_JPEG_E_FORMAT = -1,      /* not a JPEG, damaged or truncated */
    RD_JPEG_E_UNSUPPORTED = -2, /* progressive, arithmetic, 12-bit, CMYK, ... */
    RD_JPEG_E_NOMEM = -3,
    RD_JPEG_E_TOO_BIG = -4,     /* wider or taller than RD_JPEG_MAX_DIM */
} rd_jpeg_err_t;

#define RD_JPEG_MAX_DIM 8192

/* 8-bit grey, 0 black .. 255 white, rows of w bytes. */
typedef struct {
    int w, h;
    uint8_t *px;
} rd_grey_t;

typedef struct {
    int width, height;   /* the full image */
    int ncomp;           /* 1 grey, 3 YCbCr */
    uint8_t sof;         /* 0xC0 baseline, 0xC1 extended, 0xC2 progressive, ... */
    uint8_t sampling[4]; /* H << 4 | V per component, in frame order */
    uint8_t qt_id[4];
    bool progressive;
} rd_jpeg_info_t;

/* Reads the headers up to the frame (SOF): size, components, sampling. RD_JPEG_OK, or
 * RD_JPEG_E_FORMAT / RD_JPEG_E_UNSUPPORTED (info is filled as far as it was read). */
int rd_jpeg_probe(const uint8_t *jpg, size_t len, rd_jpeg_info_t *info);

/* The ROM TJpgDec (R0.01) takes this one: SOF0, three components, Y sampled 1x1, 2x1 or
 * 2x2 and both chroma 1x1, quantisation table ids 0..3. */
bool rd_jpeg_rom_compatible(const rd_jpeg_info_t *info);

/* Reduction 0..3 (1, 1/2, 1/4, 1/8) for an image of w x h that will be fitted into
 * box_w x box_h: the largest one that keeps the decoded image at least the fitted size. */
int rd_jpeg_pick_scale(int w, int h, int box_w, int box_h);
/* Size after reduction by 2^scale: rounded up, as libjpeg and the built-in decoder do. */
int rd_jpeg_scaled(int n, int scale);

/* The built-in decoder: baseline (SOF0/SOF1, 8-bit, Huffman), 1 or 3 components, any
 * sampling factors 1..4, restart intervals; luminance only (the chroma blocks are skipped).
 * Fills out (out->px malloc'd, PSRAM on the device; free with rd_grey_free). */
int rd_jpeg_decode_builtin(const uint8_t *jpg, size_t len, int box_w, int box_h, rd_grey_t *out);

/* The platform's decoder (see above). Same contract as rd_jpeg_decode_builtin. */
int rd_jpeg_decode_grey(const uint8_t *jpg, size_t len, int box_w, int box_h, rd_grey_t *out);

void rd_grey_free(rd_grey_t *g);
const char *rd_jpeg_err_str(int err);

/* Big buffers: PSRAM on the device, malloc on the host. */
void *rd_cover_malloc(size_t n);

#ifdef __cplusplus
}
#endif
