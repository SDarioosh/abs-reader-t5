/* PNG decoder for book pictures (rd_png.h): chunks -> tinfl (32 KB window) -> unfilter one
 * row at a time -> grey (alpha on white) -> box reduction. */
#include "rd_png.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "miniz_tinfl.h"
#include "rd_cover.h"

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

typedef struct {
    int w, h, depth, ctype, interlace;
    int channels, bpp;           /* samples per pixel, bytes per complete pixel (>= 1) */
    uint8_t pal_grey[256];       /* palette entries as grey, alpha already composited */
    int npal;
    bool has_key;                /* tRNS for grey / RGB: one transparent colour */
    uint16_t key[3];
    const uint8_t *png;
    size_t len;
} png_t;

/* ---- header ---------------------------------------------------------------------------- */

static int parse_ihdr(png_t *p, const uint8_t *png, size_t len)
{
    if (!png || len < 33 || memcmp(png, SIG, 8) != 0 || be32(png + 8) != 13 || memcmp(png + 12, "IHDR", 4) != 0) {
        return RD_JPEG_E_FORMAT;
    }
    const uint8_t *d = png + 16;
    const uint32_t w = be32(d), h = be32(d + 4);
    p->depth = d[8];
    p->ctype = d[9];
    p->interlace = d[12];
    if (w == 0 || h == 0 || d[10] != 0 || d[11] != 0 || p->interlace > 1) {
        return RD_JPEG_E_FORMAT;
    }
    static const int chans[7] = {1, 0, 3, 1, 2, 0, 4};
    const int dp = p->depth;
    bool ok = p->ctype <= 6 && chans[p->ctype] > 0;
    if (ok) {
        switch (p->ctype) {
        case 0: ok = dp == 1 || dp == 2 || dp == 4 || dp == 8 || dp == 16; break;
        case 3: ok = dp == 1 || dp == 2 || dp == 4 || dp == 8; break;
        default: ok = dp == 8 || dp == 16; break;
        }
    }
    if (!ok) {
        return RD_JPEG_E_FORMAT;
    }
    if (w > RD_PNG_MAX_DIM || h > RD_PNG_MAX_DIM) {
        return RD_JPEG_E_TOO_BIG;
    }
    p->w = (int)w;
    p->h = (int)h;
    p->channels = chans[p->ctype];
    const int bits = p->channels * dp;
    p->bpp = bits >= 8 ? bits / 8 : 1;
    p->png = png;
    p->len = len;
    return RD_JPEG_OK;
}

int rd_png_probe(const uint8_t *png, size_t len, int *w, int *h)
{
    png_t p;
    memset(&p, 0, sizeof(p));
    const int e = parse_ihdr(&p, png, len);
    if (w) *w = p.w;
    if (h) *h = p.h;
    return e;
}

static uint8_t luma(int r, int g, int b)
{
    return (uint8_t)((r * 77 + g * 150 + b * 29) >> 8);
}

static uint8_t on_white(int v, int a)
{
    return (uint8_t)((v * a + 255 * (255 - a) + 127) / 255);
}

/* PLTE and tRNS (both before the first IDAT). Returns the offset of the first IDAT chunk. */
static int parse_chunks(png_t *p, size_t *first_idat)
{
    size_t pos = 8;
    const uint8_t *pal = NULL;
    uint32_t pal_len = 0;
    const uint8_t *trns = NULL;
    uint32_t trns_len = 0;
    *first_idat = 0;
    while (pos + 12 <= p->len) {
        const uint32_t n = be32(p->png + pos);
        const uint8_t *type = p->png + pos + 4;
        if (n > p->len - pos - 12) {
            return RD_JPEG_E_FORMAT;
        }
        const uint8_t *data = p->png + pos + 8;
        if (memcmp(type, "IDAT", 4) == 0) {
            *first_idat = pos;
            break;
        }
        if (memcmp(type, "PLTE", 4) == 0) {
            pal = data;
            pal_len = n;
        } else if (memcmp(type, "tRNS", 4) == 0) {
            trns = data;
            trns_len = n;
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        } else if (!(type[0] & 0x20) && memcmp(type, "IHDR", 4) != 0) {
            return RD_JPEG_E_UNSUPPORTED; /* an unknown critical chunk */
        }
        pos += 12 + n;
    }
    if (!*first_idat) {
        return RD_JPEG_E_FORMAT;
    }
    if (p->ctype == 3) {
        if (!pal || pal_len % 3 || pal_len == 0 || pal_len > 768) {
            return RD_JPEG_E_FORMAT;
        }
        p->npal = (int)(pal_len / 3);
        for (int i = 0; i < 256; i++) {
            /* an index past the palette is an error in the file; draw it white */
            int g = 255;
            if (i < p->npal) {
                g = luma(pal[3 * i], pal[3 * i + 1], pal[3 * i + 2]);
                if (trns && (uint32_t)i < trns_len) {
                    g = on_white(g, trns[i]);
                }
            }
            p->pal_grey[i] = (uint8_t)g;
        }
    } else if (trns && (p->ctype == 0 || p->ctype == 2)) {
        const int k = p->ctype == 0 ? 1 : 3;
        if (trns_len >= (uint32_t)(2 * k)) {
            p->has_key = true;
            for (int i = 0; i < k; i++) {
                p->key[i] = (uint16_t)(trns[2 * i] << 8 | trns[2 * i + 1]);
            }
        }
    }
    return RD_JPEG_OK;
}

/* ---- rows ------------------------------------------------------------------------------- */

static int paeth(int a, int b, int c)
{
    const int p = a + b - c;
    const int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c;
}

/* Undoes the row filter in place: cur and prev are rowbytes long (prev all 0 for the first). */
static bool unfilter(uint8_t ft, uint8_t *cur, const uint8_t *prev, size_t n, int bpp)
{
    switch (ft) {
    case 0:
        return true;
    case 1:
        for (size_t i = (size_t)bpp; i < n; i++) cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        return true;
    case 2:
        for (size_t i = 0; i < n; i++) cur[i] = (uint8_t)(cur[i] + prev[i]);
        return true;
    case 3:
        for (size_t i = 0; i < n; i++) {
            const int a = i >= (size_t)bpp ? cur[i - bpp] : 0;
            cur[i] = (uint8_t)(cur[i] + ((a + prev[i]) >> 1));
        }
        return true;
    case 4:
        for (size_t i = 0; i < n; i++) {
            const int a = i >= (size_t)bpp ? cur[i - bpp] : 0, c = i >= (size_t)bpp ? prev[i - bpp] : 0;
            cur[i] = (uint8_t)(cur[i] + paeth(a, prev[i], c));
        }
        return true;
    default:
        return false;
    }
}

/* Sample k of pixel x in an unfiltered row, at the file's bit depth. */
static inline uint32_t sample(const png_t *p, const uint8_t *row, int x, int k)
{
    switch (p->depth) {
    case 16: {
        const uint8_t *s = row + ((size_t)x * p->channels + k) * 2;
        return (uint32_t)s[0] << 8 | s[1];
    }
    case 8:
        return row[(size_t)x * p->channels + k];
    default: {
        const int per = 8 / p->depth; /* sub-byte depths have one channel */
        const int shift = 8 - p->depth * (x % per + 1);
        return (row[x / per] >> shift) & ((1u << p->depth) - 1);
    }
    }
}

static uint8_t to8(const png_t *p, uint32_t v)
{
    switch (p->depth) {
    case 16: return (uint8_t)(v >> 8);
    case 8: return (uint8_t)v;
    case 4: return (uint8_t)(v * 17);
    case 2: return (uint8_t)(v * 85);
    default: return v ? 255 : 0;
    }
}

/* One unfiltered row of n pixels -> grey. */
static void row_to_grey(const png_t *p, const uint8_t *row, int n, uint8_t *g)
{
    for (int x = 0; x < n; x++) {
        int v;
        switch (p->ctype) {
        case 0: {
            const uint32_t s = sample(p, row, x, 0);
            v = (p->has_key && s == p->key[0]) ? 255 : to8(p, s);
            break;
        }
        case 2: {
            const uint32_t r = sample(p, row, x, 0), gg = sample(p, row, x, 1), b = sample(p, row, x, 2);
            v = (p->has_key && r == p->key[0] && gg == p->key[1] && b == p->key[2])
                    ? 255
                    : luma(to8(p, r), to8(p, gg), to8(p, b));
            break;
        }
        case 3:
            v = p->pal_grey[sample(p, row, x, 0) & 0xFF];
            break;
        case 4:
            v = on_white(to8(p, sample(p, row, x, 0)), to8(p, sample(p, row, x, 1)));
            break;
        default: /* 6 */
            v = on_white(luma(to8(p, sample(p, row, x, 0)), to8(p, sample(p, row, x, 1)), to8(p, sample(p, row, x, 2))),
                         to8(p, sample(p, row, x, 3)));
            break;
        }
        g[x] = (uint8_t)v;
    }
}

/* ---- reduction ---------------------------------------------------------------------------- */

int rd_png_pick_reduce(int w, int h, int box_w, int box_h)
{
    int fw, fh;
    rd_cover_fit(w, h, box_w, box_h, &fw, &fh);
    int r = w / fw < h / fh ? w / fw : h / fh;
    return r < 1 ? 1 : r;
}

typedef struct {
    rd_grey_t *out;
    int r, src_w, src_h;
    uint32_t *acc; /* out->w sums */
    int rows;      /* source rows in acc */
    int oy;
} reducer_t;

static void reduce_row(reducer_t *rd, const uint8_t *g, int y)
{
    const int r = rd->r;
    if (r == 1) {
        memcpy(rd->out->px + (size_t)y * rd->out->w, g, (size_t)rd->src_w);
        return;
    }
    for (int x = 0; x < rd->src_w; x++) {
        rd->acc[x / r] += g[x];
    }
    rd->rows++;
    if (rd->rows == r || y == rd->src_h - 1) {
        uint8_t *o = rd->out->px + (size_t)rd->oy * rd->out->w;
        for (int ox = 0; ox < rd->out->w; ox++) {
            const int cols = (ox + 1) * r <= rd->src_w ? r : rd->src_w - ox * r;
            const uint32_t n = (uint32_t)cols * (uint32_t)rd->rows;
            o[ox] = (uint8_t)((rd->acc[ox] + n / 2) / n);
            rd->acc[ox] = 0;
        }
        rd->rows = 0;
        rd->oy++;
    }
}

/* ---- the scanline stream -------------------------------------------------------------------- */

typedef struct {
    const png_t *p;
    reducer_t *rd;
    uint8_t *full;          /* interlaced: the whole grey image */
    uint8_t *cur, *prev;    /* 1 + rowbytes each: filter byte, then the row */
    uint8_t *grey;          /* one row of grey */
    int pass;               /* 0..6 interlaced, 0 otherwise */
    int pw, ph;             /* this pass's size */
    size_t rowbytes, have;  /* bytes of the current row (with its filter byte) */
    int y;                  /* row within the pass */
    bool done, bad;
} stream_t;

static const int A7[7][4] = {/* x0, y0, dx, dy */
                             {0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                             {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};

static size_t row_bytes(const png_t *p, int w)
{
    return ((size_t)w * (size_t)(p->channels * p->depth) + 7) / 8;
}

/* Moves to the next pass that has pixels (or ends the stream). */
static void start_pass(stream_t *s, int pass)
{
    const png_t *p = s->p;
    for (; pass < 7; pass++) {
        if (!p->interlace) {
            s->pw = p->w;
            s->ph = p->h;
        } else {
            s->pw = (p->w - A7[pass][0] + A7[pass][2] - 1) / A7[pass][2];
            s->ph = (p->h - A7[pass][1] + A7[pass][3] - 1) / A7[pass][3];
            if (s->pw <= 0 || s->ph <= 0) {
                continue;
            }
        }
        s->pass = pass;
        s->rowbytes = row_bytes(p, s->pw);
        s->have = 0;
        s->y = 0;
        memset(s->prev, 0, s->rowbytes + 1);
        return;
    }
    s->done = true;
}

static void finish_row(stream_t *s)
{
    const png_t *p = s->p;
    if (!unfilter(s->cur[0], s->cur + 1, s->prev + 1, s->rowbytes, p->bpp)) {
        s->bad = true;
        return;
    }
    row_to_grey(p, s->cur + 1, s->pw, s->grey);
    if (!p->interlace) {
        reduce_row(s->rd, s->grey, s->y);
    } else {
        const int *a = A7[s->pass];
        uint8_t *dst = s->full + (size_t)(a[1] + s->y * a[3]) * p->w;
        for (int i = 0; i < s->pw; i++) {
            dst[a[0] + i * a[2]] = s->grey[i];
        }
    }
    uint8_t *t = s->prev;
    s->prev = s->cur;
    s->cur = t;
    s->have = 0;
    if (++s->y == s->ph) {
        start_pass(s, p->interlace ? s->pass + 1 : 7);
    }
}

static void feed(stream_t *s, const uint8_t *d, size_t n)
{
    while (n && !s->done && !s->bad) {
        size_t k = s->rowbytes + 1 - s->have;
        if (k > n) {
            k = n;
        }
        memcpy(s->cur + s->have, d, k);
        s->have += k;
        d += k;
        n -= k;
        if (s->have == s->rowbytes + 1) {
            finish_row(s);
        }
    }
}

/* Inflates the IDAT chunks from first_idat into the stream. */
static int inflate_idat(stream_t *s, size_t first_idat)
{
    const png_t *p = s->p;
    tinfl_decompressor *d = rd_cover_malloc(sizeof(*d));
    uint8_t *dict = rd_cover_malloc(TINFL_LZ_DICT_SIZE);
    if (!d || !dict) {
        free(d);
        free(dict);
        return RD_JPEG_E_NOMEM;
    }
    tinfl_init(d);
    size_t dict_ofs = 0, pos = first_idat;
    tinfl_status st = TINFL_STATUS_NEEDS_MORE_INPUT;
    int e = RD_JPEG_OK;
    while (!s->done && !s->bad && st != TINFL_STATUS_DONE) {
        if (pos + 12 > p->len || memcmp(p->png + pos + 4, "IDAT", 4) != 0) {
            break; /* no more image data: the picture is cut short */
        }
        const uint32_t n = be32(p->png + pos);
        if (n > p->len - pos - 12) {
            break;
        }
        const uint8_t *in = p->png + pos + 8;
        pos += 12 + n;
        const bool more = pos + 12 <= p->len && memcmp(p->png + pos + 4, "IDAT", 4) == 0;
        size_t in_pos = 0;
        for (;;) {
            size_t in_n = n - in_pos, out_n = TINFL_LZ_DICT_SIZE - dict_ofs;
            st = tinfl_decompress(d, in + in_pos, &in_n, dict, dict + dict_ofs, &out_n,
                                  TINFL_FLAG_PARSE_ZLIB_HEADER | (more ? TINFL_FLAG_HAS_MORE_INPUT : 0));
            in_pos += in_n;
            feed(s, dict + dict_ofs, out_n);
            dict_ofs = (dict_ofs + out_n) & (TINFL_LZ_DICT_SIZE - 1);
            if (st < 0) {
                e = RD_JPEG_E_FORMAT;
                goto out;
            }
            if (st == TINFL_STATUS_DONE || s->done || s->bad) {
                break;
            }
            if (st == TINFL_STATUS_NEEDS_MORE_INPUT && in_pos == n) {
                break; /* the next IDAT chunk */
            }
            if (st == TINFL_STATUS_NEEDS_MORE_INPUT && !more) {
                break;
            }
        }
    }
    if (s->bad || !s->done) {
        e = RD_JPEG_E_FORMAT; /* a bad filter, or the data ended before the last row */
    }
out:
    free(d);
    free(dict);
    return e;
}

/* ---- the decoder ----------------------------------------------------------------------------- */

int rd_png_decode_grey(const uint8_t *png, size_t len, int box_w, int box_h, rd_grey_t *out)
{
    memset(out, 0, sizeof(*out));
    if (box_w < 1 || box_h < 1) {
        return RD_JPEG_E_FORMAT;
    }
    png_t p;
    memset(&p, 0, sizeof(p));
    int e = parse_ihdr(&p, png, len);
    if (e) {
        return e;
    }
    if ((uint64_t)p.w * (uint64_t)p.h > RD_PNG_MAX_PIXELS ||
        (p.interlace && (uint64_t)p.w * (uint64_t)p.h > RD_PNG_MAX_INTERLACED)) {
        return RD_JPEG_E_TOO_BIG;
    }
    size_t first_idat;
    e = parse_chunks(&p, &first_idat);
    if (e) {
        return e;
    }
    reducer_t rd = {.out = out, .src_w = p.w, .src_h = p.h};
    rd.r = rd_png_pick_reduce(p.w, p.h, box_w, box_h);
    out->w = (p.w + rd.r - 1) / rd.r;
    out->h = (p.h + rd.r - 1) / rd.r;
    const size_t rb = row_bytes(&p, p.w) + 1;
    stream_t s = {.p = &p, .rd = &rd};
    out->px = rd_cover_malloc((size_t)out->w * (size_t)out->h);
    rd.acc = rd.r > 1 ? rd_cover_malloc((size_t)out->w * sizeof(uint32_t)) : NULL;
    if (rd.acc) {
        memset(rd.acc, 0, (size_t)out->w * sizeof(uint32_t));
    }
    s.cur = rd_cover_malloc(rb);
    s.prev = rd_cover_malloc(rb);
    s.grey = rd_cover_malloc((size_t)p.w);
    if (p.interlace) {
        s.full = rd_cover_malloc((size_t)p.w * (size_t)p.h);
    }
    if (!out->px || (rd.r > 1 && !rd.acc) || !s.cur || !s.prev || !s.grey || (p.interlace && !s.full)) {
        e = RD_JPEG_E_NOMEM;
    } else {
        start_pass(&s, 0);
        e = inflate_idat(&s, first_idat);
        if (!e && p.interlace) {
            for (int y = 0; y < p.h; y++) {
                reduce_row(&rd, s.full + (size_t)y * p.w, y);
            }
        }
    }
    free(rd.acc);
    free(s.cur);
    free(s.prev);
    free(s.grey);
    free(s.full);
    if (e) {
        rd_grey_free(out);
    }
    return e;
}
