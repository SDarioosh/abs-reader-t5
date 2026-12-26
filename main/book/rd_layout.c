/* Layout: chapter blocks -> lines -> pages, and drawing one page.
 *
 * Lines are broken greedily: break opportunities are spaces, soft hyphens (drawn as "-"),
 * zero-width spaces and the place after a dash; a word wider than the line is cut where it
 * overflows. When the best break would leave a line badly stretched (justified) or very short
 * (ragged), or a word would have to be cut, the overflowing English word is hyphenated
 * (rd_hyph.c) at the last point that fits, with at most two hyphenated lines in a row.
 * Pagination and drawing run the same line breaker from the same start positions (page
 * starts are (block, offset) of a line start), so a page always draws exactly the text the
 * page table gave it. The one thing a line takes from the lines before it in its block is how
 * many of them ended with a hyphen; a page that starts inside a block finds that out by
 * breaking the block's earlier lines again (a paragraph's worth of measuring).
 *
 * Page breaks keep a heading with at least two lines of what follows, and don't leave the
 * first line of a paragraph alone at the bottom of a page (orphan) or its last line alone at
 * the top (widow): the page gives up a line or two instead. A blank paragraph at the top of a
 * page takes no room.
 *
 * Glyph advances come from a per-font table (Latin and general punctuation), so measuring
 * costs a table lookup per character; nothing is allocated per glyph or per line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rd_book_internal.h"
#include "rd_font_cache.h"
#include "rd_hyph.h"
#include "rd_layout.h"
#include "rd_layout_internal.h"

/* 4: hyphens and ligatures the fonts lack measured as their lookalike letters (3: pictures;
 * 2: hyphenation, widow/orphan and heading rules, blank paragraphs at a page top) */
#define LAYOUT_VERSION 4
#define PG_MAGIC "RDPG"

/* ---- glyph advances ------------------------------------------------------------------------- */

#define ADV_LATIN 0x180  /* U+0000..U+017F */
#define ADV_PUNCT 0x70   /* U+2000..U+206F */

typedef struct {
    const EpdFont *f;
    int16_t adv[ADV_LATIN + ADV_PUNCT];
    int16_t space, hyphen, fallback;
} fmet_t;

#define MAX_FONTS 48
static fmet_t *fonts_cache[MAX_FONTS];

static bool space_like(uint32_t cp)
{
    return cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x205F;
}

/* Characters books use that the fonts have no glyph for, and the letters that look the same:
 * the hyphen U+2010 (Fira Sans lacks it), the non-breaking hyphen U+2011 (both fonts lack it;
 * InDesign writes one for every non-breaking hyphen) and the Latin ligatures of books made
 * from PDFs. Measured and drawn as those letters, not as the "?" fallback. NULL: none. */
static const char *lookalike(uint32_t cp)
{
    switch (cp) {
    case 0x2010:
    case 0x2011:
        return "-";
    case 0xFB00:
        return "ff";
    case 0xFB01:
        return "fi";
    case 0xFB02:
        return "fl";
    case 0xFB03:
        return "ffi";
    case 0xFB04:
        return "ffl";
    case 0xFB05:
    case 0xFB06:
        return "st";
    default:
        return NULL;
    }
}

static int glyph_adv(const EpdFont *f, uint32_t cp, int space, int fallback)
{
    if (cp == 0xAD || cp == 0x200B) {
        return 0;
    }
    const EpdGlyph *g = epd_get_glyph(f, cp);
    if (g) {
        return g->advance_x;
    }
    const char *alike = lookalike(cp);
    if (alike) {
        int w = 0;
        for (; *alike; alike++) {
            g = epd_get_glyph(f, (uint8_t)*alike);
            w += g ? g->advance_x : fallback;
        }
        return w;
    }
    return space_like(cp) ? space : fallback;
}

/* The bytes to draw for code point cp (n bytes at src) in font f: itself when the font has
 * it, else its lookalike letters, else the "?" fallback, which glyph_adv measured. Returns
 * the length written to out (at most 4). */
static size_t shown_bytes(const EpdFont *f, uint32_t cp, const char *src, uint32_t n, char *out)
{
    if (epd_get_glyph(f, cp)) {
        memcpy(out, src, n);
        return n;
    }
    const char *alike = lookalike(cp);
    if (!alike) {
        alike = "?";
    }
    const size_t len = strlen(alike);
    memcpy(out, alike, len);
    return len;
}

/* Metrics of a font, made once (fonts are static data, so the table never goes stale). */
static const fmet_t *fmet(const EpdFont *f)
{
    for (int i = 0; i < MAX_FONTS && fonts_cache[i]; i++) {
        if (fonts_cache[i]->f == f) {
            return fonts_cache[i];
        }
    }
    static fmet_t emergency; /* out of memory: measure anyway, one font at a time */
    fmet_t *m = rd_mem_alloc(sizeof(fmet_t));
    bool keep = m != NULL;
    if (!m) {
        m = &emergency;
    }
    m->f = f;
    const EpdGlyph *g = epd_get_glyph(f, ' ');
    m->space = g ? g->advance_x : (int16_t)(f->advance_y / 4);
    g = epd_get_glyph(f, '?');
    m->fallback = g ? g->advance_x : m->space;
    g = epd_get_glyph(f, '-');
    m->hyphen = g ? g->advance_x : m->space;
    for (uint32_t cp = 0; cp < ADV_LATIN; cp++) {
        m->adv[cp] = (int16_t)glyph_adv(f, cp, m->space, m->fallback);
    }
    for (uint32_t i = 0; i < ADV_PUNCT; i++) {
        m->adv[ADV_LATIN + i] = (int16_t)glyph_adv(f, 0x2000 + i, m->space, m->fallback);
    }
    if (!keep) {
        return m;
    }
    int i = 0;
    while (i < MAX_FONTS && fonts_cache[i]) {
        i++;
    }
    if (i == MAX_FONTS) {
        /* more fonts than the table holds (can't happen with the compiled-in set): reuse */
        free(fonts_cache[MAX_FONTS - 1]);
        i = MAX_FONTS - 1;
    }
    fonts_cache[i] = m;
    return m;
}

static inline int adv(const fmet_t *m, uint32_t cp)
{
    if (cp < ADV_LATIN) {
        return m->adv[cp];
    }
    if (cp >= 0x2000 && cp < 0x2000 + ADV_PUNCT) {
        return m->adv[ADV_LATIN + (cp - 0x2000)];
    }
    return glyph_adv(m->f, cp, m->space, m->fallback);
}

static inline uint32_t utf8_at(const char *s, uint32_t i, uint32_t len, uint32_t *n)
{
    const uint8_t *p = (const uint8_t *)s + i;
    if (p[0] < 0x80) {
        *n = 1;
        return p[0];
    }
    if ((p[0] & 0xE0) == 0xC0 && i + 1 < len) {
        *n = 2;
        return ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    }
    if ((p[0] & 0xF0) == 0xE0 && i + 2 < len) {
        *n = 3;
        return ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    }
    if ((p[0] & 0xF8) == 0xF0 && i + 3 < len) {
        *n = 4;
        return ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) |
               (p[3] & 0x3F);
    }
    *n = 1;
    return 0xFFFD;
}

/* ---- settings and geometry ------------------------------------------------------------------ */

void rd_layout_settings_default(rd_layout_settings_t *s)
{
    s->family = RD_FONT_SERIF;
    s->size = 2;
    s->line_spacing = 130;
    s->margin = 1;
    s->justify = true;
    s->para_spacing = false;
    s->hyphenate = true;
}

static uint32_t fnv(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < len; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

uint32_t rd_layout_settings_hash(const rd_layout_settings_t *s)
{
    const uint8_t v[7] = {s->family,          s->size,
                          s->line_spacing,    s->margin,
                          s->justify ? 1 : 0, s->para_spacing ? 1 : 0,
                          s->hyphenate ? 1 : 0};
    return fnv(2166136261u, v, sizeof(v));
}

static const int margins[3] = {16, 32, 56};

typedef struct {
    rd_layout_settings_t s;
    const rd_page_geom_t *g;
    const rd_font_set_t *body, *h1, *h2, *small;
    int left, width;     /* text column */
    int top, height;     /* text area */
    int lh;              /* body line height */
    int em;              /* body "M" advance: indents */
    bool hyph;           /* hyphenate: the setting is on and the book is English (or says nothing) */
} lctx_t;

/* lang: the book's dc:language ("" or NULL: not given). */
static void ctx_init(lctx_t *c, const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *lang)
{
    memset(c, 0, sizeof(*c));
    c->s = *s;
    if (c->s.family > RD_FONT_SANS) {
        c->s.family = RD_FONT_SERIF;
    }
    if (c->s.size >= RD_FONT_SIZES) {
        c->s.size = RD_FONT_SIZES - 1;
    }
    if (c->s.line_spacing < 80 || c->s.line_spacing > 250) {
        c->s.line_spacing = 130;
    }
    if (c->s.margin > 2) {
        c->s.margin = 2;
    }
    c->g = g;
    int sz = c->s.size;
    c->body = rd_reader_fonts(c->s.family, (uint8_t)sz);
    c->h1 = rd_reader_fonts(c->s.family, (uint8_t)(sz + 2 < RD_FONT_SIZES ? sz + 2 : RD_FONT_SIZES - 1));
    c->h2 = rd_reader_fonts(c->s.family, (uint8_t)(sz + 1 < RD_FONT_SIZES ? sz + 1 : RD_FONT_SIZES - 1));
    c->small = rd_reader_fonts(c->s.family, (uint8_t)(sz >= 2 ? sz - 2 : 0));
    int m = margins[c->s.margin];
    c->left = m;
    c->width = g->width - 2 * m;
    c->top = m;
    c->height = g->height - g->footer_height - m - (g->footer_height > 0 ? 0 : m);
    if (c->width < 100) {
        c->width = 100;
    }
    c->lh = c->body->regular->advance_y * c->s.line_spacing / 100;
    const fmet_t *fm = fmet(c->body->regular);
    c->em = adv(fm, 'M');
    c->hyph = c->s.hyphenate && rd_hyph_language_ok(lang);
}

/* ---- block style ------------------------------------------------------------------------------ */

typedef struct {
    const rd_font_set_t *fs, *sup;
    bool bold;           /* headings */
    int lh, base;        /* line height and baseline from the line top */
    int x0, width;       /* column of this block */
    int first_indent;    /* extra x for the first line */
    int hang;            /* extra x for the other lines (list items) */
    int before, after;   /* vertical space */
    bool justify, center, pre;
    bool unit;           /* one "line" for the whole block: a picture */
    int img_w, img_h;    /* a picture's drawn size (lh is its height) */
    bool hyph;           /* dictionary hyphenation allowed in this block */
    int em;              /* "M" of the block's font: the ragged-right threshold */
    const fmet_t *fm[16];
} bstyle_t;

static bool is_heading(uint8_t k)
{
    return k >= RD_BLK_H1 && k <= RD_BLK_H6;
}

static const EpdFont *font_of(const bstyle_t *bs, uint8_t style)
{
    const rd_font_set_t *fs = (style & (RD_STYLE_SUP | RD_STYLE_SUB)) ? bs->sup : bs->fs;
    bool b = bs->bold || (style & RD_STYLE_BOLD);
    bool i = style & RD_STYLE_ITALIC;
    return b ? (i ? fs->bold_italic : fs->bold) : (i ? fs->italic : fs->regular);
}

static const fmet_t *met(bstyle_t *bs, uint8_t style)
{
    style &= 15;
    if (!bs->fm[style]) {
        bs->fm[style] = fmet(font_of(bs, style));
    }
    return bs->fm[style];
}

/* Width of a list item's marker ("•", "12." and the no-break space the converter puts after
 * it): later lines hang under the text after it. */
static int marker_width(bstyle_t *bs, const rd_block_t *b)
{
    const fmet_t *m = met(bs, 0);
    int w = 0;
    for (uint32_t i = 0, n; i < b->text_len && i < 16; i += n) {
        uint32_t cp = utf8_at(b->text, i, b->text_len, &n);
        w += adv(m, cp);
        if (cp == 0xA0) {
            return w;
        }
    }
    return 0;
}

/* A picture is one line as tall as itself: fitted into its column and the text area (never
 * enlarged), so it fits on an empty page; one that doesn't fit below the text before it starts
 * the next page. A spacer pixel takes no room. */
static void picture_style(const lctx_t *c, const rd_block_t *b, bstyle_t *bs)
{
    bs->unit = true;
    bs->center = true;
    bs->justify = false;
    bs->hyph = false;
    if (b->image == RD_IMG_HIDDEN) {
        bs->lh = 1;
        bs->before = bs->after = 0;
        return;
    }
    rd_image_fit(b->img_w, b->img_h, bs->width, c->height, &bs->img_w, &bs->img_h);
    bs->lh = bs->img_h;
}

static void block_style(const lctx_t *c, const rd_block_t *b, bstyle_t *bs)
{
    memset(bs, 0, sizeof(*bs));
    uint8_t k = b->kind;
    bs->fs = c->body;
    bs->sup = c->small;
    if (k == RD_BLK_H1) {
        bs->fs = c->h1;
    } else if (k == RD_BLK_H2) {
        bs->fs = c->h2;
    }
    bs->bold = is_heading(k);
    const EpdFont *f = bs->fs->regular;
    bs->lh = f->advance_y * c->s.line_spacing / 100;
    if (bs->lh < 1) {
        bs->lh = 1;
    }
    bs->base = (bs->lh - (f->ascender - f->descender)) / 2 + f->ascender;
    bs->x0 = c->left;
    bs->width = c->width;
    bs->center = (b->flags & RD_BLKF_CENTER) || k == RD_BLK_IMAGE;
    bs->pre = k == RD_BLK_PRE;
    const bool prose = k == RD_BLK_PARA || k == RD_BLK_QUOTE || k == RD_BLK_LIST_ITEM;
    bs->justify = c->s.justify && !bs->center && prose;
    /* headings, centred lines and preformatted text keep their words whole */
    bs->hyph = c->hyph && !bs->center && prose;
    bs->em = c->em;
    int unit = c->em * 3 / 2;
    int indent = 0, right = 0;
    if (k == RD_BLK_QUOTE) {
        indent = b->depth * unit;
        right = unit / 2;
    } else if (b->depth) {
        indent = b->depth * unit;
    }
    /* never squeeze the column below a third of the page */
    if (indent + right > c->width * 2 / 3) {
        indent = c->width * 2 / 3;
        right = 0;
    }
    bs->x0 += indent;
    bs->width -= indent + right;
    bool body_text = k == RD_BLK_PARA || k == RD_BLK_QUOTE;
    int pgap = c->s.para_spacing ? c->lh * 2 / 3 : 0;
    if (body_text) {
        if (!c->s.para_spacing && !bs->center && !(b->flags & RD_BLKF_NO_INDENT)) {
            bs->first_indent = c->em * 3 / 2;
        }
        bs->before = bs->after = pgap;
        if (k == RD_BLK_QUOTE) {
            bs->before = bs->after = pgap > c->lh / 3 ? pgap : c->lh / 3;
        }
    } else if (k == RD_BLK_LIST_ITEM) {
        bs->hang = marker_width(bs, b);
        bs->before = bs->after = pgap / 2;
    } else if (is_heading(k)) {
        bs->before = c->lh;
        bs->after = c->lh / 2;
    } else {
        /* PRE, HR, IMAGE */
        bs->before = bs->after = c->lh / 3;
    }
    if (k == RD_BLK_IMAGE && b->image != RD_IMG_NONE) {
        picture_style(c, b, bs);
    }
}

/* ---- line breaking ---------------------------------------------------------------------------- */

typedef struct {
    uint32_t start, end, next; /* text [start, end) is drawn; the next line starts at next */
    int width;                 /* natural width, hyphen included */
    int nspaces;               /* stretchable spaces inside the line */
    bool hyphen;               /* draw "-" at the end (soft hyphen break) */
    bool last;                 /* last line of the paragraph or before a forced break */
} line_t;

static inline uint8_t style_at(const rd_block_t *b, uint16_t *ri, uint32_t i)
{
    while (*ri + 1u < b->nruns && b->runs[*ri + 1].start <= i) {
        (*ri)++;
    }
    return b->runs[*ri].style;
}

static bool dash_break_after(uint32_t cp)
{
    return cp == '-' || cp == 0x2010 || cp == 0x2013 || cp == 0x2014;
}

static bool wordish(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0xC0 && cp < 0x250);
}

static inline bool ascii_alpha(uint32_t cp)
{
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
}

/* A letter the English patterns don't know (accents, Greek, Cyrillic): a word with one is not
 * hyphenated. */
static bool other_letter(uint32_t cp)
{
    return (cp >= 0xC0 && cp < 0x250 && cp != 0xD7 && cp != 0xF7) || (cp >= 0x370 && cp < 0x530);
}

/* The whitespace-delimited token around [ws, we) can be hyphenated: no digits, no URL or
 * address characters, no soft hyphens (the book's own breaks win), no letters outside ASCII
 * next to the word, and the word isn't all capitals. */
static bool token_ok(const rd_block_t *b, uint32_t ws, uint32_t we)
{
    const char *t = b->text;
    uint32_t a = ws, z = we;
    while (a > 0 && ws - a < 64 && t[a - 1] != ' ' && t[a - 1] != '\n') {
        a--;
    }
    while (z < b->text_len && z - we < 64 && t[z] != ' ' && t[z] != '\n') {
        z++;
    }
    for (uint32_t i = a, n; i < z; i += n) {
        uint32_t cp = utf8_at(t, i, b->text_len, &n);
        if ((cp >= '0' && cp <= '9') || cp == '/' || cp == '@' || cp == '\\' || cp == '_' || cp == '=' ||
            cp == '<' || cp == '>' || cp == '#' || cp == 0xAD || other_letter(cp)) {
            return false;
        }
        if (cp == '.' && i + 1 < z && ascii_alpha((uint8_t)t[i + 1])) {
            return false; /* "www.example.org", "e.g": not a word to break */
        }
    }
    bool lower = false;
    for (uint32_t i = ws; i < we; i++) {
        lower |= t[i] >= 'a' && t[i] <= 'z';
    }
    return lower;
}

/* The word being measured when the line overflowed: its letters on this line start at ws
 * (ws_x and ws_nsp are the line's width and space count there). Fills ln with the line
 * broken at the last hyphenation point that fits, or returns false. */
static bool hyphen_break(bstyle_t *bs, const rd_block_t *b, uint32_t start, int avail, uint32_t ws, int ws_x,
                         int ws_nsp, line_t *ln)
{
    const char *t = b->text;
    uint32_t w0 = ws, we = ws;
    while (w0 > 0 && ascii_alpha((uint8_t)t[w0 - 1])) {
        w0--; /* the word may have begun on the line before (this line starts after a hyphen) */
    }
    while (we < b->text_len && ascii_alpha((uint8_t)t[we])) {
        we++;
    }
    if (we - w0 < 5 || we - w0 > RD_HYPH_MAX_WORD || !token_ok(b, w0, we)) {
        return false;
    }
    bool pts[RD_HYPH_MAX_WORD];
    if (rd_hyph_points(t + w0, (int)(we - w0), pts) == 0) {
        return false;
    }
    uint16_t ri = 0;
    int x = ws_x;
    bool found = false;
    for (uint32_t p = ws; p < we; p++) {
        uint8_t st = style_at(b, &ri, p);
        const fmet_t *m = met(bs, st);
        if (p > start && pts[p - w0] && x + m->hyphen <= avail) {
            found = true;
            ln->start = start;
            ln->end = ln->next = p;
            ln->width = x + m->hyphen;
            ln->nspaces = ws_nsp;
            ln->hyphen = true;
            ln->last = false;
        }
        x += adv(m, (uint8_t)t[p]);
        if (x > avail) {
            break;
        }
    }
    return found;
}

/* Whether the best ordinary break leaves a line bad enough to try hyphenation: justified,
 * its spaces would stretch past one and a half times their width; ragged, it would end more
 * than three em short. */
static bool stretches_badly(bstyle_t *bs, const line_t *brk, int avail)
{
    const int slack = avail - brk->width;
    if (bs->justify) {
        return brk->nspaces == 0 || slack * 2 > brk->nspaces * met(bs, 0)->space;
    }
    return slack > 3 * bs->em;
}

/* Only punctuation after `we` up to the end of the block or a forced break: the paragraph's last
 * word, which isn't split to leave a few letters alone on the last line. */
static bool last_word(const rd_block_t *b, uint32_t we)
{
    for (uint32_t i = we; i < b->text_len; i++) {
        if (b->text[i] == ' ' || b->text[i] == '\n') {
            return b->text[i] == '\n';
        }
    }
    return true;
}

/* One line of block b starting at `start` (a line start, see line_t.next). hrun: how many
 * lines right before it ended with a hyphen (two in a row stop dictionary hyphenation, unless
 * a word would otherwise be cut). */
static void break_line(bstyle_t *bs, const rd_block_t *b, uint32_t start, int hrun, line_t *ln)
{
    const uint32_t len = b->text_len;
    const char *t = b->text;
    int avail = bs->width - (start == 0 ? bs->first_indent : bs->hang);
    if (avail < 1) {
        avail = 1;
    }
    memset(ln, 0, sizeof(*ln));
    ln->start = start;
    uint16_t ri = 0;
    int x = 0, nsp = 0;
    bool have_break = false;
    line_t brk = {0};
    uint32_t prev_cp = 0;
    /* where the latest run of ASCII letters began on this line: the word to hyphenate */
    uint32_t ws = start;
    int ws_x = 0, ws_nsp = 0;
    uint32_t i = start, n;
    while (i < len) {
        uint32_t cp = utf8_at(t, i, len, &n);
        uint8_t st = style_at(b, &ri, i);
        if (cp == '\n') {
            ln->end = i;
            ln->next = i + 1;
            ln->width = x;
            ln->nspaces = nsp;
            ln->last = true;
            return;
        }
        if (cp == ' ') {
            if (i > start) {
                have_break = true;
                brk.end = i;
                brk.next = i + 1;
                brk.width = x;
                brk.nspaces = nsp;
                brk.hyphen = false;
            }
            x += met(bs, st)->space;
            if (!bs->pre) {
                nsp++;
            }
            prev_cp = cp;
            i += n;
            continue;
        }
        if (cp == 0xAD || cp == 0x200B) {
            int hw = cp == 0xAD ? met(bs, st)->hyphen : 0;
            if (i > start && x + hw <= avail) {
                have_break = true;
                brk.end = i;
                brk.next = i + n;
                brk.width = x + hw;
                brk.nspaces = nsp;
                brk.hyphen = cp == 0xAD;
            }
            i += n;
            continue;
        }
        if (ascii_alpha(cp) && !ascii_alpha(prev_cp)) {
            ws = i;
            ws_x = x;
            ws_nsp = nsp;
        }
        int w = adv(met(bs, st), cp);
        if (x + w > avail && i > start) {
            /* the word that doesn't fit: the one being measured, or the one just before */
            bool in_word = ascii_alpha(cp) || ascii_alpha(prev_cp);
            bool try_h = bs->hyph && in_word &&
                         (!have_break || (hrun < 2 && stretches_badly(bs, &brk, avail) && !last_word(b, i)));
            if (try_h && hyphen_break(bs, b, start, avail, ws, ws_x, ws_nsp, ln)) {
                return;
            }
            if (have_break) {
                *ln = brk;
                ln->start = start;
            } else {
                /* a word longer than the line: cut it here */
                ln->end = i;
                ln->next = i;
                ln->width = x;
                ln->nspaces = nsp;
            }
            /* the next line starts at a word, not at the spaces after the break */
            while (ln->next < len && t[ln->next] == ' ') {
                ln->next++;
            }
            if (ln->next >= len) {
                ln->last = true;
            }
            return;
        }
        x += w;
        i += n;
        if (dash_break_after(cp) && i < len) {
            uint32_t n2;
            uint32_t nx = utf8_at(t, i, len, &n2);
            bool ok = cp == '-' ? wordish(prev_cp) && wordish(nx) : nx != ' ' && nx != '\n' && nx != 0xA0;
            if (ok) {
                have_break = true;
                brk.end = i;
                brk.next = i;
                brk.width = x;
                brk.nspaces = nsp;
                brk.hyphen = false;
            }
        }
        prev_cp = cp;
    }
    ln->end = len;
    ln->next = len;
    ln->width = x;
    ln->nspaces = nsp;
    ln->last = true;
}

/* How many lines right before `off` (a line start of block b) ended with a hyphen: what
 * break_line needs to go on from there. */
static int hyphen_run_at(bstyle_t *bs, const rd_block_t *b, uint32_t off)
{
    if (!bs->hyph || off == 0 || off > b->text_len) {
        return 0;
    }
    /* the line before can only have ended with a hyphen if off is inside a word or right after
     * a soft hyphen: most page starts need no measuring at all */
    const uint8_t *t = (const uint8_t *)b->text;
    const bool soft = off >= 2 && t[off - 2] == 0xC2 && t[off - 1] == 0xAD;
    if (!soft && !(ascii_alpha(t[off - 1]) && off < b->text_len && ascii_alpha(t[off]))) {
        return 0;
    }
    int run = 0;
    for (uint32_t o = 0; o < off;) {
        line_t ln;
        break_line(bs, b, o, run, &ln);
        run = ln.hyphen ? run + 1 : 0;
        if (ln.next <= o) {
            break;
        }
        o = ln.next;
    }
    return run;
}

/* ---- pagination ------------------------------------------------------------------------------- */

typedef struct {
    rd_pos_t *v;
    int n, cap;
    bool oom;
} starts_t;

static void push_start(starts_t *s, int spine, int block, uint32_t off)
{
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 32;
        rd_pos_t *v = rd_mem_realloc(s->v, (size_t)nc * sizeof(rd_pos_t));
        if (!v) {
            s->oom = true;
            return;
        }
        s->v = v;
        s->cap = nc;
    }
    s->v[s->n++] = (rd_pos_t){spine, block, off};
}

/* A paragraph with nothing to show (spaces, no-break spaces, line breaks): books use them as
 * spacers. At the top of a page it takes no room. */
static bool blank_block(const rd_block_t *b)
{
    if (b->kind != RD_BLK_PARA && b->kind != RD_BLK_QUOTE) {
        return false;
    }
    for (uint32_t i = 0, n; i < b->text_len; i += n) {
        uint32_t cp = utf8_at(b->text, i, b->text_len, &n);
        if (cp != ' ' && cp != '\n' && cp != 0xAD && cp != 0x200B && !space_like(cp)) {
            return false;
        }
    }
    return true;
}

/* The line of block b starting at off (a horizontal rule is one empty line). */
static void line_of(bstyle_t *bs, const rd_block_t *b, uint32_t off, int hrun, line_t *ln)
{
    if (b->kind == RD_BLK_HR || bs->unit) {
        /* a rule and a picture are one line covering the whole block */
        *ln = (line_t){0, b->text_len, b->text_len, 0, 0, false, true};
    } else {
        break_line(bs, b, off, hrun, ln);
    }
}

static bool after_last(const starts_t *s, int block, uint32_t off)
{
    const rd_pos_t *l = &s->v[s->n - 1];
    return block > l->block || (block == l->block && off > l->offset);
}

/* The line `ln` of block i (at off) doesn't fit: where the next page should start so that no
 * paragraph leaves its first line alone at the bottom (orphan) or its last line alone at the
 * top (widow), and a heading keeps at least two lines of what follows it. k lines of the block
 * are on this page (started_here: its first line among them), the last of them at prev_line;
 * head: the first of the headings just before it on this page, or -1. The caller checks that
 * the answer is after this page's start (else the page breaks at the line, as usual). */
static rd_pos_t keep_together(const rd_block_t *b, int i, uint32_t off, const line_t *ln, int k, bool started_here,
                              uint32_t prev_line, int head)
{
    const rd_pos_t here = {0, i, off};
    if (is_heading(b->kind)) {
        /* a heading isn't split over two pages: all of it goes (with the headings before it) */
        return (k == 0 || started_here) && head >= 0 ? (rd_pos_t){0, head, 0} : here;
    }
    const bool last = ln->next >= b->text_len;
    bool whole = false; /* the whole block goes to the next page */
    if (k == 0) {
        whole = true; /* nothing of it here: only the heading rule applies */
    } else if (k == 1 && started_here) {
        whole = true; /* orphan */
    } else if (last && k >= 2) {
        if (k >= 3 || !started_here) {
            return (rd_pos_t){0, i, prev_line}; /* widow: one more line goes over with it */
        }
        whole = true; /* two lines here, one there: all three go */
    }
    if (!whole) {
        return here;
    }
    if (head >= 0 && (started_here || k == 0)) {
        return (rd_pos_t){0, head, 0}; /* the heading goes with it */
    }
    return k == 0 ? here : (rd_pos_t){0, i, 0};
}

static int paginate(const lctx_t *c, const rd_block_t *blocks, int nblocks, int spine, starts_t *out)
{
    const int H = c->height;
    push_start(out, spine, 0, 0);
    int y = 0, prev_after = 0;
    bool top = true;
    /* the heading blocks placed last on this page (keep-with-next) */
    int head_first = -1;
    bool head_at_top = false;
    int i = 0;
    uint32_t off = 0; /* where block i goes on: 0, or a line start when a page begins inside it */
    while (i < nblocks && !out->oom) {
        const rd_block_t *b = &blocks[i];
        bstyle_t bs;
        block_style(c, b, &bs);
        const bool blank = blank_block(b);
        int hrun = hyphen_run_at(&bs, b, off);
        int k = 0;                /* lines of this block on this page */
        bool started_here = false; /* its first line is on this page */
        uint32_t prev_line = off; /* start of the line placed last */
        bool first = off == 0;
        bool restart = false;
        for (;;) {
            line_t ln;
            line_of(&bs, b, off, hrun, &ln);
            int gap = (first && !top) ? (prev_after > bs.before ? prev_after : bs.before) : 0;
            int lh = top && blank ? 0 : bs.lh;
            if (!top && y + gap + lh > H) {
                rd_pos_t at = keep_together(b, i, off, &ln, k, started_here, prev_line,
                                            head_at_top ? -1 : head_first);
                if ((at.block != i || at.offset != off) && after_last(out, at.block, at.offset)) {
                    /* the page gives up those lines: lay them out again on the next one */
                    push_start(out, spine, at.block, at.offset);
                    i = at.block;
                    off = at.offset;
                    y = 0;
                    top = true;
                    prev_after = 0;
                    head_first = -1;
                    restart = true;
                    break;
                }
                push_start(out, spine, i, off);
                y = 0;
                top = true;
                gap = 0;
                lh = blank ? 0 : bs.lh;
                head_first = -1;
                k = 0;
                started_here = false;
            }
            if (first && is_heading(b->kind) && head_first < 0) {
                head_first = i;
                head_at_top = top;
            }
            started_here |= first;
            y += gap + lh;
            top = top && lh == 0;
            first = false;
            k++;
            hrun = ln.hyphen ? hrun + 1 : 0;
            prev_line = off;
            off = ln.next;
            if (off >= b->text_len) {
                break;
            }
        }
        if (restart) {
            continue;
        }
        if (!is_heading(b->kind) && !blank) {
            head_first = -1; /* (a blank paragraph after a heading doesn't count as what follows) */
        }
        prev_after = bs.after;
        i++;
        off = 0;
    }
    return out->oom ? -1 : 0;
}

/* ---- page table cache ------------------------------------------------------------------------- */

/* Settings, page geometry and the fonts' metrics: a new font build or screen size gets new
 * page tables instead of stale ones. */
static uint32_t layout_key(const lctx_t *c, const rd_page_geom_t *g)
{
    uint32_t h = rd_layout_settings_hash(&c->s);
    int32_t v[8] = {LAYOUT_VERSION, g->width, g->height, g->footer_height, c->body->regular->advance_y,
                    c->body->bold->advance_y, 0, 0};
    const fmet_t *m = fmet(c->body->regular);
    {
        v[6] = adv(m, 'a') | (adv(m, 'W') << 8) | (adv(m, 'm') << 16);
        v[7] = adv(m, 0xE9) | (adv(m, 0x2014) << 8) | (m->space << 16);
    }
    return fnv(h, v, sizeof(v));
}

static void pg_path(char *out, size_t len, const char *dir, uint32_t key, int spine)
{
    snprintf(out, len, "%s/pages-%08lx-%04d.pg", dir, (unsigned long)key, spine);
}

static bool pg_load(const char *path, uint32_t key, int spine, int nblocks, rd_chapter_pages_t *out)
{
    size_t len = 0;
    char *buf = rd_read_file(path, &len);
    if (!buf) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)buf;
    bool ok = len >= 24 && memcmp(p, PG_MAGIC, 4) == 0 && rd_le32(p + 4) == LAYOUT_VERSION &&
              rd_le32(p + 8) == key && rd_le32(p + 12) == (uint32_t)spine && rd_le32(p + 16) == (uint32_t)nblocks;
    uint32_t n = ok ? rd_le32(p + 20) : 0;
    ok = ok && n >= 1 && len == 24 + (size_t)n * 8;
    if (ok) {
        out->starts = rd_mem_alloc(n * sizeof(rd_pos_t));
        ok = out->starts != NULL;
    }
    if (ok) {
        for (uint32_t i = 0; i < n; i++) {
            out->starts[i].spine = spine;
            out->starts[i].block = (int)rd_le32(p + 24 + 8 * i);
            out->starts[i].offset = rd_le32(p + 28 + 8 * i);
            if (out->starts[i].block < 0 || (out->starts[i].block >= nblocks && nblocks > 0)) {
                ok = false;
            }
        }
        out->npages = (int)n;
        if (!ok) {
            free(out->starts);
            out->starts = NULL;
            out->npages = 0;
        }
    }
    free(buf);
    return ok;
}

/* A loaded table that can't be this chapter's (a damaged file on the card): page starts not
 * in order, or past their block's text, would send the drawing outside the text. Block sizes
 * come from book.idx, so this works without the chapter file; a non-linear chapter's last
 * block has no size there and is checked when a page is drawn. */
static bool pg_sane(rd_book_t *b, int spine, const rd_chapter_pages_t *p)
{
    int n = 0;
    const uint32_t *starts = rd_book_block_starts(b, spine, &n);
    const uint32_t size = rd_book_spine_size(b, spine); /* 0: not linear (or no text) */
    if (p->starts[0].block != 0 || p->starts[0].offset != 0) {
        return false;
    }
    for (int i = 0; i < p->npages; i++) {
        const rd_pos_t *q = &p->starts[i];
        if (i > 0 && (q->block < p->starts[i - 1].block ||
                      (q->block == p->starts[i - 1].block && q->offset <= p->starts[i - 1].offset))) {
            return false;
        }
        if (n <= 0 || !starts) {
            if (q->block != 0 || q->offset != 0) {
                return false;
            }
            continue;
        }
        const bool last = q->block + 1 >= n;
        if (last && !size) {
            continue;
        }
        const uint32_t end = last ? size : starts[q->block + 1];
        const uint32_t len = end > starts[q->block] ? end - starts[q->block] : 0;
        if (q->offset >= (len ? len : 1)) {
            return false;
        }
    }
    return true;
}

static void pg_save(const char *path, uint32_t key, int spine, int nblocks, const rd_chapter_pages_t *p)
{
    rd_buf_t b = {0};
    rd_buf_put(&b, PG_MAGIC, 4);
    rd_buf_u32(&b, LAYOUT_VERSION);
    rd_buf_u32(&b, key);
    rd_buf_u32(&b, (uint32_t)spine);
    rd_buf_u32(&b, (uint32_t)nblocks);
    rd_buf_u32(&b, (uint32_t)p->npages);
    for (int i = 0; i < p->npages; i++) {
        rd_buf_u32(&b, (uint32_t)p->starts[i].block);
        rd_buf_u32(&b, p->starts[i].offset);
    }
    if (!b.oom) {
        /* a failed write only costs a re-layout next time */
        (void)rd_write_file_atomic(path, b.data, b.len);
    }
    rd_buf_free(&b);
}

int rd_layout_chapter(rd_book_t *b, const char *cache_dir, int spine, const rd_layout_settings_t *s,
                      const rd_page_geom_t *g, rd_chapter_pages_t *out)
{
    out->starts = NULL;
    out->npages = 0;
    if (spine < 0 || spine >= rd_book_spine_count(b)) {
        return -1;
    }
    lctx_t c;
    ctx_init(&c, s, g, rd_book_language(b));
    int nblocks = 0;
    rd_book_block_starts(b, spine, &nblocks);
    uint32_t key = layout_key(&c, g);
    char path[320];
    const char *dir = cache_dir ? cache_dir : rd_book_cache_dir(b);
    pg_path(path, sizeof(path), dir, key, spine);
    if (pg_load(path, key, spine, nblocks, out)) {
        if (pg_sane(b, spine, out)) {
            return 0;
        }
        rd_layout_pages_free(out); /* laid out again, and saved over it */
    }
    const rd_chapter_t *ch = rd_book_chapter(b, spine);
    if (!ch) {
        return -1;
    }
    starts_t st = {0};
    if (paginate(&c, ch->blocks, ch->nblocks, spine, &st) != 0) {
        free(st.v);
        return -1;
    }
    out->starts = st.v;
    out->npages = st.n;
    pg_save(path, key, spine, ch->nblocks, out);
    return 0;
}

void rd_layout_pages_free(rd_chapter_pages_t *p)
{
    free(p->starts);
    p->starts = NULL;
    p->npages = 0;
}

static int pos_cmp(const rd_pos_t *a, const rd_pos_t *b)
{
    if (a->block != b->block) {
        return a->block < b->block ? -1 : 1;
    }
    if (a->offset != b->offset) {
        return a->offset < b->offset ? -1 : 1;
    }
    return 0;
}

int rd_layout_page_of(const rd_chapter_pages_t *p, const rd_pos_t *pos)
{
    if (!p->npages) {
        return 0;
    }
    int lo = 0, hi = p->npages - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (pos_cmp(&p->starts[mid], pos) <= 0) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo;
}

/* ---- drawing ---------------------------------------------------------------------------------- */

typedef struct {
    uint8_t *fb;
    EpdFontProperties props;
    rd_word_hit_t *hit; /* rd_layout_word_at: the word at (hx, hy), found = hit->len > 0 */
    int hx, hy;
    bool found;
} draw_t;

static void draw_text(draw_t *d, const EpdFont *f, const char *s, int x, int y)
{
    if (!*s) {
        return;
    }
    int cx = x, cy = y;
    rd_font_write(f, s, &cx, &cy, d->fb, &d->props);
}

/* Draws one line; fragments of one style between spaces go to epdiy in one call, and the
 * x positions come from the same advance table the line breaker used. */
static void draw_line(draw_t *d, bstyle_t *bs, const rd_block_t *b, const line_t *ln, int x, int base, int extra)
{
    char frag[256];
    size_t fl = 0;
    int fx = x;
    uint8_t fst = 0;
    int sp_i = 0;
    uint16_t ri = 0;
    const int sup_up = bs->fs->regular->ascender * 2 / 5, sub_down = bs->fs->regular->ascender / 5;
#define FLUSH()                                                                                              \
    do {                                                                                                     \
        if (fl) {                                                                                            \
            frag[fl] = 0;                                                                                    \
            int yy = base - ((fst & RD_STYLE_SUP) ? sup_up : 0) + ((fst & RD_STYLE_SUB) ? sub_down : 0);     \
            draw_text(d, font_of(bs, fst), frag, fx, yy);                                                    \
            fl = 0;                                                                                          \
        }                                                                                                    \
    } while (0)
    uint32_t n;
    uint8_t last_style = 0;
    for (uint32_t i = ln->start; i < ln->end; i += n) {
        uint32_t cp = utf8_at(b->text, i, b->text_len, &n);
        uint8_t st = style_at(b, &ri, i);
        last_style = st;
        const fmet_t *m = met(bs, st);
        if (cp == ' ' || space_like(cp) || cp == 0xAD || cp == 0x200B) {
            FLUSH();
            int w = adv(m, cp);
            if (cp == ' ' && !bs->pre && ln->nspaces > 0) {
                /* justified: spread the slack over the spaces, the first ones get the rest */
                w += extra / ln->nspaces + (sp_i < extra % ln->nspaces ? 1 : 0);
                sp_i++;
            }
            x += w;
            fx = x;
            continue;
        }
        if (fl && (st != fst || fl + 4 + 1 >= sizeof(frag))) {
            FLUSH();
        }
        if (!fl) {
            fx = x;
            fst = st;
        }
        /* not in the font: its lookalike letters or the fallback glyph, as the advance table
         * measured them */
        fl += shown_bytes(font_of(bs, st), cp, b->text + i, n, frag + fl);
        x += adv(m, cp);
    }
    FLUSH();
    if (ln->hyphen) {
        fst = last_style;
        frag[0] = '-';
        fl = 1;
        fx = x;
        FLUSH();
    }
#undef FLUSH
}

static void draw_footer(draw_t *d, const lctx_t *c, const char *footer)
{
    if (!footer || !*footer || c->g->footer_height <= 0) {
        return;
    }
    const EpdFont *f = rd_reader_fonts(c->s.family, 0)->regular;
    const fmet_t *m = fmet(f);
    int top = c->g->height - c->g->footer_height;
    int base = top + (c->g->footer_height - (f->ascender - f->descender)) / 2 + f->ascender;
    int left = c->left, right = c->g->width - margins[c->s.margin];
    const char *tab = strchr(footer, '\t');
    size_t llen = tab ? (size_t)(tab - footer) : strlen(footer);
    int rw = 0;
    if (tab) {
        const char *r = tab + 1;
        uint32_t rl = (uint32_t)strlen(r), n;
        for (uint32_t i = 0; i < rl; i += n) {
            rw += adv(m, utf8_at(r, i, rl, &n));
        }
        draw_text(d, f, r, right - rw, base);
    }
    /* left part, cut with an ellipsis to leave a gap before the right part */
    int room = right - left - (tab ? rw + c->em : 0);
    char buf[256];
    size_t o = 0;
    int w = 0, ell = adv(m, 0x2026);
    uint32_t n;
    bool cut = false;
    for (uint32_t i = 0; i < llen; i += n) {
        uint32_t cp = utf8_at(footer, i, (uint32_t)llen, &n);
        int cw = adv(m, cp);
        if (w + cw > room || o + 4 + 4 >= sizeof(buf)) {
            cut = true;
            break;
        }
        o += shown_bytes(f, cp, footer + i, n, buf + o);
        w += cw;
    }
    if (cut) {
        /* drop characters until the ellipsis fits */
        while (o > 0 && w + ell > room) {
            size_t k = o - 1;
            while (k > 0 && ((uint8_t)buf[k] & 0xC0) == 0x80) {
                k--;
            }
            uint32_t n2;
            w -= adv(m, utf8_at(buf, (uint32_t)k, (uint32_t)o, &n2));
            o = k;
        }
        while (o > 0 && buf[o - 1] == ' ') {
            o--;
        }
        memcpy(buf + o, "\xE2\x80\xA6", 3);
        o += 3;
    }
    buf[o] = 0;
    draw_text(d, f, buf, left, base);
}

/* A picture at line top ly; a chapter that is only a picture has it centred on the page. */
static void draw_picture(rd_book_t *b, const lctx_t *c, const bstyle_t *bs, const rd_block_t *blk, bool alone,
                         int ly, uint8_t *fb)
{
    if (blk->image < 0) {
        return; /* a spacer */
    }
    const int x = bs->x0 + (bs->width - bs->img_w) / 2;
    const int y = alone ? c->top + (c->height - bs->img_h) / 2 : ly;
    const struct rd_cover_img *img = rd_book_image(b, blk->image);
    if (!img) {
        /* the picture's file is gone from the card: a light frame in its place */
        epd_draw_rect((EpdRect){x, y, bs->img_w, bs->img_h}, 0xC0, fb);
        return;
    }
    rd_image_draw(img, x, y, bs->img_w, bs->img_h, fb);
}

/* ---- the word under a finger ------------------------------------------------------------------ */

/* A letter or digit of a word (Latin, Greek, Cyrillic; ligatures). */
static bool word_letter(uint32_t cp)
{
    return wordish(cp) ? cp != 0xD7 && cp != 0xF7 : (cp >= 0x370 && cp < 0x530) || (cp >= 0xFB00 && cp <= 0xFB06);
}

/* Inside a word when letters are on both sides: apostrophes, soft hyphens, joiners. */
static bool word_inner(uint32_t cp)
{
    return cp == '\'' || cp == 0x2019 || cp == 0x02BC || cp == 0xAD || cp == 0x200C || cp == 0x200D;
}

static bool compound_joiner(uint32_t cp)
{
    return cp == '-' || cp == 0x2010 || cp == 0x2011;
}

/* The code point that ends just before byte i, and where it starts. */
static uint32_t utf8_before(const char *s, uint32_t i, uint32_t len, uint32_t *at)
{
    uint32_t k = i - 1;
    while (k > 0 && ((uint8_t)s[k] & 0xC0) == 0x80 && i - k < 4) {
        k--;
    }
    uint32_t n;
    *at = k;
    return utf8_at(s, k, len, &n);
}

/* From a letter at [i, i+n), the run of letters (and inner marks between letters) around it.
 * joiners: also across compound joiners (well-known). */
static void word_span(const rd_block_t *b, uint32_t i, bool joiners, uint32_t *ws, uint32_t *we)
{
    const char *t = b->text;
    const uint32_t len = b->text_len;
    uint32_t s0 = i, e0 = i, n;
    utf8_at(t, i, len, &n);
    e0 = i + n;
    for (;;) { /* back */
        if (!s0) {
            break;
        }
        uint32_t at, at2;
        uint32_t cp = utf8_before(t, s0, len, &at);
        if (word_letter(cp)) {
            s0 = at;
            continue;
        }
        if ((word_inner(cp) || (joiners && compound_joiner(cp))) && at > 0 &&
            word_letter(utf8_before(t, at, len, &at2))) {
            s0 = at2;
            continue;
        }
        break;
    }
    for (;;) { /* forward */
        if (e0 >= len) {
            break;
        }
        uint32_t cp = utf8_at(t, e0, len, &n), n2;
        if (word_letter(cp)) {
            e0 += n;
            continue;
        }
        if ((word_inner(cp) || (joiners && compound_joiner(cp))) && e0 + n < len &&
            word_letter(utf8_at(t, e0 + n, len, &n2))) {
            e0 += n + n2;
            continue;
        }
        break;
    }
    *ws = s0;
    *we = e0;
}

static void copy_text(const rd_block_t *b, uint32_t s0, uint32_t e0, char *out, size_t cap)
{
    size_t n = e0 - s0;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((uint8_t)b->text[s0 + n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out, b->text + s0, n);
    out[n] = 0;
}

#define HIT_SLOP 12 /* px beside a word that still count as the word: fingers are wide */

/* The x of each character of a line as draw_line places it; the word under d->hx, or the
 * nearest one within HIT_SLOP. */
static void hit_line(draw_t *d, bstyle_t *bs, const rd_block_t *b, int block, const line_t *ln, int x, int ly,
                     int extra)
{
    int sp_i = 0, best = HIT_SLOP + 1;
    uint32_t best_i = 0, n;
    uint16_t ri = 0;
    const int x0 = x;
    for (uint32_t i = ln->start; i < ln->end; i += n) {
        uint32_t cp = utf8_at(b->text, i, b->text_len, &n);
        uint8_t st = style_at(b, &ri, i);
        const fmet_t *m = met(bs, st);
        int w;
        if (cp == ' ' || space_like(cp) || cp == 0xAD || cp == 0x200B) {
            w = adv(m, cp);
            if (cp == ' ' && !bs->pre && ln->nspaces > 0) {
                w += extra / ln->nspaces + (sp_i < extra % ln->nspaces ? 1 : 0);
                sp_i++;
            }
        } else {
            w = adv(m, cp); /* a missing glyph's lookalike or fallback, as drawn */
        }
        if (word_letter(cp)) {
            const int dist = d->hx < x ? x - d->hx : d->hx >= x + w ? d->hx - (x + w) + 1 : 0;
            if (dist < best) {
                best = dist;
                best_i = i;
            }
        }
        x += w;
    }
    if (best > HIT_SLOP) {
        return;
    }
    rd_word_hit_t *h = d->hit;
    memset(h, 0, sizeof(*h));
    h->block = block;
    word_span(b, best_i, false, &h->start, &h->end);
    word_span(b, best_i, true, &h->cstart, &h->cend);
    copy_text(b, h->start, h->end, h->word, sizeof h->word);
    copy_text(b, h->cstart, h->cend, h->compound, sizeof h->compound);
    /* the box of the word's part on this line (a hyphen drawn at the line's end included) */
    x = x0;
    sp_i = 0;
    ri = 0;
    int bx0 = -1, bx1 = -1;
    for (uint32_t i = ln->start; i < ln->end; i += n) {
        uint32_t cp = utf8_at(b->text, i, b->text_len, &n);
        uint8_t st = style_at(b, &ri, i);
        const fmet_t *m = met(bs, st);
        int w;
        if (cp == ' ' || space_like(cp) || cp == 0xAD || cp == 0x200B) {
            w = adv(m, cp);
            if (cp == ' ' && !bs->pre && ln->nspaces > 0) {
                w += extra / ln->nspaces + (sp_i < extra % ln->nspaces ? 1 : 0);
                sp_i++;
            }
        } else {
            w = adv(m, cp);
        }
        if (i >= h->start && i < h->end) {
            if (bx0 < 0) {
                bx0 = x;
            }
            bx1 = x + w;
        }
        x += w;
    }
    if (ln->hyphen && h->end > ln->end && bx1 >= 0) {
        bx1 = x + met(bs, 0)->hyphen;
    }
    h->x = bx0;
    h->w = bx1 - bx0;
    h->y = ly;
    h->h = bs->lh;
    d->found = true;
}

/* Walks the lines from `from` up to `to` (NULL: to the end), reporting them to cb and drawing
 * them when d->fb is set. clip: stop quietly where the text area is full (a preview); else a
 * line that doesn't fit is an error (-2), since a matching page table never asks for it. */
static int walk_blocks(rd_book_t *bk, const lctx_t *c, const rd_block_t *blocks, int nblocks, const rd_pos_t *from,
                       const rd_pos_t *to, draw_t *d, bool clip, rd_line_cb cb, void *arg)
{
    int y = 0, prev_after = 0;
    bool top = true;
    if (from->block < 0 || (from->block < nblocks && from->offset > blocks[from->block].text_len)) {
        return -1; /* a page start this chapter can't have (a damaged page table) */
    }
    for (int i = from->block; i < nblocks; i++) {
        const rd_block_t *blk = &blocks[i];
        if (to && i > to->block) {
            break;
        }
        bstyle_t bs;
        block_style(c, blk, &bs);
        const bool blank = blank_block(blk);
        uint32_t off = i == from->block ? from->offset : 0;
        int hrun = hyphen_run_at(&bs, blk, off);
        bool first = true;
        for (;;) {
            if (to && i == to->block && off >= to->offset) {
                return 0; /* the next page starts here */
            }
            line_t ln;
            line_of(&bs, blk, off, hrun, &ln);
            int gap = (first && !top) ? (prev_after > bs.before ? prev_after : bs.before) : 0;
            int lh = top && blank ? 0 : bs.lh;
            if (!top && y + gap + lh > c->height) {
                return clip ? 0 : -2;
            }
            y += gap;
            int ly = c->top + y;
            if (cb) {
                cb(i, ln.start, ln.end, ln.next, ly, arg);
            }
            if (d->found && !d->fb && !cb) {
                return 0; /* the word is found: no need to walk the rest */
            }
            const bool hit_here = d->hit && !d->found && d->hy >= ly && d->hy < ly + lh;
            if ((!d->fb && !hit_here) || lh == 0) {
                /* lines only, or a blank paragraph that takes no room */
            } else if (blk->kind == RD_BLK_HR) {
                if (d->fb) {
                    int w = bs.width / 3;
                    epd_draw_hline(bs.x0 + (bs.width - w) / 2, ly + bs.lh / 2, w, 0x40, d->fb);
                }
            } else if (bs.unit) {
                if (bk && d->fb) {
                    draw_picture(bk, c, &bs, blk, nblocks == 1, ly, d->fb);
                }
            } else {
                int indent = off == 0 ? bs.first_indent : bs.hang;
                int avail = bs.width - indent;
                int x = bs.x0 + indent, extra = 0;
                if (bs.center) {
                    x += (avail - ln.width) / 2;
                } else if (bs.justify && !ln.last && ln.nspaces > 0 && ln.width < avail) {
                    extra = avail - ln.width;
                }
                if (d->fb) {
                    draw_line(d, &bs, blk, &ln, x, ly + bs.base, extra);
                }
                if (hit_here) {
                    hit_line(d, &bs, blk, i, &ln, x, ly, extra);
                }
            }
            y += lh;
            top = top && lh == 0;
            first = false;
            hrun = ln.hyphen ? hrun + 1 : 0;
            off = ln.next;
            if (off >= blk->text_len) {
                break;
            }
        }
        prev_after = bs.after;
    }
    return 0;
}

int rd_layout_walk(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                   const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb, const char *footer,
                   rd_line_cb cb, void *arg)
{
    if (!pages || page < 0 || page >= pages->npages) {
        return -1;
    }
    const rd_chapter_t *ch = rd_book_chapter(b, spine);
    if (!ch) {
        return -1;
    }
    lctx_t c;
    ctx_init(&c, s, g, rd_book_language(b));
    draw_t d = {fb, epd_font_properties_default(), NULL, 0, 0, false};
    d.props.fallback_glyph = '?';
    const rd_pos_t *to = page + 1 < pages->npages ? &pages->starts[page + 1] : NULL;
    int rc = walk_blocks(b, &c, ch->blocks, ch->nblocks, &pages->starts[page], to, &d, false, cb, arg);
    if (fb) {
        draw_footer(&d, &c, footer);
    }
    return rc;
}

int rd_layout_render(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                     const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb, const char *footer)
{
    return rd_layout_walk(b, pages, spine, page, s, g, fb, footer, NULL, NULL) == -1 ? -1 : 0;
}

int rd_layout_paginate_blocks(const rd_block_t *blocks, int nblocks, const rd_layout_settings_t *s,
                              const rd_page_geom_t *g, const char *lang, rd_chapter_pages_t *out)
{
    lctx_t c;
    ctx_init(&c, s, g, lang);
    starts_t st = {0};
    if (paginate(&c, blocks, nblocks, 0, &st) != 0) {
        free(st.v);
        out->starts = NULL;
        out->npages = 0;
        return -1;
    }
    out->starts = st.v;
    out->npages = st.n;
    return 0;
}

int rd_layout_walk_blocks(const rd_block_t *blocks, int nblocks, const rd_chapter_pages_t *pages, int page,
                          const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *lang, uint8_t *fb,
                          rd_line_cb cb, void *arg)
{
    if (!pages || page < 0 || page >= pages->npages) {
        return -1;
    }
    lctx_t c;
    ctx_init(&c, s, g, lang);
    draw_t d = {fb, epd_font_properties_default(), NULL, 0, 0, false};
    d.props.fallback_glyph = '?';
    const rd_pos_t *to = page + 1 < pages->npages ? &pages->starts[page + 1] : NULL;
    return walk_blocks(NULL, &c, blocks, nblocks, &pages->starts[page], to, &d, false, cb, arg);
}

int rd_layout_word_at(rd_book_t *b, const rd_chapter_pages_t *pages, int spine, int page,
                      const rd_layout_settings_t *s, const rd_page_geom_t *g, int x, int y, rd_word_hit_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!pages || page < 0 || page >= pages->npages) {
        return -1;
    }
    const rd_chapter_t *ch = rd_book_chapter(b, spine);
    if (!ch) {
        return -1;
    }
    lctx_t c;
    ctx_init(&c, s, g, rd_book_language(b));
    draw_t d = {NULL, epd_font_properties_default(), out, x, y, false};
    const rd_pos_t *to = page + 1 < pages->npages ? &pages->starts[page + 1] : NULL;
    if (walk_blocks(b, &c, ch->blocks, ch->nblocks, &pages->starts[page], to, &d, false, NULL, NULL) == -1) {
        return -1;
    }
    return d.found ? 1 : 0;
}

int rd_layout_word_at_blocks(const rd_block_t *blocks, int nblocks, const rd_chapter_pages_t *pages, int page,
                             const rd_layout_settings_t *s, const rd_page_geom_t *g, const char *lang, int x, int y,
                             rd_word_hit_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!pages || page < 0 || page >= pages->npages) {
        return -1;
    }
    lctx_t c;
    ctx_init(&c, s, g, lang);
    draw_t d = {NULL, epd_font_properties_default(), out, x, y, false};
    const rd_pos_t *to = page + 1 < pages->npages ? &pages->starts[page + 1] : NULL;
    if (walk_blocks(NULL, &c, blocks, nblocks, &pages->starts[page], to, &d, false, NULL, NULL) == -1) {
        return -1;
    }
    return d.found ? 1 : 0;
}

/* ---- preview, footer bar, positions ----------------------------------------------------------- */

int rd_layout_preview(const rd_layout_settings_t *s, const rd_page_geom_t *g, const rd_block_t *blocks, int nblocks,
                      int y0, int y1, uint8_t *fb)
{
    lctx_t c;
    ctx_init(&c, s, g, "en");
    c.top = y0;
    c.height = y1 - y0;
    if (c.height < c.lh) {
        return -1;
    }
    draw_t d = {fb, epd_font_properties_default(), NULL, 0, 0, false};
    d.props.fallback_glyph = '?';
    const rd_pos_t from = {0, 0, 0};
    return walk_blocks(NULL, &c, blocks, nblocks, &from, NULL, &d, true, NULL, NULL);
}

void rd_layout_footer_bar(const rd_layout_settings_t *s, const rd_page_geom_t *g, uint8_t *fb, double progress,
                          const double *marks, int nmarks, const char *right)
{
    if (g->footer_height <= 0) {
        return;
    }
    lctx_t c;
    ctx_init(&c, s, g, NULL);
    const int left = c.left, end = g->width - margins[c.s.margin];
    int bar_end = end;
    if (right && *right) {
        /* the right-hand text (a low battery) is drawn as with a text footer */
        char buf[64];
        snprintf(buf, sizeof(buf), "\t%s", right);
        draw_t d = {fb, epd_font_properties_default(), NULL, 0, 0, false};
        draw_footer(&d, &c, buf);
        const fmet_t *m = fmet(rd_reader_fonts(c.s.family, 0)->regular);
        uint32_t rl = (uint32_t)strlen(right), n;
        int rw = 0;
        for (uint32_t i = 0; i < rl; i += n) {
            rw += adv(m, utf8_at(right, i, rl, &n));
        }
        bar_end = end - rw - c.em;
    }
    const int w = bar_end - left;
    if (w < 20) {
        return;
    }
    if (progress < 0) {
        progress = 0;
    } else if (progress > 1) {
        progress = 1;
    }
    const int mid = g->height - g->footer_height / 2;
    /* a thin grey track, the part read in black, chapter starts as short ticks */
    epd_fill_rect((EpdRect){left, mid - 1, w, 2}, 0x90, fb);
    epd_fill_rect((EpdRect){left, mid - 3, (int)(w * progress + 0.5), 6}, 0x00, fb);
    for (int i = 0; i < nmarks; i++) {
        if (marks[i] > 0 && marks[i] < 1) {
            const int x = left + (int)(w * marks[i] + 0.5);
            epd_fill_rect((EpdRect){x, mid - 6, 2, 12}, marks[i] <= progress ? 0x00 : 0x70, fb);
        }
    }
}

uint32_t rd_layout_text_offset(rd_book_t *b, const rd_pos_t *p)
{
    int n = 0;
    const uint32_t *starts = rd_book_block_starts(b, p->spine, &n);
    if (!starts || n <= 0 || p->block < 0) {
        return 0;
    }
    const int blk = p->block < n ? p->block : n - 1;
    const uint32_t size = rd_book_spine_size(b, p->spine);
    const uint32_t start = starts[blk];
    const uint32_t end = blk + 1 < n ? starts[blk + 1] : size;
    const uint32_t off = p->offset < end - start ? p->offset : end - start;
    return start + off;
}
