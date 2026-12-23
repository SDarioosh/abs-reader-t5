/* An opened book: book.idx in memory (title, spine with block offsets, TOC), chapter loading
 * and positions <-> overall progress. See rd_convert.c for the book.idx layout. */
#include <stdlib.h>
#include <string.h>

#include "rd_book_internal.h"
#include "rd_cover.h"

typedef struct {
    bool linear;
    uint32_t text_size, nblocks;
    uint32_t before;    /* linear text of the spine items before this one */
    char *idref, *href;
    uint32_t *starts;   /* nblocks block start offsets */
} sp_t;

struct rd_book {
    char dir[256];
    char *title, *author;
    char lang[16];      /* dc:language ("" if none; caches made before it was kept have none) */
    sp_t *spine;
    int nspine;
    rd_toc_entry_t *toc;
    int ntoc;
    uint32_t total;
    rd_chapter_t cur;   /* rd_book_load_chapter's chapter (the caller's) */
    rd_chapter_t aux;   /* internal users' chapter */
    /* the last two pictures drawn (a page turn back and forth reads none again) */
    struct {
        int id;
        unsigned used;
        rd_cover_img_t img;
    } pics[2];
    unsigned pic_tick;
};

typedef struct {
    const uint8_t *p, *end;
    bool bad;
} rd_t;

static uint32_t r32(rd_t *r)
{
    if (r->end - r->p < 4) {
        r->bad = true;
        return 0;
    }
    uint32_t v = rd_le32(r->p);
    r->p += 4;
    return v;
}

static uint8_t r8(rd_t *r)
{
    if (r->end - r->p < 1) {
        r->bad = true;
        return 0;
    }
    return *r->p++;
}

static char *rstr(rd_t *r)
{
    if (r->end - r->p < 2) {
        r->bad = true;
        return NULL;
    }
    uint16_t n = rd_le16(r->p);
    r->p += 2;
    if (r->end - r->p < n) {
        r->bad = true;
        return NULL;
    }
    char *s = rd_mem_alloc((size_t)n + 1);
    if (!s) {
        r->bad = true;
        return NULL;
    }
    memcpy(s, r->p, n);
    s[n] = 0;
    r->p += n;
    return s;
}

static void rstr_into(rd_t *r, char *out, size_t cap)
{
    char *s = rstr(r);
    snprintf(out, cap, "%s", s ? s : "");
    free(s);
}

bool rd_book_cache_ok(const char *cache_dir)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/book.idx", cache_dir);
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint8_t head[8], tail[4];
    bool ok = fread(head, 1, 8, f) == 8 && memcmp(head, RD_IDX_MAGIC, 4) == 0 &&
              rd_le32(head + 4) == RD_BOOK_CACHE_VERSION && fseek(f, -4, SEEK_END) == 0 &&
              fread(tail, 1, 4, f) == 4 && memcmp(tail, RD_IDX_END, 4) == 0;
    fclose(f);
    return ok;
}

void rd_book_close(rd_book_t *b)
{
    if (!b) {
        return;
    }
    free(b->title);
    free(b->author);
    for (int i = 0; i < b->nspine; i++) {
        free(b->spine[i].idref);
        free(b->spine[i].href);
        free(b->spine[i].starts);
    }
    free(b->spine);
    free(b->toc);
    rd_chapter_free(&b->cur);
    rd_chapter_free(&b->aux);
    for (int i = 0; i < 2; i++) {
        rd_cover_free(&b->pics[i].img);
    }
    free(b);
}

const rd_cover_img_t *rd_book_image(rd_book_t *b, int id)
{
    if (!b || id < 0) {
        return NULL;
    }
    int slot = 0;
    for (int i = 0; i < 2; i++) {
        if (b->pics[i].img.px && b->pics[i].id == id) {
            b->pics[i].used = ++b->pic_tick;
            return &b->pics[i].img;
        }
        if (!b->pics[i].img.px || b->pics[i].used < b->pics[slot].used) {
            slot = i;
        }
    }
    /* an empty slot, else the least recently used one */
    if (!b->pics[0].img.px) {
        slot = 0;
    } else if (!b->pics[1].img.px) {
        slot = 1;
    }
    rd_cover_free(&b->pics[slot].img);
    char path[300];
    rd_image_path(path, sizeof(path), b->dir, id);
    if (rd_image_load(path, &b->pics[slot].img) != 0) {
        return NULL;
    }
    b->pics[slot].id = id;
    b->pics[slot].used = ++b->pic_tick;
    return &b->pics[slot].img;
}

rd_book_t *rd_book_open(const char *cache_dir)
{
    if (strlen(cache_dir) >= 200 || !rd_book_cache_ok(cache_dir)) {
        return NULL;
    }
    char path[300];
    snprintf(path, sizeof(path), "%s/book.idx", cache_dir);
    size_t len = 0;
    char *buf = rd_read_file(path, &len);
    if (!buf) {
        return NULL;
    }
    rd_book_t *b = rd_mem_calloc(1, sizeof(rd_book_t));
    if (!b) {
        free(buf);
        return NULL;
    }
    b->cur.spine = b->aux.spine = -1;
    snprintf(b->dir, sizeof(b->dir), "%s", cache_dir);
    rd_t r = {(const uint8_t *)buf + 8, (const uint8_t *)buf + len, len < 12};
    b->title = rstr(&r);
    b->author = rstr(&r);
    uint32_t n = r32(&r);
    if (!r.bad && n > 0 && n < 100000) {
        b->spine = rd_mem_calloc(n, sizeof(sp_t));
        if (!b->spine) {
            r.bad = true;
        }
    } else {
        r.bad = true;
    }
    uint32_t before = 0;
    for (uint32_t i = 0; i < n && !r.bad; i++) {
        sp_t *s = &b->spine[i];
        b->nspine = (int)i + 1;
        s->linear = r8(&r) != 0;
        r8(&r);
        r8(&r);
        r8(&r);
        s->text_size = r32(&r);
        s->nblocks = r32(&r);
        s->idref = rstr(&r);
        s->href = rstr(&r);
        s->before = before;
        if (s->linear) {
            before += s->text_size;
        }
        if (r.bad || (uint64_t)(r.end - r.p) < (uint64_t)s->nblocks * 4u) {
            r.bad = true;
            break;
        }
        s->starts = rd_mem_alloc((s->nblocks ? s->nblocks : 1) * sizeof(uint32_t));
        if (!s->starts) {
            r.bad = true;
            break;
        }
        for (uint32_t k = 0; k < s->nblocks; k++) {
            s->starts[k] = r32(&r);
        }
    }
    uint32_t nt = r32(&r);
    if (!r.bad && nt < 100000) {
        b->toc = rd_mem_calloc(nt ? nt : 1, sizeof(rd_toc_entry_t));
        if (!b->toc) {
            r.bad = true;
        }
    } else {
        r.bad = true;
    }
    for (uint32_t i = 0; i < nt && !r.bad; i++) {
        rd_toc_entry_t *e = &b->toc[i];
        e->spine_index = (int)r32(&r);
        e->block = (int)r32(&r);
        e->level = r8(&r);
        rstr_into(&r, e->title, sizeof(e->title));
        if (e->spine_index < 0 || e->spine_index >= b->nspine) {
            r.bad = true;
        }
        b->ntoc = (int)i + 1;
    }
    b->total = r32(&r);
    if (!r.bad && r.end - r.p > 4) {
        rstr_into(&r, b->lang, sizeof(b->lang));
    }
    free(buf);
    if (r.bad || !b->title || !b->author) {
        rd_book_close(b);
        return NULL;
    }
    return b;
}

const char *rd_book_title(const rd_book_t *b)
{
    return b->title;
}

const char *rd_book_author(const rd_book_t *b)
{
    return b->author;
}

const char *rd_book_language(const rd_book_t *b)
{
    return b->lang;
}

int rd_book_spine_count(const rd_book_t *b)
{
    return b->nspine;
}

uint32_t rd_book_spine_size(const rd_book_t *b, int spine)
{
    if (spine < 0 || spine >= b->nspine || !b->spine[spine].linear) {
        return 0;
    }
    return b->spine[spine].text_size;
}

bool rd_book_spine_linear(const rd_book_t *b, int spine)
{
    return spine >= 0 && spine < b->nspine && b->spine[spine].linear;
}

const char *rd_book_spine_idref(const rd_book_t *b, int spine)
{
    if (spine < 0 || spine >= b->nspine) {
        return "";
    }
    return b->spine[spine].idref;
}

int rd_book_toc(const rd_book_t *b, const rd_toc_entry_t **out)
{
    *out = b->toc;
    return b->ntoc;
}

const char *rd_book_cache_dir(const rd_book_t *b)
{
    return b->dir;
}

const uint32_t *rd_book_block_starts(const rd_book_t *b, int spine, int *n)
{
    if (spine < 0 || spine >= b->nspine) {
        *n = 0;
        return NULL;
    }
    *n = (int)b->spine[spine].nblocks;
    return b->spine[spine].starts;
}

int rd_book_load_chapter(rd_book_t *b, int spine, const rd_block_t **blocks)
{
    *blocks = NULL;
    if (spine < 0 || spine >= b->nspine) {
        return -1;
    }
    if (b->cur.spine != spine) {
        rd_chapter_free(&b->cur);
        if (b->aux.spine == spine) {
            /* already loaded for internal use: hand it over */
            b->cur = b->aux;
            memset(&b->aux, 0, sizeof(b->aux));
            b->aux.spine = -1;
        } else if (rd_chapter_load(b->dir, spine, &b->cur) != 0) {
            return -1;
        }
    }
    *blocks = b->cur.blocks;
    return b->cur.nblocks;
}

const rd_chapter_t *rd_book_chapter(rd_book_t *b, int spine)
{
    if (spine < 0 || spine >= b->nspine) {
        return NULL;
    }
    if (b->cur.spine == spine) {
        return &b->cur;
    }
    if (b->aux.spine != spine) {
        rd_chapter_free(&b->aux);
        if (rd_chapter_load(b->dir, spine, &b->aux) != 0) {
            return NULL;
        }
    }
    return &b->aux;
}

/* ---- positions ------------------------------------------------------------------------------ */

void rd_pos_format(const rd_pos_t *p, char *out, size_t len)
{
    snprintf(out, len, "%d:%d:%lu", p->spine, p->block, (unsigned long)p->offset);
}

bool rd_pos_parse(const char *s, rd_pos_t *out)
{
    if (!s) {
        return false;
    }
    char *e;
    long a = strtol(s, &e, 10);
    if (e == s || *e != ':' || a < 0) {
        return false;
    }
    const char *q = e + 1;
    long bl = strtol(q, &e, 10);
    if (e == q || *e != ':' || bl < 0) {
        return false;
    }
    q = e + 1;
    unsigned long off = strtoul(q, &e, 10);
    if (e == q || *e || *q == '-') {
        return false;
    }
    out->spine = (int)a;
    out->block = (int)bl;
    out->offset = (uint32_t)off;
    return true;
}

double rd_book_progress_of(rd_book_t *b, const rd_pos_t *p)
{
    if (!b->total || p->spine < 0) {
        return 0;
    }
    if (p->spine >= b->nspine) {
        return 1;
    }
    const sp_t *s = &b->spine[p->spine];
    double at = s->before;
    if (s->linear && s->nblocks > 0 && p->block >= 0) {
        uint32_t blk = (uint32_t)p->block < s->nblocks ? (uint32_t)p->block : s->nblocks - 1;
        uint32_t start = s->starts[blk];
        uint32_t end = blk + 1 < s->nblocks ? s->starts[blk + 1] : s->text_size;
        uint32_t off = p->offset < end - start ? p->offset : end - start;
        at += start + off;
    }
    double v = at / b->total;
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* Last block of spine item s whose start is at or before `local`. */
static int block_at(const sp_t *s, uint32_t local)
{
    if (!s->nblocks) {
        return 0;
    }
    uint32_t lo = 0, hi = s->nblocks - 1;
    while (lo < hi) {
        uint32_t mid = (lo + hi + 1) / 2;
        if (s->starts[mid] <= local) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return (int)lo;
}

/* Progress -> text offset in the whole book, rounded: the float round trip of an exact block
 * start must not land one byte early, in the block (or chapter) before. */
static uint64_t text_at(const rd_book_t *b, double progress)
{
    if (progress != progress || progress < 0) {
        progress = 0; /* also NaN */
    }
    if (progress > 1) {
        progress = 1;
    }
    return (uint64_t)(progress * b->total + 0.5);
}

rd_pos_t rd_book_pos_at_progress(rd_book_t *b, double progress)
{
    rd_pos_t p = {0, 0, 0};
    uint64_t target = text_at(b, progress);
    int last = -1;
    for (int i = 0; i < b->nspine; i++) {
        const sp_t *s = &b->spine[i];
        if (!s->linear || !s->text_size) {
            continue;
        }
        last = i;
        if (target < (uint64_t)s->before + s->text_size) {
            p.spine = i;
            p.block = block_at(s, target > s->before ? (uint32_t)(target - s->before) : 0);
            return p;
        }
    }
    if (last >= 0) {
        p.spine = last;
        p.block = b->spine[last].nblocks ? (int)b->spine[last].nblocks - 1 : 0;
    }
    return p;
}

int rd_book_block_at_progress_in(rd_book_t *b, int spine, double progress)
{
    const sp_t *s = &b->spine[spine];
    if (!s->nblocks || !s->linear) {
        return 0;
    }
    uint64_t target = text_at(b, progress);
    if (target <= s->before) {
        return 0;
    }
    if (target - s->before >= s->text_size) {
        return (int)s->nblocks - 1;
    }
    return block_at(s, (uint32_t)(target - s->before));
}
