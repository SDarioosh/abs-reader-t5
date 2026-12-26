/* The built-in JPEG decoder (main/cover/rd_jpeg.c) on files written here, without libjpeg:
 * a tiny baseline writer whose blocks are flat (a DC term and an end of block), with any
 * sampling factors, quantisation and restart interval, so each test knows every pixel. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../sync/check.h"
#include "rd_jpeg.h"

/* ---- writing test JPEGs ------------------------------------------------------------------ */

typedef struct {
    uint8_t *b;
    size_t n, cap;
    uint32_t acc;
    int nacc;
} buf_t;

static void put(buf_t *o, uint8_t v)
{
    if (o->n == o->cap) {
        o->cap = o->cap ? o->cap * 2 : 1024;
        o->b = realloc(o->b, o->cap);
    }
    o->b[o->n++] = v;
}

static void put16(buf_t *o, unsigned v)
{
    put(o, (uint8_t)(v >> 8));
    put(o, (uint8_t)v);
}

/* Entropy-coded bits, MSB first, with 0xFF stuffed. */
static void bits(buf_t *o, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        o->acc = o->acc << 1 | ((v >> i) & 1);
        if (++o->nacc == 8) {
            put(o, (uint8_t)o->acc);
            if ((o->acc & 0xFF) == 0xFF) {
                put(o, 0);
            }
            o->acc = 0;
            o->nacc = 0;
        }
    }
}

static void pad(buf_t *o)
{
    while (o->nacc) {
        bits(o, 1, 1);
    }
}

/* DC table 0: the 12 categories as 4-bit codes 0..11. AC table 0: end of block alone, "0",
 * or (zero_ac) "00" for a term of size 1 (as in the usual tables, where zero bits are never an
 * end of block) and "01" for the end of block. */
static void dc_term(buf_t *o, int diff, bool zero_ac)
{
    int s = 0;
    for (int a = diff < 0 ? -diff : diff; a; a >>= 1) {
        s++;
    }
    bits(o, (uint32_t)s, 4);
    if (s) {
        bits(o, (uint32_t)(diff < 0 ? diff - 1 : diff) & ((1u << s) - 1), s);
    }
    if (zero_ac) {
        bits(o, 1, 2);
    } else {
        bits(o, 0, 1); /* end of block */
    }
}

typedef struct {
    int w, h, ncomp;
    uint8_t sampling[3]; /* H << 4 | V */
    int restart;         /* MCUs per interval, 0 none */
    uint8_t q0;          /* the DC quantiser (the AC ones are 1) */
    bool zero_ac;        /* AC table: zero bits decode as a term, not an end of block */
    /* the first component's DC term (quantised) for its block bx, by */
    int (*luma)(int bx, int by, void *arg);
    void *arg;
} jgen_t;

/* The DC term of a flat block that decodes to grey v with quantiser 1. */
static int dc_for(int v)
{
    return (v - 128) * 8;
}

static uint8_t *make_jpeg(const jgen_t *g, size_t *len)
{
    buf_t o = {0};
    put(&o, 0xFF), put(&o, 0xD8);
    put(&o, 0xFF), put(&o, 0xDB), put16(&o, 2 + 65), put(&o, 0x00);
    for (int i = 0; i < 64; i++) {
        put(&o, i ? 1 : g->q0);
    }
    put(&o, 0xFF), put(&o, 0xC0), put16(&o, (unsigned)(8 + 3 * g->ncomp)), put(&o, 8);
    put16(&o, (unsigned)g->h), put16(&o, (unsigned)g->w), put(&o, (uint8_t)g->ncomp);
    int hmax = 1, vmax = 1;
    for (int c = 0; c < g->ncomp; c++) {
        put(&o, (uint8_t)(c + 1)), put(&o, g->sampling[c]), put(&o, 0);
        hmax = (g->sampling[c] >> 4) > hmax ? g->sampling[c] >> 4 : hmax;
        vmax = (g->sampling[c] & 15) > vmax ? g->sampling[c] & 15 : vmax;
    }
    put(&o, 0xFF), put(&o, 0xC4), put16(&o, 2 + 17 + 12), put(&o, 0x00);
    for (int l = 1; l <= 16; l++) {
        put(&o, l == 4 ? 12 : 0);
    }
    for (int s = 0; s < 12; s++) {
        put(&o, (uint8_t)s);
    }
    const int nac = g->zero_ac ? 2 : 1;
    put(&o, 0xFF), put(&o, 0xC4), put16(&o, (unsigned)(2 + 17 + nac)), put(&o, 0x10);
    for (int l = 1; l <= 16; l++) {
        put(&o, l == nac ? (uint8_t)nac : 0);
    }
    if (g->zero_ac) {
        put(&o, 0x01);
    }
    put(&o, 0x00);
    if (g->restart) {
        put(&o, 0xFF), put(&o, 0xDD), put16(&o, 4), put16(&o, (unsigned)g->restart);
    }
    put(&o, 0xFF), put(&o, 0xDA), put16(&o, (unsigned)(6 + 2 * g->ncomp)), put(&o, (uint8_t)g->ncomp);
    for (int c = 0; c < g->ncomp; c++) {
        put(&o, (uint8_t)(c + 1)), put(&o, 0x00);
    }
    put(&o, 0), put(&o, 63), put(&o, 0);
    const bool inter = g->ncomp > 1;
    const int mw = inter ? 8 * hmax : 8, mh = inter ? 8 * vmax : 8;
    const int mcux = (g->w + mw - 1) / mw, mcuy = (g->h + mh - 1) / mh;
    int pred[3] = {0}, mcus = 0, rst = 0;
    for (int my = 0; my < mcuy; my++) {
        for (int mx = 0; mx < mcux; mx++) {
            if (g->restart && mcus && mcus % g->restart == 0) {
                pad(&o);
                put(&o, 0xFF), put(&o, (uint8_t)(0xD0 + (rst++ & 7)));
                memset(pred, 0, sizeof(pred));
            }
            for (int c = 0; c < g->ncomp; c++) {
                const int ch = inter ? g->sampling[c] >> 4 : 1, cv = inter ? g->sampling[c] & 15 : 1;
                for (int by = 0; by < cv; by++) {
                    for (int bx = 0; bx < ch; bx++) {
                        const int dc = c == 0 ? g->luma(mx * ch + bx, my * cv + by, g->arg) : 0;
                        dc_term(&o, dc - pred[c], g->zero_ac);
                        pred[c] = dc;
                    }
                }
            }
            mcus++;
        }
    }
    pad(&o);
    put(&o, 0xFF), put(&o, 0xD9);
    *len = o.n;
    return o.b;
}

/* ---- odd sampling factors ---------------------------------------------------------------- */

/* Luma blocks black left of block column *arg, white from there on. */
static int luma_split(int bx, int by, void *arg)
{
    (void)by;
    return dc_for(bx < *(int *)arg ? 0 : 255);
}

/* A luminance sampled more coarsely than the chroma (T.81 allows any factors 1..4) still
 * covers the whole picture: each luma sample is hmax / H pixels wide and vmax / V tall. The
 * decoded grey has the picture's size, not the luma component's, or the cover comes out
 * squashed. */
static void test_coarse_luma(void)
{
    static const struct {
        uint8_t y, c; /* sampling of Y, and of Cb and Cr */
        int w, h;
    } cases[] = {
        {0x11, 0x21, 48, 16}, /* chroma twice as wide: luma blocks are 16 px wide */
        {0x11, 0x12, 16, 48}, /* chroma twice as tall */
        {0x11, 0x22, 40, 40},
        {0x12, 0x22, 40, 40},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int split = 1; /* the first luma block column black, the rest white */
        const jgen_t g = {.w = cases[i].w, .h = cases[i].h, .ncomp = 3,
                          .sampling = {cases[i].y, cases[i].c, cases[i].c}, .q0 = 1,
                          .luma = luma_split, .arg = &split};
        size_t len;
        uint8_t *jpg = make_jpeg(&g, &len);
        const int hmax = cases[i].c >> 4 > cases[i].y >> 4 ? cases[i].c >> 4 : cases[i].y >> 4;
        const int black_w = 8 * hmax / (cases[i].y >> 4); /* the first luma block, in pixels */
        rd_grey_t out;
        CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, g.w, g.h, &out), RD_JPEG_OK);
        CHECK_EQ_INT(out.w, g.w);
        CHECK_EQ_INT(out.h, g.h);
        if (out.px && out.w == g.w && out.h == g.h) {
            int wrong = 0;
            for (int y = 0; y < out.h; y++) {
                for (int x = 0; x < out.w; x++) {
                    const int want = x < black_w ? 0 : 255;
                    wrong += abs(out.px[y * out.w + x] - want) > 2;
                }
            }
            if (wrong) {
                fprintf(stderr, "coarse luma case %zu: %d pixels wrong\n", i, wrong);
            }
            CHECK_EQ_INT(wrong, 0);
        }
        rd_grey_free(&out);
        /* reduced: still the picture's aspect, rounded up as rd_jpeg_scaled says */
        CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, g.w / 4, g.h / 4, &out), RD_JPEG_OK);
        CHECK_EQ_INT(out.w, rd_jpeg_scaled(g.w, 2));
        CHECK_EQ_INT(out.h, rd_jpeg_scaled(g.h, 2));
        rd_grey_free(&out);
        free(jpg);
    }
}

/* ---- the DC predictor --------------------------------------------------------------------- */

static int luma_climb(int bx, int by, void *arg)
{
    const int cols = *(int *)arg;
    return 2047 * (by * cols + bx + 1); /* every block 2047 brighter than the one before */
}

/* The DC predictor is a running sum, unbounded by the syntax: past INT_MAX / quantiser its
 * product with the quantiser overflowed (undefined; on the device it wraps) and a block that
 * should clamp to white came out black. */
static void test_dc_overflow(void)
{
    int cols = 64;
    const jgen_t g = {.w = 8 * cols, .h = 8 * 66, .ncomp = 1, .sampling = {0x11}, .q0 = 255,
                      .luma = luma_climb, .arg = &cols};
    size_t len;
    uint8_t *jpg = make_jpeg(&g, &len);
    rd_grey_t out;
    CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, g.w, g.h, &out), RD_JPEG_OK);
    if (out.px) {
        int dark = 0;
        for (int i = 0; i < out.w * out.h; i++) {
            dark += out.px[i] != 255;
        }
        CHECK_EQ_INT(dark, 0); /* every term is far above white */
    }
    rd_grey_free(&out);
    free(jpg);
}

/* ---- data that ends early ------------------------------------------------------------------ */

static int luma_grey(int bx, int by, void *arg)
{
    (void)bx, (void)by, (void)arg;
    return dc_for(100);
}

/* A picture cut short after its headers: the decoder used to go on through every block of
 * the frame on zero bits (with the usual tables each one a block of terms to transform) before
 * saying so, about half a second on
 * the host for 8192 x 8192 and many seconds on the device, while a book converts. */
static void test_cut_short(void)
{
    const jgen_t g = {.w = 8192, .h = 8192, .ncomp = 1, .sampling = {0x11}, .q0 = 1, .zero_ac = true,
                      .luma = luma_grey};
    size_t len;
    uint8_t *jpg = make_jpeg(&g, &len);
    size_t sos = 2;
    while (sos + 1 < len && !(jpg[sos] == 0xFF && jpg[sos + 1] == 0xDA)) {
        sos++;
    }
    const size_t cuts[] = {sos + 2 + 8 + 3, sos + 2 + 8 + 200, len / 2};
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        rd_grey_t out;
        const clock_t t0 = clock();
        CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, cuts[i], 508, 904, &out), RD_JPEG_E_FORMAT);
        const double s = (double)(clock() - t0) / CLOCKS_PER_SEC;
        CHECK(out.px == NULL);
        if (i < 2 && s > 0.3) {
            fprintf(stderr, "cut at %zu: %.2f s to refuse\n", cuts[i], s);
            CHECK(s <= 0.3);
        }
    }
    rd_grey_t out;
    CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, 508, 904, &out), RD_JPEG_OK); /* whole: fine */
    CHECK(out.px && out.px[0] == 100);
    rd_grey_free(&out);
    free(jpg);
}

/* ---- the writer itself, on a layout every decoder takes ----------------------------------- */

static int luma_pattern(int bx, int by, void *arg)
{
    (void)arg;
    return dc_for(((bx * 5 + by * 3) % 16) * 17);
}

static void test_plain(void)
{
    const jgen_t g = {.w = 37, .h = 21, .ncomp = 3, .sampling = {0x22, 0x11, 0x11}, .restart = 2, .q0 = 1,
                      .luma = luma_pattern};
    size_t len;
    uint8_t *jpg = make_jpeg(&g, &len);
    rd_grey_t out;
    CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, g.w, g.h, &out), RD_JPEG_OK);
    CHECK(out.w == g.w && out.h == g.h);
    if (out.px && out.w == g.w && out.h == g.h) {
        int wrong = 0;
        for (int y = 0; y < out.h; y++) {
            for (int x = 0; x < out.w; x++) {
                wrong += abs(out.px[y * out.w + x] - ((x / 8 * 5 + y / 8 * 3) % 16) * 17) > 1;
            }
        }
        CHECK_EQ_INT(wrong, 0);
    }
    rd_grey_free(&out);
    free(jpg);
}

int main(void)
{
    test_plain();
    test_coarse_luma();
    test_dc_overflow();
    test_cut_short();
    CHECK_DONE();
}
