/* The cover pipeline and the .rdc file format (rd_cover.h). */
#include "rd_cover.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Levels: the darkest and lightest 0.5 % of pixels set the black and white points, but the
 * stretch stops at these, so a deliberately dark or pale cover keeps its mood. */
#define TONE_CLIP 0.005
#define TONE_MAX_BLACK 40
#define TONE_MIN_WHITE 215
/* Mid-tone lift (output = input ^ GAMMA): the panel's greys print darker than a screen's. */
#define TONE_GAMMA 0.85f
#define MAX_JPEG_FILE (4u * 1024 * 1024)

const char *rd_cover_err_str(int err)
{
    switch (err) {
    case RD_COVER_E_IO: return "file not readable or not written";
    case RD_COVER_E_BADFILE: return "not a cover file";
    case RD_COVER_E_ARG: return "bad argument";
    default: return rd_jpeg_err_str(err);
    }
}

void rd_cover_fit(int src_w, int src_h, int box_w, int box_h, int *w, int *h)
{
    if (src_w <= 0 || src_h <= 0 || box_w <= 0 || box_h <= 0) {
        *w = *h = 1;
        return;
    }
    if ((int64_t)src_w * box_h > (int64_t)src_h * box_w) {
        *w = box_w;
        *h = (int)(((int64_t)src_h * box_w + src_w / 2) / src_w);
    } else {
        *h = box_h;
        *w = (int)(((int64_t)src_w * box_h + src_h / 2) / src_h);
    }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

static void tone_lut(const rd_grey_t *g, uint8_t lut[256])
{
    uint32_t hist[256] = {0};
    const size_t n = (size_t)g->w * (size_t)g->h;
    for (size_t i = 0; i < n; i++) {
        hist[g->px[i]]++;
    }
    const double clip = (double)n * TONE_CLIP;
    int lo = 0, hi = 255;
    double acc = 0;
    while (lo < 255 && (acc += hist[lo]) <= clip) {
        lo++;
    }
    acc = 0;
    while (hi > 0 && (acc += hist[hi]) <= clip) {
        hi--;
    }
    if (lo > TONE_MAX_BLACK) lo = TONE_MAX_BLACK;
    if (hi < TONE_MIN_WHITE) hi = TONE_MIN_WHITE;
    for (int v = 0; v < 256; v++) {
        float t = (float)(v - lo) / (float)(hi - lo);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        lut[v] = (uint8_t)lrintf(255.0f * powf(t, TONE_GAMMA));
    }
}

/* Source samples and weights for output index i along one axis: area coverage when
 * shrinking, linear interpolation when growing. Returns the count (<= cap). */
static int axis_taps(int i, int src_n, int dst_n, int *first, float *w, int cap)
{
    const double r = (double)src_n / dst_n;
    if (r >= 1.0) {
        const double x0 = i * r, x1 = (i + 1) * r;
        const int k0 = (int)floor(x0);
        int k1 = (int)ceil(x1);
        if (k1 > src_n) k1 = src_n;
        int n = 0;
        for (int k = k0; k < k1 && n < cap; k++) {
            const double a = x0 > k ? x0 : k, b = x1 < k + 1 ? x1 : k + 1;
            if (b > a) {
                if (n == 0) *first = k;
                w[n++] = (float)((b - a) / r);
            }
        }
        if (n == 0) {
            *first = k0 < src_n ? k0 : src_n - 1;
            w[n++] = 1.0f;
        }
        return n;
    }
    const double c = (i + 0.5) * r - 0.5;
    int k0 = (int)floor(c);
    double f = c - k0;
    if (k0 < 0) {
        k0 = 0;
        f = 0;
    }
    if (k0 >= src_n - 1) {
        k0 = src_n - 1;
        f = 0;
    }
    *first = k0;
    w[0] = (float)(1.0 - f);
    if (f > 0) {
        w[1] = (float)f;
        return 2;
    }
    return 1;
}

static void put_px(uint8_t *row, int x, uint8_t v)
{
    uint8_t *b = &row[x / 2];
    *b = (x & 1) ? (uint8_t)((*b & 0x0F) | (v << 4)) : (uint8_t)((*b & 0xF0) | v);
}

int rd_cover_render(const rd_grey_t *src, int box_w, int box_h, rd_cover_img_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!src || !src->px || src->w < 1 || src->h < 1 || box_w < 1 || box_h < 1 ||
        box_w > RD_COVER_MAX_DIM || box_h > RD_COVER_MAX_DIM) {
        return RD_COVER_E_ARG;
    }
    int w, h;
    rd_cover_fit(src->w, src->h, box_w, box_h, &w, &h);
    const int stride = rd_cover_stride(w);
    const int capx = (int)ceil((double)src->w / w) + 2, capy = (int)ceil((double)src->h / h) + 2;
    /* All in PSRAM on the device: this also runs while a book converts, when the internal heap
     * (where every malloc <= 16 KB would go) must stay free for the SD card driver. */
    uint8_t *px = rd_cover_malloc((size_t)stride * (size_t)h);
    float *acc = rd_cover_malloc(sizeof(float) * (size_t)src->w);
    float *line = rd_cover_malloc(sizeof(float) * (size_t)w);
    float *err = rd_cover_malloc(sizeof(float) * (size_t)(w + 2) * 2);
    float *hw = rd_cover_malloc(sizeof(float) * (size_t)w * (size_t)capx);
    int *hfirst = rd_cover_malloc(sizeof(int) * (size_t)w), *hn = rd_cover_malloc(sizeof(int) * (size_t)w);
    float *vw = rd_cover_malloc(sizeof(float) * (size_t)capy);
    if (!px || !acc || !line || !err || !hw || !hfirst || !hn || !vw) {
        free(px);
        free(acc);
        free(line);
        free(err);
        free(hw);
        free(hfirst);
        free(hn);
        free(vw);
        return RD_JPEG_E_NOMEM;
    }
    memset(px, 0xFF, (size_t)stride * (size_t)h);
    memset(err, 0, sizeof(float) * (size_t)(w + 2) * 2);
    uint8_t lut[256];
    tone_lut(src, lut);
    for (int x = 0; x < w; x++) {
        hn[x] = axis_taps(x, src->w, w, &hfirst[x], hw + (size_t)x * capx, capx);
    }
    float *cur = err, *next = err + w + 2; /* index x + 1 */
    for (int y = 0; y < h; y++) {
        int vfirst;
        const int vn = axis_taps(y, src->h, h, &vfirst, vw, capy);
        for (int x = 0; x < src->w; x++) {
            acc[x] = 0;
        }
        for (int t = 0; t < vn; t++) {
            const uint8_t *row = src->px + (size_t)(vfirst + t) * src->w;
            const float wt = vw[t];
            for (int x = 0; x < src->w; x++) {
                acc[x] += wt * lut[row[x]];
            }
        }
        for (int x = 0; x < w; x++) {
            const float *wx = hw + (size_t)x * capx;
            float s = 0;
            for (int t = 0; t < hn[x]; t++) {
                s += wx[t] * acc[hfirst[x] + t];
            }
            line[x] = s;
        }
        /* Floyd-Steinberg, serpentine, to 16 levels (0, 17, ..., 255). */
        const bool rtl = y & 1;
        const int dir = rtl ? -1 : 1;
        uint8_t *orow = px + (size_t)y * stride;
        for (int i = 0; i < w; i++) {
            const int x = rtl ? w - 1 - i : i;
            float v = line[x] + cur[x + 1];
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            int q = (int)lrintf(v / 17.0f);
            q = q < 0 ? 0 : q > 15 ? 15 : q;
            put_px(orow, x, (uint8_t)q);
            const float e = v - (float)(q * 17);
            cur[x + 1 + dir] += e * (7.0f / 16);
            next[x + 1 - dir] += e * (3.0f / 16);
            next[x + 1] += e * (5.0f / 16);
            next[x + 1 + dir] += e * (1.0f / 16);
        }
        float *t = cur;
        cur = next;
        next = t;
        memset(next, 0, sizeof(float) * (size_t)(w + 2));
    }
    free(acc);
    free(line);
    free(err);
    free(hw);
    free(hfirst);
    free(hn);
    free(vw);
    out->w = w;
    out->h = h;
    out->px = px;
    return RD_COVER_OK;
}

void rd_cover_free(rd_cover_img_t *img)
{
    if (img) {
        free(img->px);
        img->px = NULL;
        img->w = img->h = 0;
    }
}

int rd_cover_half(const rd_cover_img_t *src, rd_cover_img_t *out)
{
    if (!src || !src->px || src->w < 1 || src->h < 1 || !out) {
        return RD_COVER_E_ARG;
    }
    const int w = (src->w + 1) / 2, h = (src->h + 1) / 2, stride = rd_cover_stride(w);
    uint8_t *px = rd_cover_malloc((size_t)stride * (size_t)h);
    if (!px) {
        return RD_JPEG_E_NOMEM;
    }
    memset(px, 0xFF, (size_t)stride * (size_t)h); /* an odd width's last nibble stays white */
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            /* the mean of the 2 x 2 source pixels (fewer at an odd edge), rounded */
            int sum = 0, n = 0;
            for (int dy = 0; dy < 2 && 2 * y + dy < src->h; dy++) {
                for (int dx = 0; dx < 2 && 2 * x + dx < src->w; dx++) {
                    sum += rd_cover_get(src, 2 * x + dx, 2 * y + dy);
                    n++;
                }
            }
            const uint8_t v = (uint8_t)((sum + n / 2) / n);
            uint8_t *b = &px[y * stride + x / 2];
            *b = (x & 1) ? (uint8_t)((*b & 0x0F) | (v << 4)) : (uint8_t)((*b & 0xF0) | v);
        }
    }
    out->w = w;
    out->h = h;
    out->px = px;
    return RD_COVER_OK;
}

int rd_cover_save(const char *path, const rd_cover_img_t *img)
{
    if (!path || !img || !img->px || img->w < 1 || img->h < 1 || img->w > RD_COVER_MAX_DIM ||
        img->h > RD_COVER_MAX_DIM) {
        return RD_COVER_E_ARG;
    }
    char tmp[300];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        return RD_COVER_E_ARG;
    }
    uint8_t hdr[RD_COVER_HEADER] = {'R', 'D', 'C', '4', (uint8_t)(img->w & 0xFF), (uint8_t)(img->w >> 8),
                                    (uint8_t)(img->h & 0xFF), (uint8_t)(img->h >> 8), 1, 4, 0, 0};
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return RD_COVER_E_IO;
    }
    const size_t body = (size_t)rd_cover_stride(img->w) * (size_t)img->h;
    bool ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr) && fwrite(img->px, 1, body, f) == body;
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        unlink(tmp);
        return RD_COVER_E_IO;
    }
    unlink(path); /* FAT's rename doesn't replace */
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return RD_COVER_E_IO;
    }
    return RD_COVER_OK;
}

int rd_cover_load(const char *path, rd_cover_img_t *img)
{
    memset(img, 0, sizeof(*img));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return RD_COVER_E_IO;
    }
    uint8_t hdr[RD_COVER_HEADER];
    int e = RD_COVER_OK;
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, RD_COVER_MAGIC, 4) != 0 || hdr[8] != 1 ||
        hdr[9] != 4) {
        e = RD_COVER_E_BADFILE;
    } else {
        const int w = hdr[4] | hdr[5] << 8, h = hdr[6] | hdr[7] << 8;
        if (w < 1 || h < 1 || w > RD_COVER_MAX_DIM || h > RD_COVER_MAX_DIM) {
            e = RD_COVER_E_BADFILE;
        } else {
            const size_t body = (size_t)rd_cover_stride(w) * (size_t)h;
            img->px = rd_cover_malloc(body);
            if (!img->px) {
                e = RD_JPEG_E_NOMEM;
            } else if (fread(img->px, 1, body, f) != body) {
                e = RD_COVER_E_BADFILE; /* cut short */
            } else {
                img->w = w;
                img->h = h;
            }
        }
    }
    fclose(f);
    if (e) {
        rd_cover_free(img);
    }
    return e;
}

bool rd_cover_edges_dark(const rd_cover_img_t *img, bool top_bottom)
{
    if (!img || !img->px) {
        return false;
    }
    long sum = 0, n = 0;
    if (top_bottom) {
        const int k = img->h < 4 ? img->h : 4;
        for (int i = 0; i < k; i++) {
            for (int x = 0; x < img->w; x++) {
                sum += rd_cover_get(img, x, i) + rd_cover_get(img, x, img->h - 1 - i);
                n += 2;
            }
        }
    } else {
        const int k = img->w < 4 ? img->w : 4;
        for (int y = 0; y < img->h; y++) {
            for (int i = 0; i < k; i++) {
                sum += rd_cover_get(img, i, y) + rd_cover_get(img, img->w - 1 - i, y);
                n += 2;
            }
        }
    }
    return n > 0 && sum * 2 < n * 15; /* mean below mid grey */
}

int rd_cover_make(const uint8_t *jpg, size_t len, const rd_cover_target_t *targets, int n)
{
    if (!jpg || !targets || n < 1) {
        return RD_COVER_E_ARG;
    }
    rd_jpeg_info_t info;
    int e = rd_jpeg_probe(jpg, len, &info);
    if (e) {
        return e;
    }
    /* Decode for the largest rendition. */
    int big = 0, big_w = 0;
    for (int i = 0; i < n; i++) {
        int w, h;
        rd_cover_fit(info.width, info.height, targets[i].box_w, targets[i].box_h, &w, &h);
        if (w > big_w) {
            big_w = w;
            big = i;
        }
    }
    rd_grey_t g;
    e = rd_jpeg_decode_grey(jpg, len, targets[big].box_w, targets[big].box_h, &g);
    if (e) {
        return e;
    }
    for (int i = 0; i < n && !e; i++) {
        rd_cover_img_t img;
        e = rd_cover_render(&g, targets[i].box_w, targets[i].box_h, &img);
        if (!e) {
            e = rd_cover_save(targets[i].path, &img);
            rd_cover_free(&img);
        }
    }
    rd_grey_free(&g);
    return e;
}

int rd_cover_make_file(const char *jpg_path, const rd_cover_target_t *targets, int n)
{
    FILE *f = fopen(jpg_path, "rb");
    if (!f) {
        return RD_COVER_E_IO;
    }
    long size = -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        size = ftell(f);
    }
    if (size <= 0 || (unsigned long)size > MAX_JPEG_FILE || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return size <= 0 ? RD_COVER_E_IO : RD_JPEG_E_TOO_BIG;
    }
    uint8_t *buf = rd_cover_malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return RD_JPEG_E_NOMEM;
    }
    const bool ok = fread(buf, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    const int e = ok ? rd_cover_make(buf, (size_t)size, targets, n) : RD_COVER_E_IO;
    free(buf);
    return e;
}
