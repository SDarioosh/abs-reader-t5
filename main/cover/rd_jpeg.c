/* JPEG header probe and the built-in luminance-only baseline decoder (rd_jpeg.h).
 *
 * Written from ITU-T T.81 (the JPEG standard): Annex B for the markers, Annex C/F.2.2 for the
 * Huffman tables and decoding, A.3.3 for the IDCT. It decodes only what a grey panel shows:
 * every block of every component is Huffman-decoded (the bitstream interleaves them), but
 * only the first component's blocks are dequantised and transformed. A 1/8 reduction uses
 * the DC terms alone. */
#include "rd_jpeg.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

void *rd_cover_malloc(size_t n)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
#else
    return malloc(n);
#endif
}

void rd_grey_free(rd_grey_t *g)
{
    if (g) {
        free(g->px);
        g->px = NULL;
        g->w = g->h = 0;
    }
}

const char *rd_jpeg_err_str(int err)
{
    switch (err) {
    case RD_JPEG_OK: return "ok";
    case RD_JPEG_E_FORMAT: return "not a JPEG, or damaged";
    case RD_JPEG_E_UNSUPPORTED: return "unsupported JPEG (progressive or unusual)";
    case RD_JPEG_E_NOMEM: return "out of memory";
    case RD_JPEG_E_TOO_BIG: return "image too large";
    default: return "error";
    }
}

int rd_jpeg_scaled(int n, int scale)
{
    return (n + (1 << scale) - 1) >> scale;
}

/* Fitted size of w x h inside box_w x box_h (aspect kept), as rd_cover_fit. */
static void fit(int w, int h, int bw, int bh, int *fw, int *fh)
{
    if ((int64_t)w * bh > (int64_t)h * bw) {
        *fw = bw;
        *fh = (int)(((int64_t)h * bw + w / 2) / w);
    } else {
        *fh = bh;
        *fw = (int)(((int64_t)w * bh + h / 2) / h);
    }
    if (*fw < 1) *fw = 1;
    if (*fh < 1) *fh = 1;
}

int rd_jpeg_pick_scale(int w, int h, int box_w, int box_h)
{
    if (w <= 0 || h <= 0 || box_w <= 0 || box_h <= 0) {
        return 0;
    }
    int fw, fh;
    fit(w, h, box_w, box_h, &fw, &fh);
    for (int s = 3; s > 0; s--) {
        if (rd_jpeg_scaled(w, s) >= fw && rd_jpeg_scaled(h, s) >= fh) {
            return s;
        }
    }
    return 0;
}

/* ---- markers ---- */

static unsigned be16(const uint8_t *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

/* Next marker at or after *pos (fill bytes skipped); its code, or -1 at the end. *pos is
 * left after the marker code. */
static int next_marker(const uint8_t *jpg, size_t len, size_t *pos)
{
    size_t i = *pos;
    while (i + 1 < len) {
        if (jpg[i] != 0xFF) {
            i++;
            continue;
        }
        while (i + 1 < len && jpg[i + 1] == 0xFF) {
            i++;
        }
        if (i + 1 >= len) {
            break;
        }
        const uint8_t m = jpg[i + 1];
        i += 2;
        if (m != 0x00) {
            *pos = i;
            return m;
        }
    }
    *pos = len;
    return -1;
}

static bool is_sof(int m)
{
    return m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC;
}

static int parse_sof(const uint8_t *seg, unsigned n, int m, rd_jpeg_info_t *info)
{
    info->sof = (uint8_t)m;
    info->progressive = m == 0xC2 || m == 0xC6 || m == 0xCA || m == 0xCE;
    if (n < 6) {
        return RD_JPEG_E_FORMAT;
    }
    info->height = (int)be16(seg + 1);
    info->width = (int)be16(seg + 3);
    info->ncomp = seg[5];
    if (info->ncomp < 1 || info->ncomp > 4 || n < 6u + 3u * (unsigned)info->ncomp) {
        return RD_JPEG_E_FORMAT;
    }
    for (int c = 0; c < info->ncomp; c++) {
        info->sampling[c] = seg[7 + 3 * c];
        info->qt_id[c] = seg[8 + 3 * c];
    }
    if (m != 0xC0 && m != 0xC1) {
        return RD_JPEG_E_UNSUPPORTED; /* progressive, lossless, arithmetic */
    }
    if (seg[0] != 8 || (info->ncomp != 1 && info->ncomp != 3)) {
        return RD_JPEG_E_UNSUPPORTED; /* 12-bit, CMYK */
    }
    if (info->width <= 0 || info->height <= 0) {
        return RD_JPEG_E_FORMAT; /* height 0 (DNL) isn't used by anything that makes covers */
    }
    if (info->width > RD_JPEG_MAX_DIM || info->height > RD_JPEG_MAX_DIM) {
        return RD_JPEG_E_TOO_BIG;
    }
    for (int c = 0; c < info->ncomp; c++) {
        const int h = info->sampling[c] >> 4, v = info->sampling[c] & 15;
        if (h < 1 || h > 4 || v < 1 || v > 4 || info->qt_id[c] > 3) {
            return RD_JPEG_E_FORMAT;
        }
    }
    return RD_JPEG_OK;
}

int rd_jpeg_probe(const uint8_t *jpg, size_t len, rd_jpeg_info_t *info)
{
    memset(info, 0, sizeof(*info));
    if (!jpg || len < 4 || jpg[0] != 0xFF || jpg[1] != 0xD8) {
        return RD_JPEG_E_FORMAT;
    }
    size_t pos = 2;
    for (;;) {
        const int m = next_marker(jpg, len, &pos);
        if (m < 0 || m == 0xD9 || m == 0xDA) {
            return RD_JPEG_E_FORMAT; /* no frame header before the data */
        }
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) {
            continue;
        }
        if (pos + 2 > len) {
            return RD_JPEG_E_FORMAT;
        }
        const unsigned seglen = be16(jpg + pos);
        if (seglen < 2 || pos + seglen > len) {
            return RD_JPEG_E_FORMAT;
        }
        if (is_sof(m)) {
            return parse_sof(jpg + pos + 2, seglen - 2, m, info);
        }
        pos += seglen;
    }
}

bool rd_jpeg_rom_compatible(const rd_jpeg_info_t *info)
{
    if (info->sof != 0xC0 || info->ncomp != 3 || info->progressive) {
        return false;
    }
    const uint8_t y = info->sampling[0];
    if (y != 0x11 && y != 0x21 && y != 0x22) {
        return false;
    }
    if (info->sampling[1] != 0x11 || info->sampling[2] != 0x11) {
        return false;
    }
    return info->qt_id[0] <= 3 && info->qt_id[1] <= 3 && info->qt_id[2] <= 3;
}

/* ---- the built-in decoder ---- */

typedef struct {
    bool present;
    uint8_t vals[256];
    int32_t maxcode[18]; /* largest code of each length, -1 none; [17] a sentinel */
    int32_t valptr[17];
    int32_t mincode[17];
    uint16_t look[256]; /* first 8 bits -> (length << 8) | value, 0 = longer code */
} huff_t;

typedef struct {
    int id, h, v, tq;
    int td, ta; /* tables of the scan */
    int pred;   /* DC predictor */
    bool in_scan;
} comp_t;

typedef struct {
    const uint8_t *p, *end;
    uint32_t bits; /* MSB first */
    int nbits;
    int phantom;   /* zero bytes fed after the data ended or a marker came */
    bool stop;
    uint16_t qt[4][64]; /* zigzag order */
    bool qt_ok[4];
    huff_t dc[4], ac[4];
    rd_jpeg_info_t info;
    comp_t comp[4];
    int hmax, vmax, restart;
    int scan_comp[4], nscan;
    float idct_c[8][8]; /* C(u) cos((2x+1)u pi/16) / 2 */
} dec_t;

static const uint8_t ZZ[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static int build_huff(huff_t *t, const uint8_t counts[16], const uint8_t *vals, int nvals)
{
    memset(t, 0, sizeof(*t));
    memcpy(t->vals, vals, (size_t)nvals);
    int32_t code = 0;
    int k = 0;
    for (int l = 1; l <= 16; l++) {
        t->valptr[l] = k;
        t->mincode[l] = code;
        code += counts[l - 1];
        k += counts[l - 1];
        t->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        if (code > (1 << l)) {
            return RD_JPEG_E_FORMAT; /* more codes than this length holds */
        }
        if (l <= 8) {
            for (int c = t->mincode[l]; c < code; c++) {
                const uint8_t val = t->vals[t->valptr[l] + c - t->mincode[l]];
                const int shift = 8 - l;
                for (int s = 0; s < (1 << shift); s++) {
                    t->look[(c << shift) | s] = (uint16_t)(l << 8 | val);
                }
            }
        }
        code <<= 1;
    }
    t->maxcode[17] = INT32_MAX;
    t->present = true;
    return RD_JPEG_OK;
}

static void fill(dec_t *d)
{
    while (d->nbits <= 24) {
        uint32_t b = 0;
        if (!d->stop && d->p < d->end) {
            b = *d->p++;
            if (b == 0xFF) {
                if (d->p < d->end && *d->p == 0x00) {
                    d->p++; /* a stuffed 0xFF */
                } else {
                    d->stop = true; /* a marker: leave it for the restart handling */
                    d->p--;
                    b = 0;
                    d->phantom++;
                }
            }
        } else {
            d->stop = true;
            d->phantom++;
        }
        d->bits |= b << (24 - d->nbits);
        d->nbits += 8;
    }
}

static int get_bits(dec_t *d, int n)
{
    fill(d);
    const int v = (int)(d->bits >> (32 - n));
    d->bits <<= n;
    d->nbits -= n;
    return v;
}

static int extend(int v, int s)
{
    return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v;
}

static int decode_huff(dec_t *d, const huff_t *t)
{
    fill(d);
    const uint16_t e = t->look[d->bits >> 24];
    if (e) {
        const int l = e >> 8;
        d->bits <<= l;
        d->nbits -= l;
        return e & 0xFF;
    }
    for (int l = 9; l <= 16; l++) {
        const int32_t code = (int32_t)(d->bits >> (32 - l));
        if (code <= t->maxcode[l]) {
            d->bits <<= l;
            d->nbits -= l;
            const int idx = t->valptr[l] + code - t->mincode[l];
            return idx >= 0 && idx < 256 ? t->vals[idx] : -1;
        }
    }
    return -1;
}

/* One block. coef NULL: decode and drop (a chroma block). *ac gets whether any AC term was
 * non-zero (a flat block needs no IDCT). */
static int decode_block(dec_t *d, comp_t *c, float *coef, bool *ac)
{
    const huff_t *dc = &d->dc[c->td], *act = &d->ac[c->ta];
    int s = decode_huff(d, dc);
    if (s < 0 || s > 11) {
        return RD_JPEG_E_FORMAT;
    }
    c->pred += s ? extend(get_bits(d, s), s) : 0;
    const uint16_t *q = d->qt[c->tq];
    if (coef) {
        memset(coef, 0, 64 * sizeof(float));
        coef[0] = (float)c->pred * (float)q[0]; /* the predictor is unbounded: no int product */
    }
    *ac = false;
    for (int k = 1; k < 64;) {
        const int rs = decode_huff(d, act);
        if (rs < 0) {
            return RD_JPEG_E_FORMAT;
        }
        const int r = rs >> 4;
        s = rs & 15;
        if (s) {
            k += r;
            if (k > 63) {
                return RD_JPEG_E_FORMAT;
            }
            const int v = extend(get_bits(d, s), s);
            if (coef) {
                coef[ZZ[k]] = (float)(v * q[k]);
                *ac = true;
            }
            k++;
        } else if (r == 15) {
            k += 16;
        } else {
            break; /* end of block */
        }
    }
    return RD_JPEG_OK;
}

static uint8_t clamp8(float v)
{
    const int i = (int)lrintf(v);
    return (uint8_t)(i < 0 ? 0 : i > 255 ? 255 : i);
}

/* IDCT of one block into out (8x8, level shifted). */
static void idct(const dec_t *d, const float *coef, uint8_t out[64])
{
    float tmp[64];
    for (int y = 0; y < 8; y++) { /* rows: frequency u -> x */
        const float *f = coef + y * 8;
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int u = 0; u < 8; u++) {
                s += d->idct_c[u][x] * f[u];
            }
            tmp[y * 8 + x] = s;
        }
    }
    for (int x = 0; x < 8; x++) { /* columns: frequency v -> y */
        for (int y = 0; y < 8; y++) {
            float s = 0;
            for (int v = 0; v < 8; v++) {
                s += d->idct_c[v][y] * tmp[v * 8 + x];
            }
            out[y * 8 + x] = clamp8(s + 128.0f);
        }
    }
}

typedef struct {
    rd_grey_t *g;
    int scale;   /* 0..3 */
    int comp_w, comp_h; /* the first component's size in its own samples */
} sink_t;

/* Put the luminance block at block column bx, row by (in component samples / 8). */
static void put_block(const dec_t *d, const sink_t *k, int bx, int by, const float *coef, bool ac)
{
    const int x0 = bx * 8, y0 = by * 8;
    if (x0 >= k->comp_w || y0 >= k->comp_h) {
        return; /* padding blocks right of / below the image */
    }
    const int sc = k->scale, step = 1 << sc;
    if (sc == 3 || !ac) {
        /* flat (or 1/8): the DC value alone */
        const uint8_t v = clamp8(coef[0] / 8.0f + 128.0f);
        const int ox = x0 >> sc, oy = y0 >> sc;
        const int n = 8 >> sc;
        for (int y = 0; y < n && oy + y < k->g->h; y++) {
            for (int x = 0; x < n && ox + x < k->g->w; x++) {
                k->g->px[(oy + y) * k->g->w + ox + x] = v;
            }
        }
        return;
    }
    uint8_t px[64];
    idct(d, coef, px);
    const int n = 8 >> sc, area = step * step;
    for (int y = 0; y < n; y++) {
        const int oy = (y0 >> sc) + y;
        if (oy >= k->g->h || y0 + y * step >= k->comp_h) {
            break;
        }
        for (int x = 0; x < n; x++) {
            const int ox = (x0 >> sc) + x;
            if (ox >= k->g->w || x0 + x * step >= k->comp_w) {
                break;
            }
            int sum = 0;
            for (int yy = 0; yy < step; yy++) {
                for (int xx = 0; xx < step; xx++) {
                    sum += px[(y * step + yy) * 8 + x * step + xx];
                }
            }
            k->g->px[oy * k->g->w + ox] = (uint8_t)((sum + area / 2) / area);
        }
    }
}

/* After an interval: the bitstream is byte aligned and a RSTn marker follows. */
static int restart(dec_t *d)
{
    if (d->phantom * 8 - d->nbits > 0) {
        return RD_JPEG_E_FORMAT; /* the interval ran past its data */
    }
    d->bits = 0;
    d->nbits = 0;
    d->phantom = 0;
    d->stop = false;
    while (d->p + 1 < d->end) {
        if (d->p[0] == 0xFF && d->p[1] >= 0xD0 && d->p[1] <= 0xD7) {
            d->p += 2;
            for (int c = 0; c < d->info.ncomp; c++) {
                d->comp[c].pred = 0;
            }
            return RD_JPEG_OK;
        }
        if (d->p[0] == 0xFF && d->p[1] != 0x00 && d->p[1] != 0xFF) {
            return RD_JPEG_E_FORMAT; /* another marker instead of RSTn */
        }
        d->p++;
    }
    return RD_JPEG_E_FORMAT;
}

static int decode_scan(dec_t *d, sink_t *k)
{
    float coef[64];
    bool ac;
    int mcus = 0;
    const bool inter = d->nscan > 1;
    int mcux, mcuy;
    if (inter) {
        mcux = (d->info.width + 8 * d->hmax - 1) / (8 * d->hmax);
        mcuy = (d->info.height + 8 * d->vmax - 1) / (8 * d->vmax);
    } else {
        /* one component: its own blocks in raster order, one per MCU */
        mcux = (k->comp_w + 7) / 8;
        mcuy = (k->comp_h + 7) / 8;
    }
    for (int my = 0; my < mcuy; my++) {
        for (int mx = 0; mx < mcux; mx++) {
            if (d->restart && mcus > 0 && mcus % d->restart == 0) {
                const int e = restart(d);
                if (e) {
                    return e;
                }
            }
            if (inter) {
                for (int i = 0; i < d->nscan; i++) {
                    comp_t *c = &d->comp[d->scan_comp[i]];
                    const bool luma = d->scan_comp[i] == 0;
                    for (int by = 0; by < c->v; by++) {
                        for (int bx = 0; bx < c->h; bx++) {
                            const int e = decode_block(d, c, luma ? coef : NULL, &ac);
                            if (e) {
                                return e;
                            }
                            if (luma) {
                                put_block(d, k, mx * c->h + bx, my * c->v + by, coef, ac);
                            }
                        }
                    }
                }
            } else {
                const int e = decode_block(d, &d->comp[d->scan_comp[0]], coef, &ac);
                if (e) {
                    return e;
                }
                put_block(d, k, mx, my, coef, ac);
            }
            mcus++;
            if (d->phantom * 8 - d->nbits > 0) {
                /* the data ended (or a marker came) inside this MCU: a whole file never reads
                 * past it, and the rest of the frame would be decoded from zero bits */
                return RD_JPEG_E_FORMAT;
            }
        }
    }
    if (d->phantom * 8 - d->nbits > 0) {
        return RD_JPEG_E_FORMAT; /* truncated */
    }
    return RD_JPEG_OK;
}

static int parse_dqt(dec_t *d, const uint8_t *s, unsigned n)
{
    while (n > 0) {
        const int pq = s[0] >> 4, tq = s[0] & 15;
        const unsigned need = 1 + (pq ? 128u : 64u);
        if (tq > 3 || pq > 1 || n < need) {
            return RD_JPEG_E_FORMAT;
        }
        for (int i = 0; i < 64; i++) {
            d->qt[tq][i] = pq ? (uint16_t)be16(s + 1 + 2 * i) : s[1 + i];
        }
        d->qt_ok[tq] = true;
        s += need;
        n -= need;
    }
    return RD_JPEG_OK;
}

static int parse_dht(dec_t *d, const uint8_t *s, unsigned n)
{
    while (n > 0) {
        if (n < 17) {
            return RD_JPEG_E_FORMAT;
        }
        const int tc = s[0] >> 4, th = s[0] & 15;
        int total = 0;
        for (int i = 0; i < 16; i++) {
            total += s[1 + i];
        }
        if (tc > 1 || th > 3 || total > 256 || n < 17u + (unsigned)total) {
            return RD_JPEG_E_FORMAT;
        }
        const int e = build_huff(tc ? &d->ac[th] : &d->dc[th], s + 1, s + 17, total);
        if (e) {
            return e;
        }
        s += 17 + total;
        n -= 17u + (unsigned)total;
    }
    return RD_JPEG_OK;
}

static int parse_sos(dec_t *d, const uint8_t *s, unsigned n)
{
    if (n < 1) {
        return RD_JPEG_E_FORMAT;
    }
    const int ns = s[0];
    if (ns < 1 || ns > d->info.ncomp || n < 4u + 2u * (unsigned)ns) {
        return RD_JPEG_E_FORMAT;
    }
    d->nscan = ns;
    bool has_luma = false;
    int blocks = 0;
    for (int i = 0; i < ns; i++) {
        const int id = s[1 + 2 * i], tables = s[2 + 2 * i];
        int ci = -1;
        for (int c = 0; c < d->info.ncomp; c++) {
            if (d->comp[c].id == id) {
                ci = c;
            }
        }
        if (ci < 0 || d->comp[ci].in_scan) {
            return RD_JPEG_E_FORMAT;
        }
        comp_t *c = &d->comp[ci];
        c->in_scan = true;
        c->td = tables >> 4;
        c->ta = tables & 15;
        if (c->td > 3 || c->ta > 3 || !d->dc[c->td].present || !d->ac[c->ta].present || !d->qt_ok[c->tq]) {
            return RD_JPEG_E_FORMAT;
        }
        d->scan_comp[i] = ci;
        has_luma |= ci == 0;
        blocks += c->h * c->v;
    }
    if (!has_luma) {
        return RD_JPEG_E_UNSUPPORTED; /* separate scans with the luminance later: not made by anything we fetch */
    }
    if (ns > 1 && blocks > 10) {
        return RD_JPEG_E_FORMAT; /* T.81 B.2.3 */
    }
    return RD_JPEG_OK;
}

/* The decoded luminance as the w x h output: handed over when it is that size already (every
 * usual layout), else each output pixel takes the luma sample over it. src keeps its buffer
 * only when it wasn't handed over. */
static int stretch(rd_grey_t *src, int w, int h, rd_grey_t *out)
{
    if (src->w == w && src->h == h) {
        *out = *src;
        src->px = NULL;
        return RD_JPEG_OK;
    }
    out->px = rd_cover_malloc((size_t)w * (size_t)h);
    if (!out->px) {
        return RD_JPEG_E_NOMEM;
    }
    out->w = w;
    out->h = h;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src->px + (size_t)((int64_t)y * src->h / h) * src->w;
        for (int x = 0; x < w; x++) {
            out->px[(size_t)y * w + x] = row[(int64_t)x * src->w / w];
        }
    }
    return RD_JPEG_OK;
}

int rd_jpeg_decode_builtin(const uint8_t *jpg, size_t len, int box_w, int box_h, rd_grey_t *out)
{
    memset(out, 0, sizeof(*out));
    int e = rd_jpeg_probe(jpg, len, &(rd_jpeg_info_t){0});
    if (e) {
        return e;
    }
    dec_t *d = calloc(1, sizeof(*d)); /* ~4.5 KB: keep it off the caller's stack */
    if (!d) {
        return RD_JPEG_E_NOMEM;
    }
    for (int u = 0; u < 8; u++) {
        for (int x = 0; x < 8; x++) {
            const float cu = u == 0 ? (float)M_SQRT1_2 : 1.0f;
            d->idct_c[u][x] = cu * cosf((float)((2 * x + 1) * u) * (float)M_PI / 16.0f) / 2.0f;
        }
    }
    size_t pos = 2;
    bool frame = false;
    for (;;) {
        const int m = next_marker(jpg, len, &pos);
        if (m < 0 || m == 0xD9) {
            e = RD_JPEG_E_FORMAT;
            break;
        }
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) {
            continue;
        }
        if (pos + 2 > len) {
            e = RD_JPEG_E_FORMAT;
            break;
        }
        const unsigned seglen = be16(jpg + pos);
        if (seglen < 2 || pos + seglen > len) {
            e = RD_JPEG_E_FORMAT;
            break;
        }
        const uint8_t *seg = jpg + pos + 2;
        const unsigned n = seglen - 2;
        pos += seglen;
        if (m == 0xDB) {
            e = parse_dqt(d, seg, n);
        } else if (m == 0xC4) {
            e = parse_dht(d, seg, n);
        } else if (m == 0xDD) {
            e = n >= 2 ? (d->restart = (int)be16(seg), RD_JPEG_OK) : RD_JPEG_E_FORMAT;
        } else if (is_sof(m)) {
            e = parse_sof(seg, n, m, &d->info);
            if (!e) {
                frame = true;
                for (int c = 0; c < d->info.ncomp; c++) {
                    d->comp[c].id = seg[6 + 3 * c];
                    d->comp[c].h = d->info.sampling[c] >> 4;
                    d->comp[c].v = d->info.sampling[c] & 15;
                    d->comp[c].tq = d->info.qt_id[c];
                    if (d->comp[c].h > d->hmax) d->hmax = d->comp[c].h;
                    if (d->comp[c].v > d->vmax) d->vmax = d->comp[c].v;
                }
            }
        } else if (m == 0xDA) {
            if (!frame) {
                e = RD_JPEG_E_FORMAT;
                break;
            }
            e = parse_sos(d, seg, n);
            if (e) {
                break;
            }
            /* The first component's own size (T.81 A.1.1), the reduction and the output. The
             * reduction and the output follow the picture: a luminance sampled more coarsely
             * than another component (any factors 1..4 are allowed) is decoded at its own,
             * smaller size and then stretched over the picture. */
            const comp_t *y = &d->comp[0];
            rd_grey_t luma = {0};
            sink_t k = {
                .g = &luma,
                .comp_w = (d->info.width * y->h + d->hmax - 1) / d->hmax,
                .comp_h = (d->info.height * y->v + d->vmax - 1) / d->vmax,
            };
            const int scale = rd_jpeg_pick_scale(d->info.width, d->info.height, box_w, box_h);
            const int ow = rd_jpeg_scaled(d->info.width, scale), oh = rd_jpeg_scaled(d->info.height, scale);
            k.scale = k.comp_w == d->info.width && k.comp_h == d->info.height
                          ? scale
                          : rd_jpeg_pick_scale(k.comp_w, k.comp_h, ow, oh); /* still covering ow x oh */
            luma.w = rd_jpeg_scaled(k.comp_w, k.scale);
            luma.h = rd_jpeg_scaled(k.comp_h, k.scale);
            luma.px = rd_cover_malloc((size_t)luma.w * (size_t)luma.h);
            if (!luma.px) {
                e = RD_JPEG_E_NOMEM;
                break;
            }
            memset(luma.px, 0xFF, (size_t)luma.w * (size_t)luma.h);
            d->p = jpg + pos;
            d->end = jpg + len;
            e = decode_scan(d, &k);
            if (!e) {
                e = stretch(&luma, ow, oh, out);
            }
            rd_grey_free(&luma);
            break; /* the first scan holds the luminance: done */
        }
        if (e) {
            break;
        }
    }
    free(d);
    if (e) {
        rd_grey_free(out);
    }
    return e;
}
