/* rd_jpeg_decode_grey() on the device: the ESP32-S3 ROM's TJpgDec (ChaN, R0.01: RGB888
 * output, 1/2/4/8 reduction) for the layouts it supports, the built-in decoder (rd_jpeg.c)
 * for the other baseline ones. The ROM decoder's work area (~3 KB) is a heap block in
 * internal RAM, not on the caller's stack; the output goes to PSRAM. */
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_caps.h"
#include "rd_jpeg.h"

#if ESP_ROM_HAS_JPEG_DECODE
#include "esp32s3/rom/tjpgd.h"
#endif

static const char *TAG = "jpeg";

/* Set to 0 to decode everything with the built-in decoder (for comparison on the device). */
#ifndef RD_JPEG_USE_ROM
#define RD_JPEG_USE_ROM 1
#endif

#if ESP_ROM_HAS_JPEG_DECODE && RD_JPEG_USE_ROM

/* R0.01 needs about 3.1 KB for 4:2:0 with a 512-byte input buffer (esp_jpeg uses 3100). */
#define ROM_WORK_SIZE 4096

typedef struct {
    const uint8_t *p;
    size_t left;
    rd_grey_t *g;
} rom_io_t;

static UINT rom_in(JDEC *jd, BYTE *buf, UINT n)
{
    rom_io_t *io = jd->device;
    if (n > io->left) {
        n = (UINT)io->left;
    }
    if (buf) {
        memcpy(buf, io->p, n);
    }
    io->p += n;
    io->left -= n;
    return n;
}

/* One decoded rectangle (RGB888, already reduced) into the grey image. */
static UINT rom_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    rom_io_t *io = jd->device;
    const uint8_t *rgb = bitmap;
    const int rw = rect->right - rect->left + 1;
    if (rw <= 0 || rect->bottom < rect->top) {
        return 1;
    }
    for (int y = rect->top; y <= rect->bottom; y++) {
        for (int x = rect->left; x <= rect->right; x++, rgb += 3) {
            if (x < io->g->w && y < io->g->h) {
                io->g->px[y * io->g->w + x] = (uint8_t)((rgb[0] * 77 + rgb[1] * 150 + rgb[2] * 29) >> 8);
            }
        }
    }
    return 1;
}

static int decode_rom(const uint8_t *jpg, size_t len, int box_w, int box_h, rd_grey_t *out)
{
    void *work = heap_caps_malloc(ROM_WORK_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!work) {
        return RD_JPEG_E_NOMEM;
    }
    rom_io_t io = {.p = jpg, .left = len, .g = out};
    JDEC jd;
    JRESULT r = jd_prepare(&jd, rom_in, work, ROM_WORK_SIZE, &io);
    int e = RD_JPEG_OK;
    if (r != JDR_OK) {
        ESP_LOGD(TAG, "ROM jd_prepare: %d", (int)r);
        e = r == JDR_FMT3 ? RD_JPEG_E_UNSUPPORTED : RD_JPEG_E_FORMAT;
        goto done;
    }
    const int scale = rd_jpeg_pick_scale((int)jd.width, (int)jd.height, box_w, box_h);
    /* R0.01 reports reduced rectangles with the right/bottom edges rounded down. */
    out->w = (int)jd.width >> scale;
    out->h = (int)jd.height >> scale;
    if (out->w < 1 || out->h < 1) {
        e = RD_JPEG_E_FORMAT;
        goto done;
    }
    out->px = rd_cover_malloc((size_t)out->w * (size_t)out->h);
    if (!out->px) {
        e = RD_JPEG_E_NOMEM;
        goto done;
    }
    memset(out->px, 0xFF, (size_t)out->w * (size_t)out->h);
    r = jd_decomp(&jd, rom_out, (BYTE)scale);
    if (r != JDR_OK) {
        ESP_LOGD(TAG, "ROM jd_decomp: %d", (int)r);
        e = RD_JPEG_E_FORMAT;
    }
done:
    free(work);
    if (e) {
        rd_grey_free(out);
    }
    return e;
}
#endif

int rd_jpeg_decode_grey(const uint8_t *jpg, size_t len, int box_w, int box_h, rd_grey_t *out)
{
    memset(out, 0, sizeof(*out));
    rd_jpeg_info_t info;
    const int e = rd_jpeg_probe(jpg, len, &info);
    if (e) {
        return e; /* progressive etc.: neither decoder takes it */
    }
#if ESP_ROM_HAS_JPEG_DECODE && RD_JPEG_USE_ROM
    if (rd_jpeg_rom_compatible(&info)) {
        const int r = decode_rom(jpg, len, box_w, box_h, out);
        if (r == RD_JPEG_OK || r == RD_JPEG_E_NOMEM) {
            ESP_LOGD(TAG, "%dx%d JPEG: ROM decoder: %s", info.width, info.height, rd_jpeg_err_str(r));
            return r;
        }
        ESP_LOGI(TAG, "ROM decoder refused a %dx%d JPEG (%s); trying the built-in one", info.width,
                 info.height, rd_jpeg_err_str(r));
    }
#endif
    const int r = rd_jpeg_decode_builtin(jpg, len, box_w, box_h, out);
    ESP_LOGD(TAG, "%dx%d JPEG: built-in decoder: %s", info.width, info.height, rd_jpeg_err_str(r));
    return r;
}
