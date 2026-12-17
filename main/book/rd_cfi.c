/* epub.js CFIs (what the ABS web reader stores as ebookLocation), ported from abs-reader's
 * EbookLocationCodec.kt: the spine step (with its [idref] assertion) and the element path
 * after "!". Character offsets, ranges and side bias are parsed past and dropped: the block is
 * the unit of position across devices, the offset inside it comes from ebookProgress. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "rd_book_internal.h"

#define MAX_STEPS 64

typedef struct {
    int spine_step;
    char spine_id[128];
    int steps[MAX_STEPS]; /* in-document steps (all tokens after the spine step) */
    int nsteps;
} cfi_t;

/* Splits "/6/4[id]!/4/2/1:0" into steps, stopping at the first offset (':', '~', '@'), range
 * comma or second indirection. False on malformed input. */
static bool cfi_parse(const char *cfi, cfi_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!cfi) {
        return false;
    }
    while (isspace((unsigned char)*cfi)) {
        cfi++;
    }
    size_t n = strlen(cfi);
    while (n > 0 && isspace((unsigned char)cfi[n - 1])) {
        n--;
    }
    if (n < 9 || strncmp(cfi, "epubcfi(", 8) != 0 || cfi[n - 1] != ')') {
        return false;
    }
    const char *p = cfi + 8, *end = cfi + n - 1;
    int ntok = 0, indirections = 0;
    bool indirect = false, first_indirect = false;
    while (p < end) {
        char ch = *p;
        if (ch == '!') {
            if (++indirections > 1) {
                break;
            }
            indirect = true;
            p++;
        } else if (ch == '/') {
            p++;
            const char *s = p;
            long step = 0;
            while (p < end && isdigit((unsigned char)*p)) {
                step = step * 10 + (*p - '0');
                p++;
                if (p - s > 9) {
                    return false;
                }
            }
            if (p == s) {
                return false;
            }
            char assertion[128];
            size_t alen = 0;
            bool has_assertion = false;
            if (p < end && *p == '[') {
                has_assertion = true;
                p++;
                bool param = false;
                while (p < end && *p != ']') {
                    if (*p == '^' && p + 1 < end) {
                        p++;
                    } else if (*p == ';') {
                        param = true; /* side-bias parameters: dropped */
                    }
                    if (!param && alen < sizeof(assertion) - 1) {
                        assertion[alen++] = *p;
                    }
                    p++;
                }
                if (p >= end) {
                    return false;
                }
                p++; /* ] */
            }
            assertion[alen] = 0;
            if (ntok == 0) {
                out->spine_step = (int)step; /* must be 6 (the spine) */
                if (step != 6) {
                    return false;
                }
                first_indirect = indirect;
            } else if (ntok == 1) {
                out->spine_step = (int)step;
                if (has_assertion) {
                    snprintf(out->spine_id, sizeof(out->spine_id), "%s", assertion);
                }
            } else if (out->nsteps < MAX_STEPS) {
                out->steps[out->nsteps++] = (int)step;
            }
            ntok++;
            indirect = false;
        } else if (ch == ':' || ch == '~' || ch == '@' || ch == ',') {
            break;
        } else {
            return false;
        }
    }
    if (ntok < 2 || first_indirect) {
        return false;
    }
    return out->spine_step >= 2 && out->spine_step % 2 == 0;
}

static bool idref_ok(const char *s)
{
    if (!*s) {
        return false;
    }
    for (; *s; s++) {
        if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-' && *s != '.') {
            return false;
        }
    }
    return true;
}

void rd_book_cfi_of(rd_book_t *b, const rd_pos_t *p, char *out, size_t len)
{
    int spine = p->spine < 0 ? 0 : p->spine >= rd_book_spine_count(b) ? rd_book_spine_count(b) - 1 : p->spine;
    const char *path = "/4"; /* <body>, as EbookLocationCodec.buildCfi defaults to */
    const rd_chapter_t *ch = rd_book_chapter(b, spine);
    if (ch && ch->nblocks > 0) {
        int blk = p->block < 0 ? 0 : p->block >= ch->nblocks ? ch->nblocks - 1 : p->block;
        if (ch->blocks[blk].cfi_path[0]) {
            path = ch->blocks[blk].cfi_path;
        }
    }
    const char *idref = rd_book_spine_idref(b, spine);
    if (idref_ok(idref)) {
        snprintf(out, len, "epubcfi(/6/%d[%s]!%s)", 2 * (spine + 1), idref, path);
    } else {
        snprintf(out, len, "epubcfi(/6/%d!%s)", 2 * (spine + 1), path);
    }
}

/* Element steps of a block path "/4/2/10". */
static int path_steps(const char *s, int *steps, int cap)
{
    int n = 0;
    while (*s == '/' && n < cap) {
        s++;
        steps[n++] = (int)strtol(s, (char **)&s, 10);
    }
    return n;
}

bool rd_book_pos_of_cfi(rd_book_t *b, const char *cfi, double progress, rd_pos_t *out)
{
    cfi_t c;
    if (!cfi_parse(cfi, &c)) {
        return false;
    }
    int n = rd_book_spine_count(b);
    int spine = -1;
    /* The id assertion wins over the index when it names a spine item (LocatorResolver.kt). */
    if (c.spine_id[0]) {
        for (int i = 0; i < n; i++) {
            if (strcmp(rd_book_spine_idref(b, i), c.spine_id) == 0) {
                spine = i;
                break;
            }
        }
    }
    if (spine < 0) {
        spine = c.spine_step / 2 - 1;
    }
    if (spine < 0 || spine >= n) {
        return false;
    }
    out->spine = spine;
    out->block = 0;
    out->offset = 0;
    const rd_chapter_t *ch = rd_book_chapter(b, spine);
    if (!ch) {
        return false;
    }
    bool have_progress = progress >= 0 && progress <= 1;
    /* element steps only: an odd step is a text node, the target is its parent element */
    int t[MAX_STEPS], nt = 0;
    while (nt < c.nsteps && c.steps[nt] > 0 && c.steps[nt] % 2 == 0) {
        t[nt] = c.steps[nt];
        nt++;
    }
    if (ch->nblocks == 0) {
        return true;
    }
    int contain = -1, contain_len = -1, after = -1, last_before = -1;
    bool body_match = false;
    for (int i = 0; i < ch->nblocks && nt > 0; i++) {
        int bs[MAX_STEPS];
        int nb = path_steps(ch->blocks[i].cfi_path, bs, MAX_STEPS);
        int common = 0;
        while (common < nb && common < nt && bs[common] == t[common]) {
            common++;
        }
        if (common > 0) {
            body_match = true;
        }
        if (common == nb) {
            /* the block's element contains the target (or is it): deepest wins, then first */
            if (nb > contain_len) {
                contain = i;
                contain_len = nb;
            }
        } else if (common == nt || bs[common] > t[common]) {
            /* after the target in document order (or inside it) */
            if (after < 0) {
                after = i;
            }
        } else {
            last_before = i;
        }
    }
    if (nt > 0 && body_match) {
        /* the target holds text itself, else the text that follows it (an empty anchor
         * element, a page-break marker), else the last text before it */
        out->block = contain >= 0 ? contain : after >= 0 ? after : last_before >= 0 ? last_before : 0;
        return true;
    }
    /* no element path, or one from a document structure we don't share: use the progress */
    out->block = have_progress ? rd_book_block_at_progress_in(b, spine, progress) : 0;
    return true;
}
