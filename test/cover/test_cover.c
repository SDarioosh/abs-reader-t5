/* Cover pipeline tests (main/cover, main/ui/ui_sleep.c, gfx_image4): JPEG probing and the
 * built-in decoder against libjpeg on generated test images (every sampling layout the
 * server can send, greyscale, restart markers, odd sizes; progressive, truncated and
 * non-JPEG data must fail cleanly), scale choice and aspect fit, tone and dither output, the
 * .rdc file round trip, and the Asleep screen rendered to PNGs for a look
 * (RD_RENDER_DIR, docs/TESTING.md). All images are drawn here: no real covers. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <jpeglib.h>

#include "../sync/check.h"
#include "epdiy.h"
#include "gfx.h"
#include "rd_cover.h"
#include "rd_jpeg.h"
#include "ui_sleep.h"

int t_write_png(const char *path, const uint8_t *img, int w, int h); /* test/book/testutil.c */

static const char *g_work = "work-cover";
static char g_render[512];

/* ---- generated test JPEGs ---- */

typedef enum { SYN_COVER, SYN_DARK, SYN_FLAT } syn_t;

typedef struct {
    int w, h;
    int ncomp;          /* 1 or 3 */
    int samp[3];        /* H << 4 | V per component (0: libjpeg default 4:2:0) */
    bool progressive;
    int restart;        /* MCUs per interval, 0 none */
    int quality;
    syn_t look;
} gen_t;

/* A made-up cover: a gradient, diagonal stripes at the top, a light disc and a dark band. */
static void synth(syn_t look, int x, int y, int w, int h, uint8_t rgb[3])
{
    if (look == SYN_FLAT) {
        rgb[0] = rgb[1] = rgb[2] = 128;
        return;
    }
    const double t = (double)y / (h > 1 ? h - 1 : 1);
    int r = (int)(20 + 200 * t), g = (int)(40 + 120 * t), b = (int)(90 + 60 * (1 - t));
    if (y < h / 6 && ((x + y) / 12) % 2 == 0) {
        r = 240, g = 200, b = 60;
    }
    const int dx = x - w / 2, dy = y - (int)(h * 0.55), rr = w / 4;
    if (dx * dx + dy * dy < rr * rr) {
        r = 250, g = 235, b = 180;
    }
    if (y > h * 8 / 10 && y < h * 9 / 10) {
        r = g = b = 10;
    }
    if (look == SYN_DARK) {
        r /= 6, g /= 6, b /= 6;
    }
    rgb[0] = (uint8_t)r, rgb[1] = (uint8_t)g, rgb[2] = (uint8_t)b;
}

static uint8_t *make_jpeg(const gen_t *g, size_t *len)
{
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned char *buf = NULL;
    unsigned long n = 0;
    jpeg_mem_dest(&c, &buf, &n);
    c.image_width = (JDIMENSION)g->w;
    c.image_height = (JDIMENSION)g->h;
    c.input_components = g->ncomp;
    c.in_color_space = g->ncomp == 1 ? JCS_GRAYSCALE : JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, g->quality ? g->quality : 85, TRUE);
    if (g->ncomp == 3 && g->samp[0]) {
        for (int i = 0; i < 3; i++) {
            c.comp_info[i].h_samp_factor = g->samp[i] >> 4;
            c.comp_info[i].v_samp_factor = g->samp[i] & 15;
        }
    }
    if (g->progressive) {
        jpeg_simple_progression(&c);
    }
    c.restart_interval = (unsigned)g->restart;
    jpeg_start_compress(&c, TRUE);
    uint8_t *row = malloc((size_t)g->w * 3);
    while (c.next_scanline < c.image_height) {
        const int y = (int)c.next_scanline;
        for (int x = 0; x < g->w; x++) {
            uint8_t rgb[3];
            synth(g->look, x, y, g->w, g->h, rgb);
            if (g->ncomp == 1) {
                row[x] = (uint8_t)((rgb[0] * 77 + rgb[1] * 150 + rgb[2] * 29) >> 8);
            } else {
                memcpy(row + 3 * x, rgb, 3);
            }
        }
        JSAMPROW rp = row;
        jpeg_write_scanlines(&c, &rp, 1);
    }
    free(row);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    *len = n;
    return buf;
}

static double mean_abs_diff(const rd_grey_t *a, const rd_grey_t *b)
{
    double s = 0;
    for (int i = 0; i < a->w * a->h; i++) {
        s += abs((int)a->px[i] - (int)b->px[i]);
    }
    return s / (a->w * a->h);
}

static double mean_grey(const rd_grey_t *g)
{
    double s = 0;
    for (int i = 0; i < g->w * g->h; i++) {
        s += g->px[i];
    }
    return s / (g->w * g->h);
}

/* ---- tests ---- */

static void test_fit_and_scale(void)
{
    int w, h;
    rd_cover_fit(540, 810, 540, 960, &w, &h);
    CHECK(w == 540 && h == 810);
    rd_cover_fit(600, 600, 540, 960, &w, &h);
    CHECK(w == 540 && h == 540);
    rd_cover_fit(300, 1000, 540, 960, &w, &h);
    CHECK(w == 288 && h == 960);
    rd_cover_fit(96, 144, 48, 72, &w, &h);
    CHECK(w == 48 && h == 72);
    rd_cover_fit(1000, 10, 48, 72, &w, &h);
    CHECK(w == 48 && h == 1); /* never 0 */
    CHECK_EQ_INT(rd_jpeg_pick_scale(540, 810, 48, 72), 3);
    CHECK_EQ_INT(rd_jpeg_pick_scale(540, 810, 200, 300), 1);
    CHECK_EQ_INT(rd_jpeg_pick_scale(540, 810, 540, 960), 0);
    CHECK_EQ_INT(rd_jpeg_pick_scale(96, 144, 48, 72), 1);
    CHECK_EQ_INT(rd_jpeg_pick_scale(100, 100, 48, 72), 1);
    CHECK_EQ_INT(rd_jpeg_pick_scale(40, 60, 48, 72), 0); /* smaller than the box: upscaled */
    CHECK_EQ_INT(rd_jpeg_scaled(543, 3), 68);
    CHECK_EQ_INT(rd_jpeg_scaled(540, 1), 270);
}

/* Every layout ABS's ffmpeg or another encoder may produce, decoded by the built-in decoder and
 * by libjpeg at every reduction: same size, nearly the same pixels. */
static void test_decoders_agree(void)
{
    const struct {
        const char *name;
        gen_t g;
        bool rom; /* what the device sends to the ROM decoder */
    } cases[] = {
        {"4:2:0", {300, 450, 3, {0}, false, 0, 85, SYN_COVER}, true},
        {"4:4:4", {300, 450, 3, {0x11, 0x11, 0x11}, false, 0, 85, SYN_COVER}, true},
        {"ffmpeg 4:4:4 (1x2)", {540, 810, 3, {0x12, 0x12, 0x12}, false, 0, 85, SYN_COVER}, false},
        {"4:2:2", {300, 450, 3, {0x21, 0x11, 0x11}, false, 0, 85, SYN_COVER}, true},
        {"4:4:0", {300, 450, 3, {0x12, 0x11, 0x11}, false, 0, 85, SYN_COVER}, false},
        {"grey", {300, 450, 1, {0}, false, 0, 85, SYN_COVER}, false},
        {"restarts", {301, 451, 3, {0}, false, 3, 90, SYN_COVER}, true},
        {"odd size 4:2:0", {97, 143, 3, {0}, false, 0, 75, SYN_COVER}, true},
        {"1 pixel", {1, 1, 3, {0}, false, 0, 85, SYN_COVER}, true},
        {"high quality", {200, 300, 3, {0x22, 0x11, 0x11}, false, 0, 100, SYN_COVER}, true},
    };
    const int boxes[4][2] = {{2000, 2000}, {200, 300}, {100, 150}, {30, 45}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        size_t len;
        uint8_t *jpg = make_jpeg(&cases[i].g, &len);
        rd_jpeg_info_t info;
        CHECK_EQ_INT(rd_jpeg_probe(jpg, len, &info), RD_JPEG_OK);
        CHECK(info.width == cases[i].g.w && info.height == cases[i].g.h && info.ncomp == cases[i].g.ncomp);
        if (rd_jpeg_rom_compatible(&info) != cases[i].rom) {
            fprintf(stderr, "%s: ROM compatible %d, expected %d\n", cases[i].name, rd_jpeg_rom_compatible(&info),
                    cases[i].rom);
            check_failures++;
        }
        for (int b = 0; b < 4; b++) {
            rd_grey_t mine, ref;
            const int e1 = rd_jpeg_decode_builtin(jpg, len, boxes[b][0], boxes[b][1], &mine);
            const int e2 = rd_jpeg_decode_grey(jpg, len, boxes[b][0], boxes[b][1], &ref);
            CHECK_EQ_INT(e1, RD_JPEG_OK);
            CHECK_EQ_INT(e2, RD_JPEG_OK);
            if (e1 || e2) {
                rd_grey_free(&mine);
                rd_grey_free(&ref);
                continue;
            }
            if (mine.w != ref.w || mine.h != ref.h) {
                fprintf(stderr, "%s box %d: built-in %dx%d, libjpeg %dx%d\n", cases[i].name, b, mine.w, mine.h,
                        ref.w, ref.h);
                check_failures++;
            } else {
                const double d = mean_abs_diff(&mine, &ref);
                /* full size: float IDCT vs libjpeg's integer one; reduced: box average vs
                 * libjpeg's scaled IDCT */
                const double limit = b == 0 ? 0.5 : 1.0;
                if (d > limit) {
                    fprintf(stderr, "%s box %d (%dx%d): mean difference %.2f > %.1f\n", cases[i].name, b,
                            mine.w, mine.h, d, limit);
                    check_failures++;
                }
            }
            rd_grey_free(&mine);
            rd_grey_free(&ref);
        }
        free(jpg);
    }
}

static void test_bad_input(void)
{
    rd_grey_t g;
    const gen_t base = {300, 450, 3, {0}, false, 0, 85, SYN_COVER};
    gen_t pg = base;
    pg.progressive = true;
    size_t len;
    uint8_t *jpg = make_jpeg(&pg, &len);
    rd_jpeg_info_t info;
    CHECK_EQ_INT(rd_jpeg_probe(jpg, len, &info), RD_JPEG_E_UNSUPPORTED);
    CHECK(info.progressive && info.width == 300);
    CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, 48, 72, &g), RD_JPEG_E_UNSUPPORTED);
    CHECK(g.px == NULL);
    CHECK_EQ_INT(rd_jpeg_decode_grey(jpg, len, 48, 72, &g), RD_JPEG_E_UNSUPPORTED);
    char path[600];
    snprintf(path, sizeof(path), "%s/never.rdc", g_work);
    const rd_cover_target_t t = {path, 48, 72};
    CHECK_EQ_INT(rd_cover_make(jpg, len, &t, 1), RD_JPEG_E_UNSUPPORTED);
    struct stat st;
    CHECK(stat(path, &st) != 0);
    free(jpg);

    jpg = make_jpeg(&base, &len);
    /* cut in the middle of the data, at the header, and right after the SOI */
    const size_t cuts[] = {len / 2, len - 40, 200, 3};
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        const int e = rd_jpeg_decode_builtin(jpg, cuts[i], 300, 450, &g);
        CHECK(e == RD_JPEG_E_FORMAT);
        CHECK(g.px == NULL);
        CHECK(rd_jpeg_decode_grey(jpg, cuts[i], 300, 450, &g) == RD_JPEG_E_FORMAT);
    }
    /* flipped bytes in the entropy data: an error or a picture, never a crash (ASan) */
    for (int k = 0; k < 40; k++) {
        uint8_t *bad = malloc(len);
        memcpy(bad, jpg, len);
        for (int j = 0; j < 8; j++) {
            bad[700 + (size_t)((k * 131 + j * 977) % (int)(len - 702))] ^= (uint8_t)(1 + k + j);
        }
        if (rd_jpeg_decode_builtin(bad, len, 300, 450, &g) == RD_JPEG_OK) {
            CHECK(g.w == 300 && g.h == 450);
            rd_grey_free(&g);
        }
        free(bad);
    }
    free(jpg);
    const uint8_t png[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13};
    CHECK_EQ_INT(rd_jpeg_probe(png, sizeof(png), &info), RD_JPEG_E_FORMAT);
    CHECK_EQ_INT(rd_jpeg_decode_builtin(png, sizeof(png), 48, 72, &g), RD_JPEG_E_FORMAT);
    CHECK_EQ_INT(rd_jpeg_decode_grey(NULL, 0, 48, 72, &g), RD_JPEG_E_FORMAT);
}

static void count_levels(const rd_cover_img_t *img, int hist[16], double *mean)
{
    memset(hist, 0, 16 * sizeof(int));
    double s = 0;
    for (int y = 0; y < img->h; y++) {
        for (int x = 0; x < img->w; x++) {
            const int v = rd_cover_get(img, x, y);
            hist[v]++;
            s += v;
        }
    }
    *mean = s / (img->w * img->h);
}

static void test_render(void)
{
    size_t len;
    const gen_t g0 = {300, 450, 3, {0}, false, 0, 85, SYN_COVER};
    uint8_t *jpg = make_jpeg(&g0, &len);
    rd_grey_t g;
    CHECK_EQ_INT(rd_jpeg_decode_builtin(jpg, len, 300, 450, &g), RD_JPEG_OK);
    free(jpg);
    const int boxes[][2] = {{48, 72}, {200, 300}, {540, 960}, {47, 71}};
    for (size_t b = 0; b < sizeof(boxes) / sizeof(boxes[0]); b++) {
        rd_cover_img_t img;
        CHECK_EQ_INT(rd_cover_render(&g, boxes[b][0], boxes[b][1], &img), RD_COVER_OK);
        int fw, fh;
        rd_cover_fit(g.w, g.h, boxes[b][0], boxes[b][1], &fw, &fh);
        CHECK(img.w == fw && img.h == fh && img.w <= boxes[b][0] && img.h <= boxes[b][1]);
        /* 2:3 kept */
        CHECK(fabs((double)img.w / img.h - 300.0 / 450.0) < 0.03);
        int hist[16];
        double mean;
        count_levels(&img, hist, &mean);
        int used = 0;
        for (int i = 0; i < 16; i++) {
            used += hist[i] > 0;
        }
        CHECK(used >= 8); /* a photo-like cover uses most of the 16 greys */
        CHECK(hist[0] > 0 && hist[15] > 0);
        /* the tone curve brightens a little; the mean stays close */
        const double src = mean_grey(&g) / 17.0;
        CHECK(mean > src - 0.5 && mean < src + 2.5);
        if (img.w & 1) {
            const uint8_t last = img.px[rd_cover_stride(img.w) - 1];
            CHECK((last >> 4) == 0xF); /* the unused nibble of an odd row is white */
        }
        rd_cover_free(&img);
    }
    rd_grey_free(&g);

    /* flat mid grey dithers to the two nearest levels, with the right average */
    rd_grey_t flat = {64, 96, malloc(64 * 96)};
    memset(flat.px, 128, 64 * 96);
    rd_cover_img_t img;
    CHECK_EQ_INT(rd_cover_render(&flat, 64, 96, &img), RD_COVER_OK);
    int hist[16];
    double mean;
    count_levels(&img, hist, &mean);
    int used = 0;
    for (int i = 0; i < 16; i++) {
        used += hist[i] > 0;
    }
    CHECK(used <= 2);
    /* levels stretched (black point 40, white 215), then ^0.85 */
    const double expect = 255.0 * pow((128.0 - 40) / (215.0 - 40), 0.85) / 17.0;
    CHECK_NEAR(mean, expect, 0.15);
    rd_cover_free(&img);
    /* pure black and pure white stay pure */
    memset(flat.px, 0, 64 * 96);
    CHECK_EQ_INT(rd_cover_render(&flat, 32, 48, &img), RD_COVER_OK);
    count_levels(&img, hist, &mean);
    CHECK(hist[0] == 32 * 48);
    CHECK(rd_cover_edges_dark(&img, true) && rd_cover_edges_dark(&img, false));
    rd_cover_free(&img);
    memset(flat.px, 255, 64 * 96);
    CHECK_EQ_INT(rd_cover_render(&flat, 32, 48, &img), RD_COVER_OK);
    count_levels(&img, hist, &mean);
    CHECK(hist[15] == 32 * 48);
    CHECK(!rd_cover_edges_dark(&img, true));
    rd_cover_free(&img);
    /* a tiny source grows (bilinear) */
    rd_grey_t tiny = {4, 6, malloc(24)};
    for (int i = 0; i < 24; i++) {
        tiny.px[i] = (uint8_t)(i * 10);
    }
    CHECK_EQ_INT(rd_cover_render(&tiny, 200, 300, &img), RD_COVER_OK);
    CHECK(img.w == 200 && img.h == 300);
    rd_cover_free(&img);
    rd_grey_free(&tiny);
    CHECK_EQ_INT(rd_cover_render(&flat, 0, 10, &img), RD_COVER_E_ARG);
    CHECK_EQ_INT(rd_cover_render(NULL, 10, 10, &img), RD_COVER_E_ARG);
    rd_grey_free(&flat);
}

static void test_file_format(void)
{
    rd_cover_img_t img = {5, 3, malloc(3 * 3)};
    /* pixel (x, y) = (x + 5 y) % 16; the sixth nibble of each row is padding */
    memset(img.px, 0xFF, 9);
    for (int y = 0; y < 3; y++) {
        for (int x = 0; x < 5; x++) {
            uint8_t *b = &img.px[y * 3 + x / 2];
            const uint8_t v = (uint8_t)((x + 5 * y) % 16);
            *b = (x & 1) ? (uint8_t)((*b & 0x0F) | v << 4) : (uint8_t)((*b & 0xF0) | v);
        }
    }
    char path[600];
    snprintf(path, sizeof(path), "%s/t.rdc", g_work);
    CHECK_EQ_INT(rd_cover_save(path, &img), RD_COVER_OK);
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == RD_COVER_HEADER + 9);
    FILE *f = fopen(path, "rb");
    uint8_t raw[32] = {0};
    CHECK(f && fread(raw, 1, sizeof(raw), f) == RD_COVER_HEADER + 9);
    if (f) fclose(f);
    CHECK(memcmp(raw, "RDC4", 4) == 0 && raw[4] == 5 && raw[5] == 0 && raw[6] == 3 && raw[7] == 0 && raw[8] == 1 &&
          raw[9] == 4);
    /* epdiy order: left pixel in the low nibble */
    CHECK(raw[12] == 0x10 && raw[13] == 0x32 && raw[14] == 0xF4);
    rd_cover_img_t back;
    CHECK_EQ_INT(rd_cover_load(path, &back), RD_COVER_OK);
    CHECK(back.w == 5 && back.h == 3 && memcmp(back.px, img.px, 9) == 0);
    CHECK_EQ_INT(rd_cover_get(&back, 4, 2), 14);
    rd_cover_free(&back);
    /* overwrite: the rename replaces the old file */
    img.px[0] = 0x00;
    CHECK_EQ_INT(rd_cover_save(path, &img), RD_COVER_OK);
    CHECK_EQ_INT(rd_cover_load(path, &back), RD_COVER_OK);
    CHECK(back.px && back.px[0] == 0x00);
    rd_cover_free(&back);
    /* cut short, wrong magic, missing */
    if (truncate(path, RD_COVER_HEADER + 4) == 0) {
        CHECK_EQ_INT(rd_cover_load(path, &back), RD_COVER_E_BADFILE);
        CHECK(back.px == NULL);
    }
    f = fopen(path, "wb");
    if (f) {
        fwrite("RDC5\5\0\3\0\1\4\0\0xxxxxxxxx", 1, 21, f);
        fclose(f);
    }
    CHECK_EQ_INT(rd_cover_load(path, &back), RD_COVER_E_BADFILE);
    snprintf(path, sizeof(path), "%s/missing.rdc", g_work);
    CHECK_EQ_INT(rd_cover_load(path, &back), RD_COVER_E_IO);
    rd_cover_free(&img);
}

/* rd_cover_half: the book screen's cover at half size for the library's panel and grid */
static void test_half(void)
{
    rd_cover_img_t src = {5, 3, NULL}, out = {0};
    src.px = calloc(3, (size_t)rd_cover_stride(5));
    CHECK(src.px != NULL);
    if (!src.px) {
        return;
    }
    /* row values: x * 3 on every row, so a 2 x 2 mean is (6x + 3) / 2 rounded */
    for (int y = 0; y < 3; y++) {
        for (int x = 0; x < 5; x++) {
            uint8_t *b = &src.px[y * rd_cover_stride(5) + x / 2];
            const uint8_t v = (uint8_t)(x * 3);
            *b = (x & 1) ? (uint8_t)((*b & 0x0F) | (v << 4)) : (uint8_t)((*b & 0xF0) | v);
        }
        src.px[y * rd_cover_stride(5) + 2] |= 0xF0; /* the odd width's padding nibble */
    }
    CHECK_EQ_INT(rd_cover_half(&src, &out), RD_COVER_OK);
    CHECK(out.w == 3 && out.h == 2);
    CHECK_EQ_INT(rd_cover_get(&out, 0, 0), 2);  /* (0 + 3) / 2 = 1.5 -> 2 */
    CHECK_EQ_INT(rd_cover_get(&out, 1, 0), 8);  /* (6 + 9) / 2 = 7.5 -> 8 */
    CHECK_EQ_INT(rd_cover_get(&out, 2, 0), 12); /* the odd column alone */
    CHECK_EQ_INT(rd_cover_get(&out, 2, 1), 12); /* the odd row and column: one pixel */
    CHECK_EQ_INT(out.px[1] >> 4, 0xF);           /* padding stays white */
    rd_cover_free(&out);
    CHECK_EQ_INT(rd_cover_half(NULL, &out), RD_COVER_E_ARG);
    rd_cover_free(&src);
    /* a real detail-sized cover: 200 x 300 -> 100 x 150, every pixel on the 16 levels */
    const gen_t g = {400, 600, 3, {0}, false, 0, 90, SYN_COVER};
    size_t len;
    uint8_t *jpg = make_jpeg(&g, &len);
    rd_grey_t grey;
    CHECK_EQ_INT(rd_jpeg_decode_grey(jpg, len, 200, 300, &grey), 0);
    free(jpg);
    CHECK_EQ_INT(rd_cover_render(&grey, 200, 300, &src), RD_COVER_OK);
    rd_grey_free(&grey);
    CHECK_EQ_INT(rd_cover_half(&src, &out), RD_COVER_OK);
    CHECK(out.w == 100 && out.h == 150);
    rd_cover_free(&src);
    rd_cover_free(&out);
}

static void test_make(void)
{
    size_t len;
    const gen_t g = {540, 810, 3, {0x12, 0x12, 0x12}, false, 0, 85, SYN_COVER}; /* ABS's 540 px */
    uint8_t *jpg = make_jpeg(&g, &len);
    char jp[600], p1[600], p2[600], p3[600];
    snprintf(jp, sizeof(jp), "%s/c.jpg", g_work);
    snprintf(p1, sizeof(p1), "%s/c-d.rdc", g_work);
    snprintf(p2, sizeof(p2), "%s/sleep.rdc", g_work);
    snprintf(p3, sizeof(p3), "%s/c-t.rdc", g_work);
    FILE *f = fopen(jp, "wb");
    CHECK(f && fwrite(jpg, 1, len, f) == len);
    if (f) fclose(f);
    free(jpg);
    const rd_cover_target_t t[3] = {{p1, 200, 300}, {p2, 540, 960}, {p3, 48, 72}};
    CHECK_EQ_INT(rd_cover_make_file(jp, t, 3), RD_COVER_OK);
    const int want[3][2] = {{200, 300}, {540, 810}, {48, 72}};
    for (int i = 0; i < 3; i++) {
        rd_cover_img_t img;
        CHECK_EQ_INT(rd_cover_load(t[i].path, &img), RD_COVER_OK);
        CHECK(img.w == want[i][0] && img.h == want[i][1]);
        rd_cover_free(&img);
    }
    snprintf(jp, sizeof(jp), "%s/none.jpg", g_work);
    CHECK_EQ_INT(rd_cover_make_file(jp, t, 1), RD_COVER_E_IO);
}

/* ---- the Asleep screen ---- */

static uint8_t fb[HOST_FB_W * HOST_FB_H];

static const ui_sleep_book_t *g_book; /* the details sleep_render draws, NULL: title only */

static void sleep_render(const char *tag, const rd_cover_img_t *img, const char *title)
{
    memset(fb, 255, sizeof(fb));
    host_fb_outside = 0;
    host_glyph_missing = 0;
    gfx_begin(fb);
    if (g_book) {
        ui_sleep_draw_book(img, g_book, 87, false);
    } else {
        ui_sleep_draw(img, title, 87, false);
    }
    CHECK_EQ_INT(host_fb_outside, 0);
    CHECK_EQ_INT(host_glyph_missing, 0);
    char path[700];
    snprintf(path, sizeof(path), "%s/sleep-%s.png", g_render, tag);
    CHECK_EQ_INT(t_write_png(path, fb, HOST_FB_W, HOST_FB_H), 0);
}

static int count_px(int x0, int y0, int x1, int y1, uint8_t v)
{
    int n = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            n += fb[y * HOST_FB_W + x] == v;
        }
    }
    return n;
}

static bool cover_from(const gen_t *g, rd_cover_img_t *img)
{
    size_t len;
    uint8_t *jpg = make_jpeg(g, &len);
    rd_grey_t grey;
    int e = rd_jpeg_decode_grey(jpg, len, UI_SLEEP_COVER_W, UI_SLEEP_COVER_H, &grey);
    free(jpg);
    if (e) {
        return false;
    }
    e = rd_cover_render(&grey, UI_SLEEP_COVER_W, UI_SLEEP_COVER_H, img);
    rd_grey_free(&grey);
    return e == RD_COVER_OK;
}

static void test_sleep_screen(void)
{
    /* gfx_image4 puts each nibble where it belongs */
    memset(fb, 255, sizeof(fb));
    gfx_begin(fb);
    const uint8_t tiny[] = {0x10, 0x32, 0x54, 0x76}; /* 3x2 image, rows of 2 bytes */
    gfx_image4(10, 20, 3, 2, tiny);
    CHECK(fb[20 * HOST_FB_W + 10] == 0x00 && fb[20 * HOST_FB_W + 11] == 0x11 && fb[20 * HOST_FB_W + 12] == 0x22);
    CHECK(fb[21 * HOST_FB_W + 10] == 0x44 && fb[21 * HOST_FB_W + 11] == 0x55 && fb[21 * HOST_FB_W + 12] == 0x66);
    CHECK(fb[20 * HOST_FB_W + 13] == 0xFF); /* padding nibble not drawn */

    rd_cover_img_t img;
    /* a 2:3 cover (ABS: 540 x 810): white bars above and below, the hint in the lower one */
    const gen_t portrait = {600, 900, 3, {0}, false, 0, 90, SYN_COVER};
    CHECK(cover_from(&portrait, &img));
    CHECK(img.w == 540 && img.h == 810);
    sleep_render("cover-plain", &img, NULL);
    const int top = (960 - 810) / 2;
    CHECK_EQ_INT(count_px(0, 0, 540, top, 0xFF), 540 * top); /* no title: the bar above is empty */
    CHECK(count_px(0, 960 - top, 540, 960, 0x00) > 50);      /* the hint below */
    const int hint_only = count_px(0, 960 - top, 540, 960, 0x00);
    /* the book's details: the title above, "% read · chapter" over the hint below */
    const ui_sleep_book_t book = {"A Test Title", "Chapter 3: The Long Way Round", "47% read", 47};
    g_book = &book;
    sleep_render("cover", &img, NULL);
    CHECK(count_px(0, 0, 540, top, 0x00) > 50);
    CHECK(count_px(0, 960 - top, 540, 960, 0x00) > hint_only + 200);
    g_book = NULL;
    /* the cover is copied exactly: framebuffer grey = nibble * 17 */
    bool same = true;
    for (int y = 0; y < img.h && same; y += 7) {
        for (int x = 0; x < img.w && same; x += 5) {
            same = fb[(top + y) * HOST_FB_W + x] == rd_cover_get(&img, x, y) * 17;
        }
    }
    CHECK(same);
    rd_cover_free(&img);

    /* a dark cover: black bars, the hint in white */
    const gen_t dark = {600, 900, 3, {0}, false, 0, 90, SYN_DARK};
    CHECK(cover_from(&dark, &img));
    sleep_render("dark", &img, NULL);
    CHECK_EQ_INT(count_px(0, 0, 540, top, 0x00), 540 * top);
    CHECK(count_px(0, 960 - top, 540, 960, 0xFF) > 50);
    g_book = &book; /* white on black, title and details too */
    sleep_render("dark-book", &img, NULL);
    CHECK(count_px(0, 0, 540, top, 0xFF) > 50);
    CHECK(count_px(0, 960 - top, 540, 960, 0xFF) > hint_only + 200);
    g_book = NULL;
    rd_cover_free(&img);

    /* a square (audiobook-style) cover: 540 x 540, centred */
    const gen_t square = {500, 500, 3, {0}, false, 0, 90, SYN_COVER};
    CHECK(cover_from(&square, &img));
    CHECK(img.w == 540 && img.h == 540);
    /* room for a long title on two lines, and the progress bar */
    const ui_sleep_book_t lng = {"The Extraordinarily Long and Winding Title of a Book Nobody Finishes",
                                 "Part Two", "Finished", 100};
    g_book = &lng;
    sleep_render("square", &img, NULL);
    g_book = NULL;
    const int bar_y0 = 210 + 540;
    bool bar = false; /* a row of the bar: black across most of the width */
    for (int y = bar_y0; y < 960 && !bar; y++) {
        bar = count_px(0, y, 540, y + 1, 0x00) > 300;
    }
    CHECK(bar);
    rd_cover_free(&img);

    /* taller than the screen: full height, bars at the sides, no text over the cover */
    const gen_t tall = {300, 1000, 3, {0}, false, 0, 90, SYN_COVER};
    CHECK(cover_from(&tall, &img));
    CHECK(img.h == 960 && img.w == 288);
    sleep_render("tall", &img, NULL);
    rd_cover_free(&img);

    /* no cover: the text screen */
    host_glyphs_drawn = 0;
    sleep_render("text", NULL, "A Test Title That Is Long Enough to Wrap Onto a Second Line");
    CHECK(host_glyphs_drawn > 20);
    const int plain = host_glyphs_drawn;
    const ui_sleep_book_t tb = {"A Test Title That Is Long Enough to Wrap Onto a Second Line", "Chapter 3",
                                "47% read", 47};
    g_book = &tb;
    host_glyphs_drawn = 0;
    sleep_render("text-book", NULL, NULL);
    g_book = NULL;
    CHECK(host_glyphs_drawn > plain + 10);

    /* the progress line */
    char line[160];
    ui_sleep_book_t d = {"T", "Chapter 3", "47% read", 47};
    ui_sleep_detail_line(&d, line, sizeof(line));
    CHECK(strcmp(line, "47% read  \xc2\xb7  Chapter 3") == 0);
    d.chapter[0] = '\0';
    ui_sleep_detail_line(&d, line, sizeof(line));
    CHECK(strcmp(line, "47% read") == 0);
    snprintf(d.chapter, sizeof(d.chapter), "Prologue");
    d.progress[0] = '\0';
    ui_sleep_detail_line(&d, line, sizeof(line));
    CHECK(strcmp(line, "Prologue") == 0);
    ui_sleep_detail_line(NULL, line, sizeof(line));
    CHECK(line[0] == '\0');
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        g_work = argv[1];
    }
    mkdir(g_work, 0755);
    const char *env = getenv("RD_RENDER_DIR");
    snprintf(g_render, sizeof(g_render), "%s", env ? env : g_work);
    mkdir(g_render, 0755);
    RUN(test_fit_and_scale);
    RUN(test_decoders_agree);
    RUN(test_bad_input);
    RUN(test_render);
    RUN(test_file_format);
    RUN(test_make);
    RUN(test_half);
    RUN(test_sleep_screen);
    printf("renders in %s\n", g_render);
    CHECK_DONE();
}
