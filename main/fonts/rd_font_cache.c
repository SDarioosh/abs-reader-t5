/* Glyphs unpacked once (rd_font_cache.h). Each cached font is a copy of the EpdFont with
 * compressed = false: its glyph table lives in PSRAM, its bitmap points at an arena that holds
 * the glyphs unpacked so far, packed one after another, and each unpacked glyph's data_offset
 * points into that arena. A glyph not unpacked yet has width and height 0 in the copy, so it
 * could never draw garbage; before every draw, the glyphs the string needs are unpacked.
 *
 * The UI task draws everything today; a mutex keeps it correct if another task ever draws. */
#include "rd_font_cache.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "miniz_tinfl.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define MAX_FONTS 16
/* The reader's four styles at the largest size plus the UI fonts come to well under this
 * (about 0.4 MB with all of ASCII drawn, docs/DESIGN.md "Drawing text"); PSRAM is 8 MB. */
#define DEFAULT_BUDGET (1536u * 1024u)
#define ARENA_FIRST (16u * 1024u)

typedef struct {
    const EpdFont *src;
    EpdFont font;      /* the copy epdiy draws with */
    EpdGlyph *glyphs;  /* count entries */
    uint32_t count;
    uint8_t *done;     /* one bit per glyph: unpacked */
    uint8_t *arena;
    size_t used, cap;
    long glyphs_done;
    uint32_t last_use;
} entry_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static entry_t s_fonts[MAX_FONTS];
static tinfl_decompressor *s_inflate;
static size_t s_budget = DEFAULT_BUDGET;
static uint32_t s_clock;
static long s_unpacks, s_fallbacks, s_evictions;

/* PSRAM first: these blocks are large and long-lived, and internal RAM is for DMA and stacks. */
static void *mem_realloc(void *p, size_t n)
{
#ifdef ESP_PLATFORM
    void *q = heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (q) {
        return q;
    }
#endif
    return realloc(p, n);
}

static size_t entry_bytes(const entry_t *e)
{
    return e->src ? e->cap + e->count * sizeof(EpdGlyph) + (e->count + 7) / 8 : 0;
}

static size_t total_bytes(void)
{
    size_t n = 0;
    for (int i = 0; i < MAX_FONTS; i++) {
        n += entry_bytes(&s_fonts[i]);
    }
    return n;
}

static void entry_free(entry_t *e)
{
    free(e->glyphs);
    free(e->done);
    free(e->arena);
    memset(e, 0, sizeof(*e));
}

/* The glyph table's length: the highest index the intervals reach. */
static uint32_t glyph_count(const EpdFont *f)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->interval_count; i++) {
        const EpdUnicodeInterval *iv = &f->intervals[i];
        const uint32_t end = iv->offset + (iv->last - iv->first) + 1;
        if (end > n) {
            n = end;
        }
    }
    return n;
}

/* Frees the least recently drawn font other than keep; false when there is none. */
static bool evict_one(const entry_t *keep)
{
    entry_t *lru = NULL;
    for (int i = 0; i < MAX_FONTS; i++) {
        entry_t *e = &s_fonts[i];
        if (e->src && e != keep && (!lru || e->last_use < lru->last_use)) {
            lru = e;
        }
    }
    if (!lru) {
        return false;
    }
    entry_free(lru);
    s_evictions++;
    return true;
}

/* Room for `more` bytes within the budget, freeing other fonts if needed. */
static bool make_room(const entry_t *keep, size_t more)
{
    while (total_bytes() + more > s_budget) {
        if (!evict_one(keep)) {
            return false;
        }
    }
    return true;
}

static entry_t *entry_get(const EpdFont *f)
{
    entry_t *free_slot = NULL;
    for (int i = 0; i < MAX_FONTS; i++) {
        if (s_fonts[i].src == f) {
            return &s_fonts[i];
        }
        if (!s_fonts[i].src && !free_slot) {
            free_slot = &s_fonts[i];
        }
    }
    const uint32_t count = glyph_count(f);
    const size_t table = count * sizeof(EpdGlyph), bits = (count + 7) / 8;
    if (!count || !make_room(NULL, table + bits)) {
        return NULL;
    }
    if (!free_slot) {
        evict_one(NULL);
        for (int i = 0; i < MAX_FONTS && !free_slot; i++) {
            free_slot = s_fonts[i].src ? NULL : &s_fonts[i];
        }
    }
    entry_t *e = free_slot;
    e->glyphs = mem_realloc(NULL, table);
    e->done = mem_realloc(NULL, bits);
    if (!e->glyphs || !e->done) {
        free(e->glyphs);
        free(e->done);
        e->glyphs = NULL;
        e->done = NULL;
        return NULL;
    }
    memcpy(e->glyphs, f->glyph, table);
    for (uint32_t i = 0; i < count; i++) {
        e->glyphs[i].width = 0;
        e->glyphs[i].height = 0;
        e->glyphs[i].data_offset = 0;
    }
    memset(e->done, 0, bits);
    e->src = f;
    e->count = count;
    e->font = *f;
    e->font.glyph = e->glyphs;
    e->font.bitmap = NULL;
    e->font.compressed = false;
    return e;
}

/* Unpacks glyph i of e's font; false if memory ran out or the data is bad. */
static bool unpack(entry_t *e, uint32_t i)
{
    if (e->done[i / 8] & (1u << (i % 8))) {
        return true;
    }
    const EpdGlyph *g = &e->src->glyph[i];
    const size_t size = (size_t)(g->width / 2 + g->width % 2) * g->height;
    if (size) {
        if (e->used + size > e->cap) {
            size_t cap = e->cap ? e->cap : ARENA_FIRST;
            while (cap < e->used + size) {
                cap *= 2;
            }
            if (!make_room(e, cap - e->cap)) {
                return false;
            }
            uint8_t *a = mem_realloc(e->arena, cap);
            if (!a) {
                return false;
            }
            e->arena = a;
            e->cap = cap;
            e->font.bitmap = a;
        }
        if (!s_inflate) {
            s_inflate = mem_realloc(NULL, sizeof(*s_inflate));
            if (!s_inflate) {
                return false;
            }
        }
        uint8_t *out = e->arena + e->used;
        if (e->src->compressed) {
            tinfl_init(s_inflate);
            size_t in_n = g->compressed_size, out_n = size;
            const tinfl_status st =
                tinfl_decompress(s_inflate, e->src->bitmap + g->data_offset, &in_n, out, out, &out_n,
                                 TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            if (st != TINFL_STATUS_DONE || out_n != size) {
                return false;
            }
        } else {
            memcpy(out, e->src->bitmap + g->data_offset, size);
        }
        e->glyphs[i].data_offset = (uint32_t)e->used;
        e->used += size;
        s_unpacks++;
    }
    e->glyphs[i].width = g->width;
    e->glyphs[i].height = g->height;
    e->done[i / 8] |= (uint8_t)(1u << (i % 8));
    e->glyphs_done++;
    return true;
}

static bool unpack_cp(entry_t *e, uint32_t cp)
{
    const EpdGlyph *g = epd_get_glyph(e->src, cp);
    return !g || unpack(e, (uint32_t)(g - e->src->glyph));
}

/* UTF-8 as epdiy reads it (well-formed text; the callers only pass that). */
static uint32_t next_cp(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t cp = p[0];
    int n = 1;
    if (p[0] >= 0xF0) {
        cp = p[0] & 0x07;
        n = 4;
    } else if (p[0] >= 0xE0) {
        cp = p[0] & 0x0F;
        n = 3;
    } else if (p[0] >= 0xC0) {
        cp = p[0] & 0x1F;
        n = 2;
    }
    for (int i = 1; i < n; i++) {
        if (!p[i]) {
            *s += i;
            return 0;
        }
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *s += n;
    return cp;
}

/* The copy of f with every glyph s needs unpacked, or NULL. */
static const EpdFont *prepare(const EpdFont *f, const char *s, const EpdFontProperties *props)
{
    entry_t *e = entry_get(f);
    if (!e) {
        return NULL;
    }
    e->last_use = ++s_clock;
    if (!unpack_cp(e, props->fallback_glyph)) {
        return NULL;
    }
    while (*s) {
        const uint32_t cp = next_cp(&s);
        if (cp && cp != '\n' && !unpack_cp(e, cp)) {
            return NULL;
        }
    }
    return &e->font;
}

enum EpdDrawError rd_font_write(const EpdFont *f, const char *s, int *cursor_x, int *cursor_y, uint8_t *fb,
                                const EpdFontProperties *props)
{
    if (!f || !s || !props) {
        return epd_write_string(f, s, cursor_x, cursor_y, fb, props);
    }
    pthread_mutex_lock(&s_lock);
    const EpdFont *use = prepare(f, s, props);
    if (!use) {
        s_fallbacks++;
        use = f;
    }
    const enum EpdDrawError err = epd_write_string(use, s, cursor_x, cursor_y, fb, props);
    pthread_mutex_unlock(&s_lock);
    return err;
}

void rd_font_cache_stats(rd_font_cache_stats_t *st)
{
    pthread_mutex_lock(&s_lock);
    memset(st, 0, sizeof(*st));
    for (int i = 0; i < MAX_FONTS; i++) {
        if (s_fonts[i].src) {
            st->fonts++;
            st->glyphs += s_fonts[i].glyphs_done;
        }
    }
    st->bytes = total_bytes();
    st->unpacks = s_unpacks;
    st->fallbacks = s_fallbacks;
    st->evictions = s_evictions;
    pthread_mutex_unlock(&s_lock);
}

void rd_font_cache_reset(void)
{
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < MAX_FONTS; i++) {
        entry_free(&s_fonts[i]);
    }
    free(s_inflate);
    s_inflate = NULL;
    s_unpacks = s_fallbacks = s_evictions = 0;
    pthread_mutex_unlock(&s_lock);
}

void rd_font_cache_set_budget(size_t bytes)
{
    pthread_mutex_lock(&s_lock);
    s_budget = bytes ? bytes : DEFAULT_BUDGET;
    pthread_mutex_unlock(&s_lock);
}
