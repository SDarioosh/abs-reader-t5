/* rd_jpeg_decode_grey() on the host, with libjpeg (libjpeg-turbo): the stand-in for the
 * device's ROM TJpgDec + built-in decoder (main/cover/rd_jpeg_esp.c). Same contract: the
 * header is probed first (progressive and other non-baseline JPEGs fail the same way as on
 * the device), the reduction is chosen by rd_jpeg_pick_scale, the output is 8-bit grey. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

#include "rd_jpeg.h"

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jump;
} err_mgr_t;

static void on_error(j_common_ptr cinfo)
{
    err_mgr_t *e = (err_mgr_t *)cinfo->err;
    longjmp(e->jump, 1);
}

static void on_message(j_common_ptr cinfo)
{
    (void)cinfo; /* warnings (a truncated file) are judged by the result, not printed */
}

int rd_jpeg_decode_grey(const uint8_t *jpg, size_t len, int box_w, int box_h, rd_grey_t *out)
{
    memset(out, 0, sizeof(*out));
    rd_jpeg_info_t info;
    const int pe = rd_jpeg_probe(jpg, len, &info);
    if (pe) {
        return pe;
    }
    struct jpeg_decompress_struct cinfo;
    err_mgr_t jerr;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = on_error;
    jerr.pub.output_message = on_message;
    uint8_t *volatile px = NULL;
    if (setjmp(jerr.jump)) {
        jpeg_destroy_decompress(&cinfo);
        free(px);
        return RD_JPEG_E_FORMAT;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, jpg, (unsigned long)len);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return RD_JPEG_E_FORMAT;
    }
    const int scale = rd_jpeg_pick_scale((int)cinfo.image_width, (int)cinfo.image_height, box_w, box_h);
    cinfo.scale_num = 1;
    cinfo.scale_denom = 1u << scale;
    cinfo.out_color_space = JCS_GRAYSCALE;
    jpeg_start_decompress(&cinfo);
    const int w = (int)cinfo.output_width, h = (int)cinfo.output_height;
    px = rd_cover_malloc((size_t)w * (size_t)h);
    if (!px) {
        jpeg_destroy_decompress(&cinfo);
        return RD_JPEG_E_NOMEM;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = px + (size_t)cinfo.output_scanline * w;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    const long warnings = jerr.pub.num_warnings;
    jpeg_destroy_decompress(&cinfo);
    if (warnings > 0) {
        free(px);
        return RD_JPEG_E_FORMAT; /* "premature end of data" and the like: the device fails too */
    }
    out->w = w;
    out->h = h;
    out->px = px;
    return RD_JPEG_OK;
}
