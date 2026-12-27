/* Pictures inside books (docs/DESIGN.md "Pictures in books"): decoded once while the book is
 * converted, kept as 16-grey .rdc images (the cover format, main/cover/rd_cover.h) in the
 * book's cache, and drawn into the page by the layout.
 *
 * Conversion: the zip entry is read whole (pictures are compressed already, so EPUBs store
 * them; at most RD_IMG_MAX_FILE), sniffed by its first bytes (JPEG or PNG, whatever the name
 * says), decoded to grey with the largest reduction that still covers the stored size, then
 * toned, resampled and dithered like a cover. The big buffers are PSRAM (rd_cover_malloc) and
 * the file goes through rd_write_file_atomic's internal bounce buffer, so a conversion with
 * pictures takes no more internal DMA memory than one without.
 *
 * Drawing: a picture that fits is copied pixel for pixel; a smaller one is area-averaged and
 * dithered again (so it keeps its greys instead of the moiré a nearest-pixel pick gives a
 * dithered image). */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "epdiy.h"
#include "rd_book_internal.h"
#include "rd_cover.h"
#include "rd_png.h"

void rd_image_path(char *out, size_t cap, const char *cache_dir, int id)
{
    snprintf(out, cap, "%s/img%04d.rdc", cache_dir, id);
}

static int min_i(int a, int b)
{
    return a < b ? a : b;
}

static bool is_png(const uint8_t *d, size_t n)
{
    return n >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G';
}

static bool is_jpeg(const uint8_t *d, size_t n)
{
    return n >= 4 && d[0] == 0xFF && d[1] == 0xD8;
}

/* .rdc header + rows in one PSRAM buffer, written in one go. */
static int save_rdc(const char *path, const rd_cover_img_t *img)
{
    const size_t body = (size_t)rd_cover_stride(img->w) * (size_t)img->h;
    uint8_t *buf = rd_cover_malloc(RD_COVER_HEADER + body);
    if (!buf) {
        errno = ENOMEM;
        return -1;
    }
    const uint8_t hdr[RD_COVER_HEADER] = {'R', 'D', 'C', '4', (uint8_t)(img->w & 0xFF), (uint8_t)(img->w >> 8),
                                          (uint8_t)(img->h & 0xFF), (uint8_t)(img->h >> 8), 1, 4, 0, 0};
    memcpy(buf, hdr, sizeof(hdr));
    memcpy(buf + RD_COVER_HEADER, img->px, body);
    const int r = rd_write_file(path, buf, RD_COVER_HEADER + body);
    free(buf);
    return r;
}

int rd_image_make(rd_zip_t *z, int index, const char *path, uint16_t *w, uint16_t *h)
{
    *w = *h = 0;
    if (index < 0 || index >= z->count || z->entries[index].size > RD_IMG_MAX_FILE) {
        return -1;
    }
    size_t len = 0;
    char err[64];
    uint8_t *data = (uint8_t *)rd_zip_read(z, index, RD_IMG_MAX_FILE, &len, err, sizeof(err));
    if (!data) {
        if (z->io_error) {
            errno = EIO; /* the card, not the picture: don't cache the book without it */
            return -2;
        }
        return -1;
    }
    const bool png = is_png(data, len), jpeg = !png && is_jpeg(data, len);
    int sw = 0, sh = 0;
    if (png) {
        if (rd_png_probe(data, len, &sw, &sh) != RD_JPEG_OK) {
            sw = 0;
        }
    } else if (jpeg) {
        rd_jpeg_info_t info;
        if (rd_jpeg_probe(data, len, &info) == RD_JPEG_OK) {
            sw = info.width;
            sh = info.height;
        }
    }
    if (sw <= 0 || sh <= 0) {
        free(data); /* GIF, WebP, SVG, damaged, progressive JPEG: the text stays */
        return -1;
    }
    if (sw < 3 || sh < 3) {
        free(data); /* a spacer or tracking pixel */
        return 1;
    }
    const int bw = min_i(RD_IMG_BOX_W, sw * RD_IMG_MAX_ZOOM), bh = min_i(RD_IMG_BOX_H, sh * RD_IMG_MAX_ZOOM);
    rd_grey_t g;
    int e = png ? rd_png_decode_grey(data, len, bw, bh, &g) : rd_jpeg_decode_grey(data, len, bw, bh, &g);
    free(data);
    if (e) {
        return -1;
    }
    rd_cover_img_t img;
    e = rd_cover_render(&g, bw, bh, &img);
    rd_grey_free(&g);
    if (e) {
        return -1;
    }
    const int r = save_rdc(path, &img);
    *w = (uint16_t)img.w;
    *h = (uint16_t)img.h;
    rd_cover_free(&img);
    return r == 0 ? 0 : errno == ENOMEM ? -1 : -2;
}

int rd_image_load(const char *path, rd_cover_img_t *img)
{
    memset(img, 0, sizeof(*img));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    uint8_t hdr[RD_COVER_HEADER];
    int rc = -1;
    if (fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) && memcmp(hdr, RD_COVER_MAGIC, 4) == 0 && hdr[8] == 1 &&
        hdr[9] == 4) {
        const int w = hdr[4] | hdr[5] << 8, h = hdr[6] | hdr[7] << 8;
        const size_t body = (size_t)rd_cover_stride(w) * (size_t)h;
        if (w >= 1 && h >= 1 && w <= RD_COVER_MAX_DIM && h <= RD_COVER_MAX_DIM &&
            (img->px = rd_cover_malloc(body)) != NULL) {
            if (rd_io_read(f, img->px, body) == body) {
                img->w = w;
                img->h = h;
                rc = 0;
            } else {
                rd_cover_free(img);
            }
        }
    }
    fclose(f);
    return rc;
}

void rd_image_fit(int w, int h, int max_w, int max_h, int *dw, int *dh)
{
    if (max_w < 1) max_w = 1;
    if (max_h < 1) max_h = 1;
    if (w <= max_w && h <= max_h) {
        *dw = w < 1 ? 1 : w;
        *dh = h < 1 ? 1 : h;
        return;
    }
    rd_cover_fit(w, h, max_w, max_h, dw, dh);
}

/* The page is cleared to white before it is drawn, so white pixels (most of a typical
 * illustration) are skipped. */
static inline void put(int x, int y, int v, uint8_t *fb)
{
    if (v < 15) {
        epd_draw_pixel(x, y, (uint8_t)(v << 4 | v), fb);
    }
}

/* Downscaled drawing: each output pixel averages its source rectangle (in 1/16 grey steps),
 * then Floyd-Steinberg (serpentine) back to the 16 levels. */
static void draw_scaled(const rd_cover_img_t *img, int x0, int y0, int dw, int dh, uint8_t *fb)
{
    int *err = rd_cover_malloc(sizeof(int) * 2u * (size_t)(dw + 2));
    int *sx = rd_cover_malloc(sizeof(int) * (size_t)(dw + 1));
    if (!err || !sx) {
        free(err);
        free(sx);
        return;
    }
    memset(err, 0, sizeof(int) * 2u * (size_t)(dw + 2));
    for (int i = 0; i <= dw; i++) {
        sx[i] = (int)((int64_t)i * img->w / dw);
    }
    int *cur = err, *next = err + dw + 2;
    enum { ONE = 17 * 16 }; /* one grey level */
    for (int j = 0; j < dh; j++) {
        const int sy0 = (int)((int64_t)j * img->h / dh);
        int sy1 = (int)((int64_t)(j + 1) * img->h / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        const bool rtl = j & 1;
        const int dir = rtl ? -1 : 1;
        for (int k = 0; k < dw; k++) {
            const int i = rtl ? dw - 1 - k : k;
            const int a = sx[i], b = sx[i + 1] > a ? sx[i + 1] : a + 1;
            int sum = 0;
            for (int y = sy0; y < sy1; y++) {
                for (int x = a; x < b; x++) {
                    sum += rd_cover_get(img, x, y);
                }
            }
            const int n = (sy1 - sy0) * (b - a);
            int v = sum * ONE / n + cur[i + 1];
            v = v < 0 ? 0 : v > 15 * ONE ? 15 * ONE : v;
            const int q = (v + ONE / 2) / ONE;
            put(x0 + i, y0 + j, q, fb);
            const int e = v - q * ONE;
            cur[i + 1 + dir] += e * 7 / 16;
            next[i + 1 - dir] += e * 3 / 16;
            next[i + 1] += e * 5 / 16;
            next[i + 1 + dir] += e / 16;
        }
        int *t = cur;
        cur = next;
        next = t;
        memset(next, 0, sizeof(int) * (size_t)(dw + 2));
    }
    free(err);
    free(sx);
}

void rd_image_draw(const rd_cover_img_t *img, int x, int y, int dw, int dh, uint8_t *fb)
{
    if (!img || !img->px || dw < 1 || dh < 1) {
        return;
    }
    if (dw == img->w && dh == img->h) {
        for (int j = 0; j < dh; j++) {
            for (int i = 0; i < dw; i++) {
                put(x + i, y + j, rd_cover_get(img, i, j), fb);
            }
        }
        return;
    }
    draw_scaled(img, x, y, dw, dh, fb);
}
