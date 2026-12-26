/* XHTML -> blocks (docs/DESIGN.md "Format choice").
 *
 * One pass over the tokens with a stack of open elements. Block elements (p, div, h1-6, li,
 * blockquote, pre, td, ...) end the block being collected; text goes to the deepest open
 * block element, so a div with direct text becomes a paragraph and text after a nested block
 * starts a new block. Inline elements only change the style of the text (bold, italic, sup,
 * sub). Every block remembers the epub.js CFI element path of the element that owns it:
 * "/4/2/10" = steps of 2 x (index among the parent's ELEMENT children + 1), from <html>.
 *
 * The element nesting follows the markup as written (XML rules, which is how epub.js parses
 * XHTML), so the paths match the ABS web reader's. Mismatched end tags close back to the
 * matching open element, or are ignored. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "rd_book_internal.h"

#define MAX_STACK 256
#define PATH_CAP 2048

enum {
    T_OTHER = 0, T_HTML, T_HEAD, T_BODY, T_P, T_DIV, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6,
    T_BLOCKQUOTE, T_LI, T_UL, T_OL, T_DD, T_PRE, T_HR, T_BR, T_IMG, T_SVG, T_CENTER,
    T_BLOCK,  /* other block-level elements: section, table cells, figure, ... */
    T_SKIP,   /* contents ignored: script, style, ... */
    T_INLINE, /* inline elements with a style */
    T_VOID,   /* inline void elements (no end tag in HTML): meta, link, wbr, ... */
};

typedef struct {
    const char *name;
    uint8_t tag;
    uint8_t style;
} tag_info_t;

static const tag_info_t tags[] = {
    {"html", T_HTML, 0}, {"head", T_SKIP, 0}, {"body", T_BODY, 0}, {"p", T_P, 0},
    {"div", T_DIV, 0}, {"h1", T_H1, 0}, {"h2", T_H2, 0}, {"h3", T_H3, 0}, {"h4", T_H4, 0},
    {"h5", T_H5, 0}, {"h6", T_H6, 0}, {"blockquote", T_BLOCKQUOTE, 0}, {"li", T_LI, 0},
    {"ul", T_UL, 0}, {"ol", T_OL, 0}, {"dd", T_DD, 0}, {"pre", T_PRE, 0}, {"hr", T_HR, 0},
    {"br", T_BR, 0}, {"img", T_IMG, 0}, {"svg", T_SVG, 0}, {"center", T_CENTER, 0},
    {"section", T_BLOCK, 0}, {"article", T_BLOCK, 0}, {"aside", T_BLOCK, 0},
    {"header", T_BLOCK, 0}, {"footer", T_BLOCK, 0}, {"nav", T_BLOCK, 0},
    {"figure", T_BLOCK, 0}, {"figcaption", T_BLOCK, 0}, {"main", T_BLOCK, 0},
    {"address", T_BLOCK, 0}, {"hgroup", T_BLOCK, 0}, {"caption", T_BLOCK, 0},
    {"table", T_BLOCK, 0}, {"tbody", T_BLOCK, 0}, {"thead", T_BLOCK, 0}, {"tfoot", T_BLOCK, 0},
    {"tr", T_BLOCK, 0}, {"td", T_BLOCK, 0}, {"th", T_BLOCK, 0}, {"dl", T_BLOCK, 0},
    {"dt", T_BLOCK, 0}, {"details", T_BLOCK, 0}, {"summary", T_BLOCK, 0},
    {"fieldset", T_BLOCK, 0}, {"form", T_BLOCK, 0}, {"dialog", T_BLOCK, 0},
    {"script", T_SKIP, 0}, {"style", T_SKIP, 0}, {"title", T_SKIP, 0}, {"noscript", T_SKIP, 0},
    {"template", T_SKIP, 0}, {"audio", T_SKIP, 0}, {"video", T_SKIP, 0}, {"object", T_SKIP, 0},
    {"iframe", T_SKIP, 0}, {"canvas", T_SKIP, 0}, {"rt", T_SKIP, 0}, {"rp", T_SKIP, 0},
    {"b", T_INLINE, RD_STYLE_BOLD}, {"strong", T_INLINE, RD_STYLE_BOLD},
    {"i", T_INLINE, RD_STYLE_ITALIC}, {"em", T_INLINE, RD_STYLE_ITALIC},
    {"cite", T_INLINE, RD_STYLE_ITALIC}, {"var", T_INLINE, RD_STYLE_ITALIC},
    {"dfn", T_INLINE, RD_STYLE_ITALIC}, {"sup", T_INLINE, RD_STYLE_SUP},
    {"sub", T_INLINE, RD_STYLE_SUB},
    {"meta", T_VOID, 0}, {"link", T_VOID, 0}, {"wbr", T_VOID, 0}, {"input", T_VOID, 0},
    {"col", T_VOID, 0}, {"area", T_VOID, 0}, {"base", T_VOID, 0}, {"embed", T_VOID, 0},
    {"param", T_VOID, 0}, {"source", T_VOID, 0}, {"track", T_VOID, 0},
};

static const tag_info_t *lookup(const char *local)
{
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        if (strcmp(tags[i].name, local) == 0) {
            return &tags[i];
        }
    }
    return NULL;
}

static bool is_block_tag(uint8_t t)
{
    return (t >= T_BODY && t <= T_HR) || t == T_CENTER || t == T_BLOCK || t == T_HTML;
}

typedef struct {
    char name[32];      /* lower-case local name, for matching end tags */
    uint8_t tag;
    uint8_t style;      /* own inline style bits */
    bool block, skip, center, noindent;
    bool li_pending;    /* <li> whose bullet hasn't been written yet */
    uint16_t path_len;  /* length of the path string including this element's step */
    uint32_t nchild;    /* element children so far */
    int32_t counter;    /* <ol>: next number; <ul>: -1 */
    char prefix[16];    /* <li>: "•" or "12." and a no-break space */
} elem_t;

typedef struct {
    rd_chapter_build_t *c;
    elem_t *st;
    int depth;          /* st[0] is the document; st[1] the root element */
    char path[PATH_CAP];
    uint8_t style;      /* current inline style */
    int skip;           /* > 0 inside a skipped element */
    int pre;            /* > 0 inside <pre> */
    /* block being collected */
    bool open;
    uint32_t b_text, b_run, b_path;
    uint8_t b_kind, b_flags, b_depth;
    uint32_t b_prefix;  /* bytes of list prefix at the start (not "visible" text) */
    uint32_t b_src;     /* image block: its src in the srcs pool, or RD_NO_SRC */
    bool last_space;
    /* <svg> being skipped: its depth on the stack, and the first <image> href inside it
     * (the usual wrapper for a cover or a full-page illustration) */
    int svg_depth;
    char svg_href[512];
    /* ids wanted by the TOC */
    const char *const *ids;
    int nids;
    int *id_blocks;
} ctx_t;

/* ---- growable pools ---------------------------------------------------------------------- */

static bool grow(void **p, uint32_t *cap, uint32_t need, size_t elem, bool *oom)
{
    if (need <= *cap) {
        return true;
    }
    uint32_t n = *cap ? *cap : 64;
    while (n < need) {
        n *= 2;
    }
    void *q = rd_mem_realloc(*p, (size_t)n * elem);
    if (!q) {
        *oom = true;
        return false;
    }
    *p = q;
    *cap = n;
    return true;
}

static void put_bytes(ctx_t *x, const char *s, size_t n)
{
    rd_chapter_build_t *c = x->c;
    if (!grow((void **)&c->text, &c->cap_text, c->text_len + (uint32_t)n + 1, 1, &c->oom)) {
        return;
    }
    memcpy(c->text + c->text_len, s, n);
    c->text_len += (uint32_t)n;
}

static uint32_t blen(const ctx_t *x)
{
    return x->c->text_len - x->b_text;
}

/* Starts a new run when the style changes. */
static void set_run(ctx_t *x, uint8_t style)
{
    rd_chapter_build_t *c = x->c;
    uint32_t n = c->nruns - x->b_run;
    uint32_t at = blen(x);
    if (n > 0) {
        rd_run_t *last = &c->runs[c->nruns - 1];
        if (last->style == style) {
            return;
        }
        if (last->start == at) {
            /* empty run: restyle it, or drop it if that merges with the one before */
            if (n > 1 && c->runs[c->nruns - 2].style == style) {
                c->nruns--;
            } else {
                last->style = style;
            }
            return;
        }
    }
    if (!grow((void **)&c->runs, &c->cap_runs, c->nruns + 1, sizeof(rd_run_t), &c->oom)) {
        return;
    }
    c->runs[c->nruns].start = (uint16_t)at;
    c->runs[c->nruns].style = style;
    c->nruns++;
}

static void put_cp(ctx_t *x, uint32_t cp, uint8_t style)
{
    char u[4];
    size_t k = rd_utf8_put(u, cp);
    set_run(x, style);
    put_bytes(x, u, k);
    x->last_space = cp == ' ';
}

/* ---- blocks ---------------------------------------------------------------------------------- */

static int owner_index(const ctx_t *x)
{
    for (int i = x->depth; i >= 1; i--) {
        if (x->st[i].block) {
            return i;
        }
    }
    return 1;
}

static bool block_noindent_after(uint8_t kind)
{
    return (kind >= RD_BLK_H1 && kind <= RD_BLK_H6) || kind == RD_BLK_HR || kind == RD_BLK_IMAGE;
}

static void begin_block(ctx_t *x, uint8_t kind, uint8_t flags, uint8_t depth, int owner)
{
    rd_chapter_build_t *c = x->c;
    x->open = true;
    x->b_text = c->text_len;
    x->b_run = c->nruns;
    x->b_kind = kind;
    x->b_flags = flags;
    x->b_depth = depth;
    x->b_prefix = 0;
    x->b_src = RD_NO_SRC;
    x->last_space = false;
    uint16_t plen = owner >= 1 ? x->st[owner].path_len : 0;
    x->b_path = c->paths_len;
    if (grow((void **)&c->paths, &c->cap_paths, c->paths_len + plen + 1u, 1, &c->oom)) {
        memcpy(c->paths + c->paths_len, x->path, plen);
        c->paths[c->paths_len + plen] = 0;
        c->paths_len += plen + 1u;
    }
    if (!c->nblocks || block_noindent_after(c->blocks[c->nblocks - 1].kind)) {
        x->b_flags |= RD_BLKF_NO_INDENT;
    }
}

/* Opens a text block owned by the deepest block element, with kind/flags from the stack. */
static void open_text_block(ctx_t *x)
{
    int owner = owner_index(x);
    uint8_t kind = RD_BLK_PARA, flags = 0, depth = 0;
    elem_t *li = NULL;
    for (int i = x->depth; i >= 1; i--) {
        const elem_t *e = &x->st[i];
        if (e->tag >= T_H1 && e->tag <= T_H6) {
            kind = (uint8_t)(RD_BLK_H1 + (e->tag - T_H1));
            break;
        }
        if (e->tag == T_PRE) {
            kind = RD_BLK_PRE;
            break;
        }
        if (e->tag == T_LI && e->li_pending) {
            kind = RD_BLK_LIST_ITEM;
            li = &x->st[i];
            break;
        }
        if (e->tag == T_BLOCKQUOTE) {
            kind = RD_BLK_QUOTE;
            break;
        }
    }
    for (int i = 1; i <= x->depth; i++) {
        const elem_t *e = &x->st[i];
        if (e->center) {
            flags |= RD_BLKF_CENTER;
        }
        if ((e->tag == T_BLOCKQUOTE || e->tag == T_UL || e->tag == T_OL || e->tag == T_DD) && depth < 255) {
            depth++;
        }
    }
    if (x->st[owner].noindent) {
        flags |= RD_BLKF_NO_INDENT;
    }
    begin_block(x, kind, flags, depth, owner);
    if (li) {
        li->li_pending = false;
        set_run(x, 0);
        put_bytes(x, li->prefix, strlen(li->prefix));
        x->b_prefix = blen(x);
        x->last_space = true;
    }
}

static bool visible(const char *s, size_t n)
{
    const char *p = s, *end = s + n;
    while (p < end) {
        uint32_t cp = rd_xml_next_cp(&p, end, false);
        if (cp != ' ' && cp != '\n' && cp != 0xA0 && cp != 0x200B) {
            return true;
        }
    }
    return false;
}

static void end_block(ctx_t *x)
{
    if (!x->open) {
        return;
    }
    rd_chapter_build_t *c = x->c;
    x->open = false;
    /* trailing spaces and line breaks */
    while (c->text_len > x->b_text + x->b_prefix &&
           (c->text[c->text_len - 1] == ' ' || c->text[c->text_len - 1] == '\n')) {
        c->text_len--;
    }
    uint32_t len = blen(x);
    bool keep = x->b_kind == RD_BLK_HR || x->b_kind == RD_BLK_IMAGE ||
                visible(c->text + x->b_text + x->b_prefix, len - x->b_prefix);
    if (!keep || c->oom) {
        c->text_len = x->b_text;
        c->nruns = x->b_run;
        c->paths_len = x->b_path;
        return;
    }
    while (c->nruns > x->b_run + 1 && c->runs[c->nruns - 1].start >= len) {
        c->nruns--;
    }
    if (c->nruns == x->b_run) {
        /* text-less block (HR): one run so runs[0].start == 0 holds */
        set_run(x, 0);
    }
    if (!grow((void **)&c->text, &c->cap_text, c->text_len + 1, 1, &c->oom) ||
        !grow((void **)&c->blocks, &c->cap_blocks, c->nblocks + 1, sizeof(rd_blk_rec_t), &c->oom)) {
        return;
    }
    c->text[c->text_len++] = 0;
    rd_blk_rec_t *r = &c->blocks[c->nblocks++];
    r->kind = x->b_kind;
    r->flags = x->b_flags;
    r->depth = x->b_depth;
    r->text_off = x->b_text;
    r->text_len = len;
    r->run_off = x->b_run;
    r->nruns = (uint16_t)(c->nruns - x->b_run);
    r->path_off = x->b_path;
    r->src_off = x->b_src;
    r->image = RD_IMG_NONE;
    r->img_w = r->img_h = 0;
    c->text_bytes += len;
}

/* Keeps a picture's address for rd_convert.c; returns its offset in the srcs pool. */
static uint32_t put_src(ctx_t *x, const char *src)
{
    rd_chapter_build_t *c = x->c;
    if (!src || !src[0]) {
        return RD_NO_SRC;
    }
    const uint32_t n = (uint32_t)strlen(src) + 1u, at = c->srcs_len;
    if (!grow((void **)&c->srcs, &c->cap_srcs, at + n, 1, &c->oom)) {
        return RD_NO_SRC;
    }
    memcpy(c->srcs + at, src, n);
    c->srcs_len += n;
    return at;
}

/* A block of its own (HR, image) owned by the element on top of the stack; src: a picture's
 * address (NULL for none). */
static void simple_block(ctx_t *x, uint8_t kind, const char *text, const char *src)
{
    end_block(x);
    uint8_t flags = 0, depth = 0;
    for (int i = 1; i <= x->depth; i++) {
        if (x->st[i].center) {
            flags |= RD_BLKF_CENTER;
        }
        if (x->st[i].tag == T_BLOCKQUOTE || x->st[i].tag == T_UL || x->st[i].tag == T_OL) {
            depth++;
        }
    }
    begin_block(x, kind, flags, depth, x->depth);
    x->b_src = put_src(x, src);
    set_run(x, kind == RD_BLK_IMAGE ? RD_STYLE_ITALIC : 0);
    put_bytes(x, text, strlen(text));
    end_block(x);
}

/* Long paragraphs are split (run offsets are 16 bit); the rest continues with the same
 * element path, without an indent. */
static void maybe_split(ctx_t *x, uint32_t cp)
{
    uint32_t len = blen(x);
    bool at_break = x->pre ? cp == '\n' : cp == ' ';
    if ((len >= RD_BLOCK_SPLIT_AT && at_break) || len >= RD_BLOCK_MAX_TEXT) {
        uint8_t kind = x->b_kind == RD_BLK_LIST_ITEM ? RD_BLK_PARA : x->b_kind;
        uint8_t flags = x->b_flags | RD_BLKF_NO_INDENT, depth = x->b_depth;
        uint8_t style = x->c->nruns > x->b_run ? x->c->runs[x->c->nruns - 1].style : 0;
        end_block(x);
        begin_block(x, kind, flags, depth, owner_index(x));
        x->b_flags = flags;
        set_run(x, style);
    }
}

static bool is_ws(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f';
}

static void add_text(ctx_t *x, const char *s, size_t n, bool entities)
{
    if (x->skip || x->depth < 1) {
        return;
    }
    const char *p = s, *end = s + n;
    while (p < end && !x->c->oom) {
        uint32_t cp = rd_xml_next_cp(&p, end, entities);
        /* invisible format characters that only get in the way of line breaking */
        if (cp == 0xFEFF || cp == 0x200C || cp == 0x200D || cp == 0x200E || cp == 0x200F || cp == 0x2060 ||
            (cp >= 0x202A && cp <= 0x202E) || cp == 0 || (cp < 0x20 && !is_ws(cp))) {
            continue;
        }
        if (x->pre) {
            if (cp == '\r') {
                continue;
            }
            if (!x->open) {
                if (cp == '\n') {
                    continue; /* the newline right after <pre> */
                }
                open_text_block(x);
            }
            maybe_split(x, cp);
            if (cp == '\t') {
                for (int i = 0; i < 4; i++) {
                    put_cp(x, ' ', x->style);
                }
                continue;
            }
            if (cp == '\n' && blen(x) == x->b_prefix) {
                continue;
            }
            put_cp(x, cp, x->style);
            continue;
        }
        if (is_ws(cp)) {
            if (x->open && !x->last_space && blen(x) > x->b_prefix && x->c->text[x->c->text_len - 1] != '\n') {
                maybe_split(x, ' ');
                if (blen(x) > 0) {
                    put_cp(x, ' ', x->style);
                }
            }
            continue;
        }
        if (!x->open) {
            open_text_block(x);
        }
        if (blen(x) >= RD_BLOCK_MAX_TEXT) {
            maybe_split(x, cp);
        }
        put_cp(x, cp, x->style);
    }
}

static void line_break(ctx_t *x)
{
    if (!x->open || x->skip) {
        return;
    }
    rd_chapter_build_t *c = x->c;
    while (c->text_len > x->b_text + x->b_prefix && c->text[c->text_len - 1] == ' ') {
        c->text_len--;
    }
    uint32_t len = blen(x);
    if (len == x->b_prefix) {
        return; /* a break at the start of a block is just spacing */
    }
    /* at most one empty line from <br/><br/> */
    if (len >= 2 && c->text[c->text_len - 1] == '\n' && c->text[c->text_len - 2] == '\n') {
        return;
    }
    put_cp(x, '\n', x->style);
    x->last_space = true;
}

/* ---- element stack ------------------------------------------------------------------------- */

static void recompute_style(ctx_t *x)
{
    uint8_t s = 0;
    for (int i = 1; i <= x->depth; i++) {
        s |= x->st[i].style;
    }
    x->style = s;
}

static bool class_has(const char *cls, const char *const *words)
{
    char buf[256];
    size_t n = strlen(cls);
    if (n >= sizeof(buf)) {
        n = sizeof(buf) - 1;
    }
    for (size_t i = 0; i < n; i++) {
        buf[i] = (char)tolower((unsigned char)cls[i]);
    }
    buf[n] = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t\n\r", &save); tok; tok = strtok_r(NULL, " \t\n\r", &save)) {
        for (int k = 0; words[k]; k++) {
            if (strcmp(tok, words[k]) == 0) {
                return true;
            }
        }
    }
    return false;
}

/* "font-weight: bold" etc. in a style attribute, spaces and case ignored. */
static bool style_has(const char *style, const char *what)
{
    char buf[256];
    size_t n = 0;
    for (const char *p = style; *p && n < sizeof(buf) - 1; p++) {
        if (!isspace((unsigned char)*p)) {
            buf[n++] = (char)tolower((unsigned char)*p);
        }
    }
    buf[n] = 0;
    return strstr(buf, what) != NULL;
}

static void pop(ctx_t *x)
{
    if (x->depth < 1) {
        return;
    }
    elem_t *e = &x->st[x->depth];
    if (e->block) {
        end_block(x);
    }
    if (e->skip && x->skip > 0 && (e->tag == T_SKIP || e->tag == T_SVG)) {
        x->skip--;
    }
    if (e->tag == T_SVG && x->svg_depth == x->depth) {
        /* the picture inside, or "[image]" for a drawing */
        x->svg_depth = 0;
        simple_block(x, RD_BLK_IMAGE, "[image]", x->svg_href);
    }
    if (e->tag == T_PRE && x->pre > 0) {
        if (x->open) {
            end_block(x);
        }
        x->pre--;
    }
    x->depth--;
    x->path[x->depth >= 1 ? x->st[x->depth].path_len : 0] = 0;
    recompute_style(x);
}

static void push(ctx_t *x, rd_xml_t *t, const char *local, const tag_info_t *info)
{
    if (x->depth + 1 >= MAX_STACK) {
        return; /* absurd nesting: ignore deeper elements (their text still counts) */
    }
    elem_t *parent = &x->st[x->depth];
    parent->nchild++;
    elem_t *e = &x->st[++x->depth];
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", local);
    e->tag = info ? info->tag : T_OTHER;
    e->style = info ? info->style : 0;
    e->block = is_block_tag(e->tag);
    e->counter = -1;
    uint16_t plen = x->depth >= 2 ? parent->path_len : 0;
    if (x->depth >= 2) {
        int k = snprintf(x->path + plen, PATH_CAP - plen, "/%u", (unsigned)(2u * parent->nchild));
        if (k > 0 && plen + k < PATH_CAP) {
            plen = (uint16_t)(plen + k);
        }
    }
    e->path_len = plen;
    x->path[plen] = 0;

    if (x->skip && x->svg_depth && !x->svg_href[0] && strcmp(local, "image") == 0) {
        /* <svg><image xlink:href="..."/></svg> */
        if (!rd_xml_attr(t, "xlink:href", x->svg_href, sizeof(x->svg_href))) {
            rd_xml_attr(t, "href", x->svg_href, sizeof(x->svg_href));
        }
    }
    if (x->skip || e->tag == T_SKIP) {
        e->skip = true;
        if (e->tag == T_SKIP || e->tag == T_SVG) {
            x->skip++;
        }
        return;
    }
    if (e->block) {
        /* first, so an id on this element names its own block, not the text before it */
        end_block(x);
    }
    char v[256];
    if (x->nids > 0 && rd_xml_attr(t, "id", v, sizeof(v))) {
        for (int i = 0; i < x->nids; i++) {
            if (x->id_blocks[i] < 0 && strcmp(x->ids[i], v) == 0) {
                x->id_blocks[i] = (int)x->c->nblocks;
            }
        }
    }
    static const char *const center_words[] = {"center", "centre", "centered", "centred", "text-center",
                                               "align-center", "aligncenter", "center-text", NULL};
    static const char *const noindent_words[] = {"noindent", "no-indent", "nonindent", "first",
                                                 "nind", "noind", "texttop", NULL};
    if (e->tag == T_CENTER) {
        e->center = true;
    }
    if (e->block) {
        if (rd_xml_attr(t, "class", v, sizeof(v))) {
            if (class_has(v, center_words)) {
                e->center = true;
            }
            if (class_has(v, noindent_words)) {
                e->noindent = true;
            }
        }
        if (rd_xml_attr(t, "align", v, sizeof(v)) && strcasecmp(v, "center") == 0) {
            e->center = true;
        }
    }
    if (rd_xml_attr(t, "style", v, sizeof(v))) {
        if (e->block && style_has(v, "text-align:center")) {
            e->center = true;
        }
        if (e->block && style_has(v, "text-indent:0")) {
            e->noindent = true;
        }
        if (style_has(v, "font-weight:bold") || style_has(v, "font-weight:700")) {
            e->style |= RD_STYLE_BOLD;
        }
        if (style_has(v, "font-style:italic")) {
            e->style |= RD_STYLE_ITALIC;
        }
    }
    if (e->style) {
        recompute_style(x);
    }
    switch (e->tag) {
    case T_OL:
        e->counter = 1;
        if (rd_xml_attr(t, "start", v, sizeof(v))) {
            e->counter = atoi(v);
        }
        break;
    case T_LI: {
        e->li_pending = true;
        elem_t *list = NULL;
        for (int i = x->depth - 1; i >= 1; i--) {
            if (x->st[i].tag == T_OL || x->st[i].tag == T_UL) {
                list = &x->st[i];
                break;
            }
        }
        if (list && list->tag == T_OL) {
            if (rd_xml_attr(t, "value", v, sizeof(v))) {
                list->counter = atoi(v);
            }
            /* a no-break space after the marker: never a line break there, and justification
             * leaves the gap alone */
            snprintf(e->prefix, sizeof(e->prefix), "%d.\xC2\xA0", (int)list->counter);
            list->counter++;
        } else {
            snprintf(e->prefix, sizeof(e->prefix), "\xE2\x80\xA2\xC2\xA0"); /* bullet, no-break space */
        }
        break;
    }
    case T_PRE:
        x->pre++;
        break;
    case T_SVG:
        /* the block is made when the svg ends (pop), once its <image> is known */
        e->skip = true;
        x->skip++;
        end_block(x);
        x->svg_depth = x->depth;
        x->svg_href[0] = 0;
        break;
    case T_HR:
        simple_block(x, RD_BLK_HR, "", NULL);
        break;
    case T_BR:
        line_break(x);
        break;
    case T_IMG: {
        char alt[200] = "";
        if (!rd_xml_attr(t, "alt", alt, sizeof(alt)) || !alt[0]) {
            rd_xml_attr(t, "title", alt, sizeof(alt));
        }
        /* a drop-cap letter drawn as an image: keep the letter in the text */
        size_t ncp = 0;
        for (const char *p = alt; *p; p++) {
            ncp += ((unsigned char)*p & 0xC0) != 0x80;
        }
        if (x->open && ncp >= 1 && ncp <= 2) {
            add_text(x, alt, strlen(alt), false);
            break;
        }
        char txt[220], src[512];
        if (alt[0]) {
            snprintf(txt, sizeof(txt), "[image: %s]", alt);
        } else {
            snprintf(txt, sizeof(txt), "[image]");
        }
        if (!rd_xml_attr(t, "src", src, sizeof(src))) {
            src[0] = 0;
        }
        simple_block(x, RD_BLK_IMAGE, txt, src);
        break;
    }
    default:
        break;
    }
}

static bool is_void(const char *local, const tag_info_t *info)
{
    (void)local;
    return info && (info->tag == T_BR || info->tag == T_HR || info->tag == T_IMG || info->tag == T_VOID);
}

void rd_chapter_build_free(rd_chapter_build_t *c)
{
    free(c->blocks);
    free(c->text);
    free(c->runs);
    free(c->paths);
    free(c->srcs);
    memset(c, 0, sizeof(*c));
}

int rd_xhtml_convert(const char *doc, size_t len, rd_chapter_build_t *out, const char *const *ids, int nids,
                     int *id_blocks, rd_keep_going_fn keep_going, void *arg)
{
    memset(out, 0, sizeof(*out));
    ctx_t *x = rd_mem_calloc(1, sizeof(ctx_t));
    elem_t *st = rd_mem_calloc(MAX_STACK, sizeof(elem_t));
    if (!x || !st) {
        free(x);
        free(st);
        return -1;
    }
    x->c = out;
    x->st = st;
    x->ids = ids;
    x->nids = nids;
    x->id_blocks = id_blocks;
    for (int i = 0; i < nids; i++) {
        id_blocks[i] = -1;
    }
    rd_xml_t t;
    rd_xml_init(&t, doc, len);
    char local[32];
    bool stopped = false;
    for (unsigned ntok = 1;; ntok++) {
        rd_xml_tok_t tok = rd_xml_next(&t);
        if (tok == RX_EOF || out->oom) {
            break;
        }
        if (keep_going && (ntok & 4095) == 0 && !keep_going(arg)) {
            stopped = true;
            break;
        }
        if (tok == RX_TEXT) {
            add_text(x, t.text, t.text_len, !t.cdata);
            continue;
        }
        rd_xml_local_name(&t, local, sizeof(local));
        const tag_info_t *info = lookup(local);
        if (tok == RX_START || tok == RX_EMPTY) {
            if (info && info->tag == T_BODY) {
                /* a <head> left open (HTML lets its end tag out) ends here, or the whole
                 * body would be skipped with it */
                for (int i = x->depth; i >= 1; i--) {
                    if (strcmp(x->st[i].name, "head") == 0) {
                        while (x->depth >= i) {
                            pop(x);
                        }
                        break;
                    }
                }
            }
            push(x, &t, local, info);
            if (tok == RX_EMPTY || is_void(local, info)) {
                /* empty element: nothing inside; <p/> or <div/> just ends the block */
                pop(x);
            }
            continue;
        }
        /* end tag: close back to the matching element; ignore it if none is open */
        if (is_void(local, info)) {
            continue;
        }
        int match = -1;
        for (int i = x->depth; i >= 1; i--) {
            if (strcmp(x->st[i].name, local) == 0) {
                match = i;
                break;
            }
        }
        if (match < 0) {
            continue;
        }
        while (x->depth >= match) {
            pop(x);
        }
    }
    while (x->depth >= 1) {
        pop(x);
    }
    end_block(x);
    int nb = (int)out->nblocks;
    for (int i = 0; i < nids; i++) {
        if (id_blocks[i] >= nb) {
            id_blocks[i] = nb > 0 ? nb - 1 : 0;
        }
    }
    bool oom = out->oom;
    free(st);
    free(x);
    return oom ? -1 : stopped ? -2 : 0;
}
