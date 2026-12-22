/* Layout: chapter blocks -> lines -> pages, and drawing one page.
 *
 * Lines are broken greedily: break opportunities are spaces, soft hyphens (drawn as "-"),
 * zero-width spaces and the place after a dash; a word wider than the line is cut where it
 * overflows. Pagination and drawing run the same line breaker from the same start positions
 * (page starts are (block, offset) of a line start), so a page always draws exactly the text
 * the page table gave it, and a page start doesn't depend on anything before it in the block.
 *
 * Glyph advances come from a per-font table (Latin and general punctuation), so measuring
 * costs a table lookup per character; nothing is allocated per glyph or per line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rd_book_internal.h"
#include "rd_layout.h"
#include "rd_layout_internal.h"

#define LAYOUT_VERSION 2 /* 2: pictures */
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

static int glyph_adv(const EpdFont *f, uint32_t cp, int space, int fallback)
{
    if (cp == 0xAD || cp == 0x200B) {
        return 0;
    }
    const EpdGlyph *g = epd_get_glyph(f, cp);
    if (g) {
        return g->advance_x;
    }
    return space_like(cp) ? space : fallback;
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
    fmet_t *m = malloc(sizeof(fmet_t));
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
    uint8_t v[6] = {s->family, s->size, s->line_spacing, s->margin, s->justify ? 1 : 0, s->para_spacing ? 1 : 0};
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
} lctx_t;

static void ctx_init(lctx_t *c, const rd_layout_settings_t *s, const rd_page_geom_t *g)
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
    bs->justify = c->s.justify && !bs->center && (k == RD_BLK_PARA || k == RD_BLK_QUOTE || k == RD_BLK_LIST_ITEM);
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

/* One line of block b starting at `start` (a line start, see line_t.next). */
static void break_line(bstyle_t *bs, const rd_block_t *b, uint32_t start, line_t *ln)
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
        int w = adv(met(bs, st), cp);
        if (x + w > avail && i > start) {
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

/* The next line of a block: a rule and a picture are one line covering the whole block. */
static void block_line(bstyle_t *bs, const rd_block_t *b, uint32_t off, line_t *ln)
{
    if (b->kind == RD_BLK_HR || bs->unit) {
        *ln = (line_t){0, b->text_len, b->text_len, 0, 0, false, true};
        return;
    }
    break_line(bs, b, off, ln);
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
        rd_pos_t *v = realloc(s->v, (size_t)nc * sizeof(rd_pos_t));
        if (!v) {
            s->oom = true;
            return;
        }
        s->v = v;
        s->cap = nc;
    }
    s->v[s->n++] = (rd_pos_t){spine, block, off};
}

static int paginate(const lctx_t *c, const rd_chapter_t *ch, starts_t *out)
{
    const int H = c->height;
    push_start(out, ch->spine, 0, 0);
    int y = 0, prev_after = 0;
    bool top = true;
    /* the heading blocks placed last on this page (keep-with-next) */
    int head_first = -1;
    bool head_at_top = false;
    int i = 0;
    while (i < ch->nblocks && !out->oom) {
        const rd_block_t *b = &ch->blocks[i];
        bstyle_t bs;
        block_style(c, b, &bs);
        bool restart = false;
        uint32_t off = 0;
        bool first = true;
        for (;;) {
            line_t ln;
            block_line(&bs, b, off, &ln);
            int gap = (first && !top) ? (prev_after > bs.before ? prev_after : bs.before) : 0;
            if (!top && y + gap + bs.lh > H) {
                if (first && !is_heading(b->kind) && head_first >= 0 && !head_at_top) {
                    /* don't leave a heading alone at the bottom: it starts the next page
                     * (it didn't start this one, so this can't loop) */
                    push_start(out, ch->spine, head_first, 0);
                    i = head_first;
                    head_first = -1;
                    y = 0;
                    top = true;
                    prev_after = 0;
                    restart = true;
                    break;
                }
                push_start(out, ch->spine, i, off);
                y = 0;
                top = true;
                gap = 0;
                head_first = -1;
            }
            if (first && is_heading(b->kind)) {
                if (head_first < 0) {
                    head_first = i;
                    head_at_top = top;
                }
            }
            y += gap + bs.lh;
            top = false;
            first = false;
            off = ln.next;
            if (off >= b->text_len) {
                break;
            }
        }
        if (restart) {
            continue;
        }
        if (!is_heading(b->kind)) {
            head_first = -1;
        }
        prev_after = bs.after;
        i++;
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
        out->starts = malloc(n * sizeof(rd_pos_t));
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
    ctx_init(&c, s, g);
    int nblocks = 0;
    rd_book_block_starts(b, spine, &nblocks);
    uint32_t key = layout_key(&c, g);
    char path[320];
    const char *dir = cache_dir ? cache_dir : rd_book_cache_dir(b);
    pg_path(path, sizeof(path), dir, key, spine);
    if (pg_load(path, key, spine, nblocks, out)) {
        return 0;
    }
    const rd_chapter_t *ch = rd_book_chapter(b, spine);
    if (!ch) {
        return -1;
    }
    starts_t st = {0};
    if (paginate(&c, ch, &st) != 0) {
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
} draw_t;

static void draw_text(draw_t *d, const EpdFont *f, const char *s, int x, int y)
{
    if (!*s) {
        return;
    }
    int cx = x, cy = y;
    epd_write_string(f, s, &cx, &cy, d->fb, &d->props);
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
        if (fl && (st != fst || fl + n + 1 >= sizeof(frag))) {
            FLUSH();
        }
        if (!fl) {
            fx = x;
            fst = st;
        }
        if (!epd_get_glyph(font_of(bs, st), cp)) {
            /* not in the font: the fallback glyph, which the advance table measured */
            cp = '?';
            frag[fl++] = '?';
        } else {
            memcpy(frag + fl, b->text + i, n);
            fl += n;
        }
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
        if (w + cw > room || o + n + 4 >= sizeof(buf)) {
            cut = true;
            break;
        }
        memcpy(buf + o, footer + i, n);
        o += n;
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
    ctx_init(&c, s, g);
    draw_t d = {fb, epd_font_properties_default()};
    d.props.fallback_glyph = '?';
    const rd_pos_t *from = &pages->starts[page];
    const rd_pos_t *to = page + 1 < pages->npages ? &pages->starts[page + 1] : NULL;
    int y = 0, prev_after = 0, rc = 0;
    bool top = true;
    for (int i = from->block; i < ch->nblocks; i++) {
        const rd_block_t *blk = &ch->blocks[i];
        if (to && i > to->block) {
            break;
        }
        bstyle_t bs;
        block_style(&c, blk, &bs);
        uint32_t off = i == from->block ? from->offset : 0;
        bool first = true;
        for (;;) {
            if (to && i == to->block && off >= to->offset) {
                goto footer; /* the next page starts here */
            }
            line_t ln;
            block_line(&bs, blk, off, &ln);
            int gap = (first && !top) ? (prev_after > bs.before ? prev_after : bs.before) : 0;
            if (!top && y + gap + bs.lh > c.height) {
                rc = -2; /* can't happen with a matching page table; never draw past it */
                goto footer;
            }
            y += gap;
            int ly = c.top + y;
            if (cb) {
                cb(i, ln.start, ln.end, ln.next, ly, arg);
            }
            if (!fb) {
                /* lines only */
            } else if (blk->kind == RD_BLK_HR) {
                int w = bs.width / 3;
                epd_draw_hline(bs.x0 + (bs.width - w) / 2, ly + bs.lh / 2, w, 0x40, fb);
            } else if (bs.unit) {
                draw_picture(b, &c, &bs, blk, ch->nblocks == 1, ly, fb);
            } else {
                int indent = off == 0 ? bs.first_indent : bs.hang;
                int avail = bs.width - indent;
                int x = bs.x0 + indent, extra = 0;
                if (bs.center) {
                    x += (avail - ln.width) / 2;
                } else if (bs.justify && !ln.last && ln.nspaces > 0 && ln.width < avail) {
                    extra = avail - ln.width;
                }
                draw_line(&d, &bs, blk, &ln, x, ly + bs.base, extra);
            }
            y += bs.lh;
            top = false;
            first = false;
            off = ln.next;
            if (off >= blk->text_len) {
                break;
            }
        }
        prev_after = bs.after;
    }
footer:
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
