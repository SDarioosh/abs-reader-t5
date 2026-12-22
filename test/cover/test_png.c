/* The PNG decoder for book pictures (main/cover/rd_png.c) against libpng: every colour type
 * and bit depth, palettes with and without transparency, a transparent colour key, Adam7
 * interlacing and every row filter (libpng chooses them per row), at full size and reduced;
 * and damaged or unsupported files, which must fail cleanly. All images are generated here. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <zlib.h>

#include "../sync/check.h"
#include "rd_png.h"

/* ---- writing test PNGs with libpng ---------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len, cap;
} mem_t;

static void mem_write(png_structp png, png_bytep d, png_size_t n)
{
    mem_t *m = png_get_io_ptr(png);
    if (m->len + n > m->cap) {
        m->cap = (m->len + n) * 2;
        m->data = realloc(m->data, m->cap);
    }
    memcpy(m->data + m->len, d, n);
    m->len += n;
}

static void mem_flush(png_structp png)
{
    (void)png;
}

typedef struct {
    int w, h, ctype, depth;
    bool interlace;
    int npal;          /* palette entries (ctype 3) */
    int ntrns;         /* tRNS entries for a palette; 1 for a colour key */
} spec_t;

static int channels(int ctype)
{
    return ctype == 0 || ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 2 ? 3 : 4;
}

/* A sample for pixel x, y, channel k, max = 2^depth - 1: smooth ramps and some noise, so the
 * encoder picks different filters for different rows. */
static unsigned sample(const spec_t *s, int x, int y, int k, unsigned max)
{
    unsigned v = (unsigned)(x * 37 + y * 11 + k * 101);
    if ((y / 7) % 3 == 1) {
        v = (unsigned)((x * 2654435761u + y * 40503u + k * 977u) >> 7);
    }
    if (s->ctype == 3) {
        return v % (unsigned)s->npal;
    }
    if (k == channels(s->ctype) - 1 && (s->ctype == 4 || s->ctype == 6)) {
        /* alpha: opaque, transparent and half in bands */
        const int band = (x / 5) % 3;
        return band == 0 ? max : band == 1 ? 0 : max / 2;
    }
    return max == 65535 ? (v * 2731u) & 0xFFFF : v % (max + 1);
}

static uint8_t *make_png(const spec_t *s, size_t *len)
{
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    mem_t m = {0};
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        free(m.data);
        return NULL;
    }
    png_set_write_fn(png, &m, mem_write, mem_flush);
    png_set_IHDR(png, info, (png_uint_32)s->w, (png_uint_32)s->h, s->depth, s->ctype,
                 s->interlace ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_color pal[256];
    png_byte trns[256];
    for (int i = 0; i < 256; i++) {
        pal[i] = (png_color){(png_byte)(i * 7), (png_byte)(255 - i * 3), (png_byte)(i * 13)};
        trns[i] = (png_byte)(i * 41);
    }
    if (s->ctype == 3) {
        png_set_PLTE(png, info, pal, s->npal);
        if (s->ntrns) {
            png_set_tRNS(png, info, trns, s->ntrns, NULL);
        }
    } else if (s->ntrns && (s->ctype == 0 || s->ctype == 2)) {
        /* the colour of pixel (3, 0): some pixels match it exactly */
        const unsigned max = (1u << s->depth) - 1;
        png_color_16 key = {0};
        key.gray = (png_uint_16)sample(s, 3, 0, 0, max);
        key.red = (png_uint_16)sample(s, 3, 0, 0, max);
        key.green = (png_uint_16)sample(s, 3, 0, 1, max);
        key.blue = (png_uint_16)sample(s, 3, 0, 2, max);
        png_set_tRNS(png, info, NULL, 0, &key);
    }
    png_set_filter(png, 0, PNG_ALL_FILTERS);
    png_write_info(png, info);
    const int ch = channels(s->ctype);
    const size_t rb = ((size_t)s->w * ch * s->depth + 7) / 8;
    uint8_t *img = calloc((size_t)s->h, rb);
    png_bytep *rows = malloc(sizeof(png_bytep) * (size_t)s->h);
    const unsigned max = (1u << s->depth) - 1;
    for (int y = 0; y < s->h; y++) {
        uint8_t *row = img + (size_t)y * rb;
        rows[y] = row;
        for (int x = 0; x < s->w; x++) {
            for (int k = 0; k < ch; k++) {
                const unsigned v = sample(s, x, y, k, max);
                if (s->depth == 16) {
                    row[((size_t)x * ch + k) * 2] = (uint8_t)(v >> 8);
                    row[((size_t)x * ch + k) * 2 + 1] = (uint8_t)v;
                } else if (s->depth == 8) {
                    row[(size_t)x * ch + k] = (uint8_t)v;
                } else {
                    const int per = 8 / s->depth;
                    row[x / per] |= (uint8_t)(v << (8 - s->depth * (x % per + 1)));
                }
            }
        }
    }
    png_write_image(png, rows);
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    free(rows);
    free(img);
    *len = m.len;
    return m.data;
}

/* ---- the reference: libpng's decode, composited the same way ---------------------------------- */

typedef struct {
    const uint8_t *p;
    size_t left;
} rd_t;

static void mem_read(png_structp png, png_bytep d, png_size_t n)
{
    rd_t *r = png_get_io_ptr(png);
    if (n > r->left) {
        png_error(png, "short");
    }
    memcpy(d, r->p, n);
    r->p += n;
    r->left -= n;
}

/* Grey 0..255: luma (77 R + 150 G + 29 B) >> 8, alpha over white, as rd_png.c defines it. */
static uint8_t *reference(const uint8_t *data, size_t len, int *w, int *h)
{
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    rd_t r = {data, len};
    uint8_t *volatile rgba = NULL, *volatile grey = NULL;
    png_bytep *volatile rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, NULL);
        free(rgba);
        free(grey);
        free(rows);
        return NULL;
    }
    png_set_read_fn(png, &r, mem_read);
    png_read_info(png, info);
    png_set_expand(png);
    png_set_strip_16(png); /* the high byte, as rd_png.c takes it */
    png_set_gray_to_rgb(png);
    png_set_add_alpha(png, 0xFF, PNG_FILLER_AFTER);
    png_set_interlace_handling(png);
    png_read_update_info(png, info);
    *w = (int)png_get_image_width(png, info);
    *h = (int)png_get_image_height(png, info);
    rgba = malloc((size_t)*w * *h * 4);
    rows = malloc(sizeof(png_bytep) * (size_t)*h);
    for (int y = 0; y < *h; y++) {
        rows[y] = rgba + (size_t)y * *w * 4;
    }
    png_read_image(png, rows);
    png_destroy_read_struct(&png, &info, NULL);
    grey = malloc((size_t)*w * *h);
    for (size_t i = 0; i < (size_t)*w * *h; i++) {
        const uint8_t *p = rgba + 4 * i;
        const int l = (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8, a = p[3];
        grey[i] = (uint8_t)((l * a + 255 * (255 - a) + 127) / 255);
    }
    free(rgba);
    free(rows);
    return grey;
}

/* ---- tests ------------------------------------------------------------------------------------ */

static void check_spec(const spec_t *s)
{
    char what[96];
    snprintf(what, sizeof(what), "%dx%d type %d depth %d%s pal %d trns %d", s->w, s->h, s->ctype, s->depth,
             s->interlace ? " interlaced" : "", s->npal, s->ntrns);
    size_t len = 0;
    uint8_t *png = make_png(s, &len);
    CHECK(png != NULL);
    int rw, rh;
    uint8_t *ref = png ? reference(png, len, &rw, &rh) : NULL;
    CHECK(ref != NULL);
    if (!png || !ref) {
        free(png);
        free(ref);
        return;
    }
    int pw = 0, ph = 0;
    CHECK_EQ_INT(rd_png_probe(png, len, &pw, &ph), RD_JPEG_OK);
    CHECK(pw == s->w && ph == s->h);
    /* full size, then reduced by 2 and 3 (box averages of the reference) */
    const int boxes[3][2] = {{s->w, s->h}, {s->w / 2, s->h / 2}, {s->w / 3, s->h / 3}};
    for (int b = 0; b < 3; b++) {
        rd_grey_t g;
        const int e = rd_png_decode_grey(png, len, boxes[b][0], boxes[b][1], &g);
        if (e != RD_JPEG_OK) {
            fprintf(stderr, "%s box %d: error %d\n", what, b, e);
            CHECK_EQ_INT(e, RD_JPEG_OK);
            continue;
        }
        const int r = rd_png_pick_reduce(s->w, s->h, boxes[b][0], boxes[b][1]);
        CHECK_EQ_INT(r, b + 1);
        CHECK_EQ_INT(g.w, (s->w + r - 1) / r);
        CHECK_EQ_INT(g.h, (s->h + r - 1) / r);
        int bad = 0;
        for (int oy = 0; oy < g.h; oy++) {
            for (int ox = 0; ox < g.w; ox++) {
                unsigned sum = 0, n = 0;
                for (int y = oy * r; y < oy * r + r && y < s->h; y++) {
                    for (int x = ox * r; x < ox * r + r && x < s->w; x++) {
                        sum += ref[(size_t)y * s->w + x];
                        n++;
                    }
                }
                const int want = (int)((sum + n / 2) / n), got = g.px[(size_t)oy * g.w + ox];
                if (abs(want - got) > 0) {
                    if (bad++ < 3) {
                        fprintf(stderr, "%s r %d: (%d,%d) %d, libpng %d\n", what, r, ox, oy, got, want);
                    }
                }
            }
        }
        CHECK_EQ_INT(bad, 0);
        rd_grey_free(&g);
    }
    free(png);
    free(ref);
}

static void test_against_libpng(void)
{
    const int depths[5][6] = {/* per colour type: allowed depths, 0-terminated */
                              {1, 2, 4, 8, 16, 0}, {0}, {8, 16, 0}, {1, 2, 4, 8, 0}, {8, 16, 0}};
    int n = 0;
    for (int ctype = 0; ctype <= 6; ctype++) {
        const int *d = ctype <= 4 ? depths[ctype] : depths[2];
        if (ctype == 1 || ctype == 5) {
            continue;
        }
        for (; *d; d++) {
            for (int il = 0; il < 2; il++) {
                for (int t = 0; t < 2; t++) {
                    spec_t s = {37 + ctype, 29 + *d, ctype, *d, il == 1, 0, 0};
                    if (ctype == 3) {
                        const int maxp = 1 << *d;
                        s.npal = maxp < 200 ? maxp : 200;
                        s.ntrns = t ? s.npal / 2 + 1 : 0;
                    } else if (ctype == 0 || ctype == 2) {
                        s.ntrns = t;
                    } else if (t) {
                        continue; /* alpha already: no tRNS */
                    }
                    check_spec(&s);
                    n++;
                }
            }
        }
    }
    /* a bigger one, reduced a lot */
    check_spec(&(spec_t){600, 450, 2, 8, false, 0, 0});
    check_spec(&(spec_t){301, 199, 6, 16, true, 0, 0});
    printf("png: %d colour type / depth / interlace / transparency combinations against libpng\n", n + 2);
}

/* ---- hand-made damaged files ------------------------------------------------------------------ */

static size_t chunk(uint8_t *out, const char *type, const uint8_t *data, uint32_t n)
{
    out[0] = (uint8_t)(n >> 24);
    out[1] = (uint8_t)(n >> 16);
    out[2] = (uint8_t)(n >> 8);
    out[3] = (uint8_t)n;
    memcpy(out + 4, type, 4);
    if (n) {
        memcpy(out + 8, data, n);
    }
    const uint32_t c = (uint32_t)crc32(crc32(0, out + 4, 4), data, n);
    out[8 + n] = (uint8_t)(c >> 24);
    out[9 + n] = (uint8_t)(c >> 16);
    out[10 + n] = (uint8_t)(c >> 8);
    out[11 + n] = (uint8_t)c;
    return 12 + n;
}

/* A w x h 8-bit grey PNG whose rows (filter byte + w bytes each) are given raw. */
static uint8_t *hand_png(uint32_t w, uint32_t h, int depth, int ctype, const uint8_t *rows, size_t rows_len,
                         bool with_idat, size_t *len)
{
    uint8_t *out = malloc(1024 + rows_len * 2);
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    memcpy(out, sig, 8);
    size_t o = 8;
    const uint8_t ihdr[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                              (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h,
                              (uint8_t)depth,     (uint8_t)ctype,     0,                 0,
                              0};
    o += chunk(out + o, "IHDR", ihdr, 13);
    if (with_idat) {
        uLongf clen = compressBound(rows_len);
        uint8_t *comp = malloc(clen);
        compress(comp, &clen, rows, rows_len);
        o += chunk(out + o, "IDAT", comp, (uint32_t)clen);
        free(comp);
    }
    o += chunk(out + o, "IEND", NULL, 0);
    *len = o;
    return out;
}

static void expect(const uint8_t *png, size_t len, int err, const char *what)
{
    rd_grey_t g;
    const int e = rd_png_decode_grey(png, len, 100, 100, &g);
    if (e != err) {
        fprintf(stderr, "%s: %d, want %d\n", what, e, err);
    }
    CHECK_EQ_INT(e, err);
    CHECK(g.px == NULL);
}

static void test_bad_input(void)
{
    uint8_t rows[4 * 9];
    for (int y = 0; y < 4; y++) {
        rows[y * 9] = 0;
        for (int x = 0; x < 8; x++) {
            rows[y * 9 + 1 + x] = (uint8_t)(x * 30);
        }
    }
    size_t len;
    uint8_t *ok = hand_png(8, 4, 8, 0, rows, sizeof(rows), true, &len);
    rd_grey_t g;
    CHECK_EQ_INT(rd_png_decode_grey(ok, len, 8, 4, &g), RD_JPEG_OK);
    CHECK(g.w == 8 && g.h == 4 && g.px && g.px[3] == 90);
    rd_grey_free(&g);
    /* truncated anywhere */
    for (size_t cut = 1; cut < len - 12; cut += 7) {
        expect(ok, cut, cut < 33 ? RD_JPEG_E_FORMAT : RD_JPEG_E_FORMAT, "truncated");
    }
    free(ok);
    /* a filter type that doesn't exist */
    rows[9 * 2] = 7;
    uint8_t *bad = hand_png(8, 4, 8, 0, rows, sizeof(rows), true, &len);
    expect(bad, len, RD_JPEG_E_FORMAT, "filter 7");
    free(bad);
    rows[9 * 2] = 0;
    /* fewer rows than the header says */
    bad = hand_png(8, 6, 8, 0, rows, sizeof(rows), true, &len);
    expect(bad, len, RD_JPEG_E_FORMAT, "rows missing");
    free(bad);
    /* no image data at all */
    bad = hand_png(8, 4, 8, 0, rows, sizeof(rows), false, &len);
    expect(bad, len, RD_JPEG_E_FORMAT, "no IDAT");
    free(bad);
    /* a colour type / depth pair the format doesn't have, and a palette picture without PLTE */
    bad = hand_png(8, 4, 4, 2, rows, sizeof(rows), true, &len);
    expect(bad, len, RD_JPEG_E_FORMAT, "RGB at 4 bits");
    free(bad);
    bad = hand_png(8, 4, 8, 3, rows, sizeof(rows), true, &len);
    expect(bad, len, RD_JPEG_E_FORMAT, "no palette");
    free(bad);
    /* too big: refused from the header, before any decoding */
    bad = hand_png(9000, 4, 8, 0, rows, sizeof(rows), true, &len);
    expect(bad, len, RD_JPEG_E_TOO_BIG, "too wide");
    int w, h;
    CHECK_EQ_INT(rd_png_probe(bad, len, &w, &h), RD_JPEG_E_TOO_BIG);
    free(bad);
    bad = hand_png(6000, 6000, 8, 0, rows, sizeof(rows), true, &len);
    expect(bad, len, RD_JPEG_E_TOO_BIG, "too many pixels");
    free(bad);
    /* not a PNG */
    static const uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0};
    expect(jpeg, sizeof(jpeg), RD_JPEG_E_FORMAT, "a JPEG");
    expect(NULL, 0, RD_JPEG_E_FORMAT, "NULL");
    CHECK_EQ_INT(rd_png_probe(jpeg, sizeof(jpeg), &w, &h), RD_JPEG_E_FORMAT);
}

int main(void)
{
    test_against_libpng();
    test_bad_input();
    CHECK_DONE();
}
