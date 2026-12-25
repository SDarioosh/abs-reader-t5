/* Glyphs unpacked once (main/fonts/rd_font_cache.c). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "epdiy.h"
#include "rd_font_cache.h"
#include "rd_layout.h"
#include "ui_fonts.h"

#define FB_BYTES (HOST_FB_W * HOST_FB_H)

/* Latin, Latin-1, Latin Extended-A, Greek, Cyrillic, punctuation, a character no font has
 * (U+2603, drawn as the fallback glyph), and a line break. */
static const char *SAMPLE =
    "The quick brown fox jumps over the lazy dog, 0123456789! \"Quotes\" & (marks)?\n"
    "Caf\xc3\xa9 na\xc3\xafve \xc3\x85ngstr\xc3\xb6m \xc5\x81\xc3\xb3" "d\xc5\xba \xc5\x92uvre "
    "\xce\xb1\xce\xb2\xce\xb3 \xce\xa9 \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "
    "\xe2\x80\x94 \xe2\x80\x9c" "yes\xe2\x80\x9d \xe2\x80\xa6 \xe2\x98\x83" " end";

static const EpdFont *all_fonts(int i)
{
    static const EpdFont *ui[] = {&FiraSans_12, &FiraSans_20, &FiraSansSB_12, &FiraSansSB_20,
                                  &FiraSansSB_32, &FiraSansX_12, &FiraSansX_20};
    const int nui = (int)(sizeof(ui) / sizeof(ui[0]));
    if (i < nui) {
        return ui[i];
    }
    i -= nui;
    if (i >= 2 * RD_FONT_SIZES * 4) {
        return NULL;
    }
    const rd_font_set_t *fs = rd_reader_fonts((uint8_t)(i / (RD_FONT_SIZES * 4)), (uint8_t)(i / 4 % RD_FONT_SIZES));
    const EpdFont *st[4] = {fs->regular, fs->bold, fs->italic, fs->bold_italic};
    return st[i % 4];
}

static EpdFontProperties props(void)
{
    EpdFontProperties p = epd_font_properties_default();
    p.fallback_glyph = '?';
    return p;
}

/* Draws s at a few places with f, directly and through the cache: same pixels, same cursor. */
static void same_pixels(const EpdFont *f, const char *s, uint8_t *a, uint8_t *b)
{
    memset(a, 0xFF, FB_BYTES);
    memset(b, 0xFF, FB_BYTES);
    const EpdFontProperties p = props();
    for (int k = 0; k < 3; k++) {
        int ax = 4 + k * 3, ay = 40 + k * 200, bx = ax, by = ay;
        CHECK_EQ_INT(epd_write_string(f, s, &ax, &ay, a, &p), rd_font_write(f, s, &bx, &by, b, &p));
        CHECK_EQ_INT(ax, bx);
        CHECK_EQ_INT(ay, by);
    }
    CHECK(memcmp(a, b, FB_BYTES) == 0);
}

static void every_font_draws_the_same(uint8_t *a, uint8_t *b)
{
    rd_font_cache_reset();
    int n = 0;
    for (int i = 0; all_fonts(i); i++, n++) {
        same_pixels(all_fonts(i), SAMPLE, a, b);
        same_pixels(all_fonts(i), SAMPLE, a, b); /* again, from unpacked glyphs only */
    }
    CHECK_EQ_INT(n, 7 + 40);
    rd_font_cache_stats_t st;
    rd_font_cache_stats(&st);
    CHECK_EQ_INT(st.fallbacks, 0);
    CHECK(st.unpacks > 0);
}

static void second_draw_unpacks_nothing(uint8_t *a)
{
    rd_font_cache_reset();
    const EpdFont *f = rd_reader_fonts(RD_FONT_SERIF, 2)->regular;
    const EpdFontProperties p = props();
    int x = 0, y = 40;
    rd_font_write(f, SAMPLE, &x, &y, a, &p);
    rd_font_cache_stats_t st1, st2;
    rd_font_cache_stats(&st1);
    CHECK_EQ_INT(st1.fonts, 1);
    for (int k = 0; k < 10; k++) {
        x = 0;
        y = 40;
        rd_font_write(f, SAMPLE, &x, &y, a, &p);
    }
    rd_font_cache_stats(&st2);
    CHECK_EQ_INT(st2.unpacks, st1.unpacks);
    CHECK_EQ_INT((long long)st2.bytes, (long long)st1.bytes);
    /* only the glyphs used: far less than the whole font */
    CHECK(st1.bytes < 40000);
}

/* A budget of about two fonts' worth: older fonts give their glyphs back, and drawing stays
 * right; with no room at all it draws from the original font. */
static void budget_evicts_then_falls_back(uint8_t *a, uint8_t *b)
{
    rd_font_cache_reset();
    rd_font_cache_set_budget(80 * 1024);
    for (int i = 7; all_fonts(i); i++) {
        same_pixels(all_fonts(i), SAMPLE, a, b);
        rd_font_cache_stats_t st;
        rd_font_cache_stats(&st);
        CHECK(st.bytes <= 80 * 1024);
    }
    rd_font_cache_stats_t st;
    rd_font_cache_stats(&st);
    CHECK(st.evictions > 0);
    CHECK_EQ_INT(st.fallbacks, 0);

    rd_font_cache_reset();
    rd_font_cache_set_budget(64);
    same_pixels(&FiraSansSB_20, SAMPLE, a, b);
    rd_font_cache_stats(&st);
    CHECK(st.fallbacks > 0);
    CHECK(st.bytes <= 64);
    rd_font_cache_set_budget(0);
    rd_font_cache_reset();
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* About a page of book text (some 1,500 characters), drawn 20 times each way. */
static void page_timing(uint8_t *a)
{
    const EpdFont *f = rd_reader_fonts(RD_FONT_SERIF, 2)->regular;
    const EpdFontProperties p = props();
    const char *line = "It was a bright cold day in April, and the clocks were striking.";
    const int lines = 24, reps = 20;
    rd_font_cache_reset();
    double t0 = now_ms();
    for (int r = 0; r < reps; r++) {
        for (int l = 0; l < lines; l++) {
            int x = 10, y = 40 + l * 37;
            epd_write_string(f, line, &x, &y, a, &p);
        }
    }
    double t1 = now_ms();
    for (int r = 0; r < reps; r++) {
        for (int l = 0; l < lines; l++) {
            int x = 10, y = 40 + l * 37;
            rd_font_write(f, line, &x, &y, a, &p);
        }
    }
    double t2 = now_ms();
    rd_font_cache_stats_t st;
    rd_font_cache_stats(&st);
    printf("page of %d chars: compressed %.2f ms, unpacked once %.2f ms (host, with sanitizers); "
           "%ld glyphs, %zu bytes held\n",
           (int)strlen(line) * lines, (t1 - t0) / reps, (t2 - t1) / reps, st.glyphs, st.bytes);
}

int main(void)
{
    uint8_t *a = malloc(FB_BYTES), *b = malloc(FB_BYTES);
    every_font_draws_the_same(a, b);
    second_draw_unpacks_nothing(a);
    budget_evicts_then_falls_back(a, b);
    page_timing(a);
    rd_font_cache_reset();
    free(a);
    free(b);
    CHECK_DONE();
}
