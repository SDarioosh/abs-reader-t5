/* Dictionary lookups (rd_dict.h): a StarDict dictionary on the card, a sparse index of the
 * .idx and .syn in PSRAM, dictzip chunks inflated with tinfl. Pure C over stdio and dirent. */
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
/* As in rd_zip.c: the inflate state in PSRAM, the read buffer a small internal DMA one. */
#define DALLOC_STATE(n) (heap_caps_malloc((n), MALLOC_CAP_SPIRAM) ?: malloc(n))
#define DALLOC_IO(n) (heap_caps_malloc((n), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) ?: malloc(n))
#else
#define DALLOC_STATE(n) malloc(n)
#define DALLOC_IO(n) malloc(n)
#endif
#include "miniz_tinfl.h"
#include "rd_book_internal.h"
#include "rd_dict.h"

#define PATH_MAX_LEN 192
#define IO_BUF 2048
#define BUILD_BUF 8192
#define MAX_KEY 256          /* longest headword StarDict allows, NUL included */
#define MAX_ENTRY (96u * 1024u) /* most of one entry's data read */
#define MAX_MATCH 8          /* entries of one headword */
#define RDX_MAGIC "RDX1"

typedef struct {
    uint32_t *sp;  /* file offset of entry i * RD_DICT_STRIDE */
    uint32_t nsp, count;
    uint32_t size; /* file size the index was built for */
} sparse_t;

struct rd_dict {
    char base[PATH_MAX_LEN]; /* dir/name, no extension */
    char data_path[PATH_MAX_LEN + 8];
    char name[96];
    uint32_t wordcount;
    bool off64, dz, has_syn, built;
    char types[16]; /* sametypesequence, "" when every entry names its own types */
    sparse_t idx, syn;
    /* dictzip */
    uint32_t dz_chlen, dz_chcnt;
    uint32_t *dz_off; /* dz_chcnt + 1 file offsets */
    uint8_t *dz_buf;  /* the last chunk inflated */
    int dz_cached;
    uint32_t dz_cached_len;
};

/* ---- comparing ---------------------------------------------------------------------------- */

static int ascii_casecmp(const char *a, const char *b)
{
    const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
    for (;; p++, q++) {
        int c1 = *p, c2 = *q;
        if (c1 >= 'A' && c1 <= 'Z') {
            c1 += 32;
        }
        if (c2 >= 'A' && c2 <= 'Z') {
            c2 += 32;
        }
        if (c1 != c2 || !c1) {
            return c1 - c2;
        }
    }
}

int rd_dict_cmp(const char *a, const char *b)
{
    int c = ascii_casecmp(a, b);
    return c ? c : strcmp(a, b);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t le32(const uint8_t *p)
{
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* ---- a buffered reader over .idx / .syn records --------------------------------------------- */

typedef struct {
    FILE *f;
    uint8_t *buf;
    size_t cap, have, pos;
    uint32_t base; /* file offset of buf[0] */
    uint32_t size;
} brd_t;

static bool brd_open(brd_t *r, const char *path, size_t cap, bool internal)
{
    memset(r, 0, sizeof(*r));
    r->f = fopen(path, "rb");
    if (!r->f) {
        return false;
    }
    r->buf = internal ? DALLOC_IO(cap) : rd_mem_alloc(cap);
    if (!r->buf) {
        fclose(r->f);
        r->f = NULL;
        return false;
    }
    r->cap = cap;
    if (fseek(r->f, 0, SEEK_END) == 0) {
        long n = ftell(r->f);
        r->size = n > 0 ? (uint32_t)n : 0;
    }
    fseek(r->f, 0, SEEK_SET);
    return true;
}

static void brd_close(brd_t *r)
{
    if (r->f) {
        fclose(r->f);
    }
    free(r->buf);
    memset(r, 0, sizeof(*r));
}

static void brd_seek(brd_t *r, uint32_t off)
{
    if (off >= r->base && off < r->base + r->have) {
        r->pos = off - r->base;
        return;
    }
    r->base = off;
    r->have = r->pos = 0;
    fseek(r->f, (long)off, SEEK_SET);
}

static uint32_t brd_tell(const brd_t *r)
{
    return r->base + (uint32_t)r->pos;
}

static int brd_getc(brd_t *r)
{
    if (r->pos >= r->have) {
        r->base += (uint32_t)r->have;
        r->have = fread(r->buf, 1, r->cap, r->f);
        r->pos = 0;
        if (!r->have) {
            return -1;
        }
    }
    return r->buf[r->pos++];
}

/* One record: word\0 then tail bytes (8 or 12 for .idx, 4 for .syn). 1 read, 0 at the end of
 * the file, -1 broken. */
static int read_rec(brd_t *r, char word[MAX_KEY], uint8_t *tail, int tail_n)
{
    int n = 0, c;
    while ((c = brd_getc(r)) > 0) {
        if (n >= MAX_KEY - 1) {
            return -1;
        }
        word[n++] = (char)c;
    }
    if (c < 0) {
        return n ? -1 : 0;
    }
    word[n] = 0;
    for (int i = 0; i < tail_n; i++) {
        if ((c = brd_getc(r)) < 0) {
            return -1;
        }
        tail[i] = (uint8_t)c;
    }
    return 1;
}

/* ---- opening -------------------------------------------------------------------------------- */

static bool exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
    }
    return f != NULL;
}

static bool ends_ci(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}

/* The .ifo's key=value lines. */
static int parse_ifo(rd_dict_t *d, const char *path, char *err, size_t err_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        rd_set_err(err, err_len, "can't open the dictionary's .ifo");
        return -1;
    }
    char line[256];
    bool first = true;
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = 0;
        }
        if (first) {
            first = false;
            const char *p = line;
            if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
                p += 3;
            }
            if (strncmp(p, "StarDict's dict ifo file", 24) != 0) {
                fclose(f);
                rd_set_err(err, err_len, "not a StarDict .ifo");
                return -1;
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "bookname")) {
            snprintf(d->name, sizeof d->name, "%s", v);
        } else if (!strcmp(k, "wordcount")) {
            d->wordcount = (uint32_t)strtoul(v, NULL, 10);
        } else if (!strcmp(k, "idxoffsetbits")) {
            d->off64 = atoi(v) == 64;
        } else if (!strcmp(k, "sametypesequence")) {
            snprintf(d->types, sizeof d->types, "%s", v);
        }
    }
    fclose(f);
    return 0;
}

static int idx_tail(const rd_dict_t *d)
{
    return d->off64 ? 12 : 8;
}

static uint32_t fnv_head(const char *path)
{
    uint32_t h = 2166136261u;
    FILE *f = fopen(path, "rb");
    if (!f) {
        return h;
    }
    uint8_t b[256];
    size_t total = 0, n;
    while (total < 4096 && (n = fread(b, 1, sizeof b, f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h = (h ^ b[i]) * 16777619u;
        }
        total += n;
    }
    fclose(f);
    return h;
}

/* One pass over a file: the offset of every RD_DICT_STRIDE-th record. */
static int build_sparse(const char *path, int tail_n, sparse_t *s, char *err, size_t err_len)
{
    brd_t r;
    if (!brd_open(&r, path, BUILD_BUF, false)) {
        rd_set_err(err, err_len, "can't read %s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
        return -1;
    }
    uint32_t cap = 1024, n = 0;
    s->sp = rd_mem_alloc(cap * sizeof(uint32_t));
    if (!s->sp) {
        brd_close(&r);
        rd_set_err(err, err_len, "out of memory");
        return -1;
    }
    char word[MAX_KEY];
    uint8_t tail[12];
    uint32_t count = 0;
    char prev[MAX_KEY] = "";
    int rc;
    for (;;) {
        uint32_t off = brd_tell(&r);
        rc = read_rec(&r, word, tail, tail_n);
        if (rc <= 0) {
            break;
        }
        if (count && ascii_casecmp(prev, word) > 0) {
            rc = -2;
            break;
        }
        snprintf(prev, sizeof prev, "%s", word);
        if (count % RD_DICT_STRIDE == 0) {
            if (n == cap) {
                uint32_t *p = rd_mem_realloc(s->sp, (size_t)cap * 2 * sizeof(uint32_t));
                if (!p) {
                    rc = -3;
                    break;
                }
                s->sp = p;
                cap *= 2;
            }
            s->sp[n++] = off;
        }
        count++;
    }
    s->size = r.size;
    brd_close(&r);
    if (rc < 0) {
        free(s->sp);
        s->sp = NULL;
        rd_set_err(err, err_len, rc == -2 ? "the dictionary's index isn't sorted" :
                                 rc == -3 ? "out of memory" : "the dictionary's index is broken");
        return -1;
    }
    s->nsp = n;
    s->count = count;
    return 0;
}

static void rdx_path(const rd_dict_t *d, char *out, size_t cap)
{
    snprintf(out, cap, "%s.rdx", d->base);
}

static void file_path(const rd_dict_t *d, const char *ext, char *out, size_t cap)
{
    snprintf(out, cap, "%s%s", d->base, ext);
}

static uint32_t file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fclose(f);
    return n > 0 ? (uint32_t)n : 0;
}

/* .rdx: "RDX1", then little-endian u32s: stride, idx size, idx count, syn size, syn count,
 * fnv of the first 4 KB of the .idx, idx sparse count, syn sparse count; then the offsets. */
static bool load_rdx(rd_dict_t *d, uint32_t idx_size, uint32_t syn_size, uint32_t fnv)
{
    char path[PATH_MAX_LEN + 8];
    rdx_path(d, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint8_t h[36];
    bool ok = fread(h, 1, sizeof h, f) == sizeof h && !memcmp(h, RDX_MAGIC, 4) &&
              le32(h + 4) == RD_DICT_STRIDE && le32(h + 8) == idx_size && le32(h + 16) == syn_size &&
              le32(h + 24) == fnv;
    uint32_t icount = le32(h + 12), scount = le32(h + 20), insp = le32(h + 28), snsp = le32(h + 32);
    ok = ok && insp == (icount + RD_DICT_STRIDE - 1) / RD_DICT_STRIDE &&
         snsp == (scount + RD_DICT_STRIDE - 1) / RD_DICT_STRIDE && (syn_size || !scount);
    uint32_t *a = NULL, *b = NULL;
    if (ok) {
        a = rd_mem_alloc((insp ? insp : 1) * sizeof(uint32_t));
        b = rd_mem_alloc((snsp ? snsp : 1) * sizeof(uint32_t));
        ok = a && b;
    }
    uint8_t v[4];
    for (uint32_t i = 0; ok && i < insp; i++) {
        ok = fread(v, 1, 4, f) == 4 && (a[i] = le32(v)) < idx_size && (!i || a[i] > a[i - 1]);
    }
    for (uint32_t i = 0; ok && i < snsp; i++) {
        ok = fread(v, 1, 4, f) == 4 && (b[i] = le32(v)) < syn_size && (!i || b[i] > b[i - 1]);
    }
    fclose(f);
    if (!ok) {
        free(a);
        free(b);
        return false;
    }
    d->idx = (sparse_t){a, insp, icount, idx_size};
    d->syn = (sparse_t){b, snsp, scount, syn_size};
    return true;
}

static void save_rdx(const rd_dict_t *d, uint32_t fnv)
{
    char path[PATH_MAX_LEN + 8];
    rdx_path(d, path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) {
        return; /* a read-only card: built again next time */
    }
    uint8_t h[36];
    memcpy(h, RDX_MAGIC, 4);
    put_le32(h + 4, RD_DICT_STRIDE);
    put_le32(h + 8, d->idx.size);
    put_le32(h + 12, d->idx.count);
    put_le32(h + 16, d->syn.size);
    put_le32(h + 20, d->syn.count);
    put_le32(h + 24, fnv);
    put_le32(h + 28, d->idx.nsp);
    put_le32(h + 32, d->syn.nsp);
    bool ok = fwrite(h, 1, sizeof h, f) == sizeof h;
    uint8_t v[4];
    for (uint32_t i = 0; ok && i < d->idx.nsp; i++) {
        put_le32(v, d->idx.sp[i]);
        ok = fwrite(v, 1, 4, f) == 4;
    }
    for (uint32_t i = 0; ok && i < d->syn.nsp; i++) {
        put_le32(v, d->syn.sp[i]);
        ok = fwrite(v, 1, 4, f) == 4;
    }
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        remove(path);
    }
}

/* The dictzip header: chunk length, count and compressed sizes (gzip FEXTRA "RA"). */
static int open_dz(rd_dict_t *d, char *err, size_t err_len)
{
    FILE *f = fopen(d->data_path, "rb");
    if (!f) {
        rd_set_err(err, err_len, "can't open the dictionary's .dict.dz");
        return -1;
    }
    uint8_t h[12];
    int rc = -1;
    uint8_t *extra = NULL;
    if (fread(h, 1, 10, f) != 10 || h[0] != 0x1f || h[1] != 0x8b || h[2] != 8) {
        goto done;
    }
    const uint8_t flg = h[3];
    if (!(flg & 4) || fread(h, 1, 2, f) != 2) {
        rd_set_err(err, err_len, "the .dict.dz isn't a dictzip file (unzip it to a .dict)");
        goto out;
    }
    const uint32_t xlen = h[0] | (h[1] << 8);
    extra = malloc(xlen ? xlen : 1);
    if (!extra || fread(extra, 1, xlen, f) != xlen) {
        goto done;
    }
    for (uint32_t p = 0; p + 4 <= xlen;) {
        const uint32_t len = extra[p + 2] | (extra[p + 3] << 8);
        if (p + 4 + len > xlen) {
            break;
        }
        if (extra[p] == 'R' && extra[p + 1] == 'A' && len >= 6) {
            const uint8_t *q = extra + p + 4;
            d->dz_chlen = q[2] | (q[3] << 8);
            d->dz_chcnt = q[4] | (q[5] << 8);
            if (!d->dz_chlen || !d->dz_chcnt || len < 6 + 2 * d->dz_chcnt) {
                goto done;
            }
            d->dz_off = rd_mem_alloc((d->dz_chcnt + 1) * sizeof(uint32_t));
            if (!d->dz_off) {
                goto done;
            }
            for (uint32_t i = 0; i < d->dz_chcnt; i++) {
                d->dz_off[i + 1] = q[6 + 2 * i] | (q[7 + 2 * i] << 8); /* sizes for now */
            }
            break;
        }
        p += 4 + len;
    }
    if (!d->dz_off) {
        rd_set_err(err, err_len, "the .dict.dz isn't a dictzip file (unzip it to a .dict)");
        goto out;
    }
    for (int bit = 8; bit <= 16; bit *= 2) { /* FNAME, FCOMMENT */
        if (flg & bit) {
            int c;
            while ((c = fgetc(f)) > 0) {
            }
            if (c < 0) {
                goto done;
            }
        }
    }
    if ((flg & 2) && fread(h, 1, 2, f) != 2) {
        goto done;
    }
    uint32_t off = (uint32_t)ftell(f);
    d->dz_off[0] = off;
    for (uint32_t i = 1; i <= d->dz_chcnt; i++) {
        off += d->dz_off[i];
        d->dz_off[i] = off;
    }
    d->dz_buf = rd_mem_alloc(d->dz_chlen);
    if (!d->dz_buf) {
        rd_set_err(err, err_len, "out of memory");
        goto out;
    }
    d->dz_cached = -1;
    rc = 0;
done:
    if (rc) {
        rd_set_err(err, err_len, "the dictionary's .dict.dz is broken");
    }
out:
    free(extra);
    fclose(f);
    return rc;
}

static int first_ifo(const char *dir, char *out, size_t cap)
{
    DIR *dp = opendir(dir);
    if (!dp) {
        return -1;
    }
    struct dirent *e;
    out[0] = 0;
    while ((e = readdir(dp))) {
        const char *n = e->d_name;
        if (n[0] == '.' || !ends_ci(n, ".ifo") || strlen(n) >= cap) {
            continue; /* also macOS's "._name.ifo" */
        }
        if (!out[0] || strcasecmp(n, out) < 0) {
            snprintf(out, cap, "%s", n);
        }
    }
    closedir(dp);
    return out[0] ? 0 : -1;
}

bool rd_dict_present(const char *dir)
{
    char ifo[96];
    return first_ifo(dir, ifo, sizeof ifo) == 0;
}

bool rd_dict_needs_index(const char *dir)
{
    char ifo[96], path[PATH_MAX_LEN + 8];
    if (first_ifo(dir, ifo, sizeof ifo) != 0) {
        return false; /* no dictionary: open fails at once */
    }
    ifo[strlen(ifo) - 4] = 0;
    if ((size_t)snprintf(path, sizeof path, "%s/%s.rdx", dir, ifo) >= sizeof path) {
        return false;
    }
    return !exists(path);
}

rd_dict_t *rd_dict_open(const char *dir, char *err, size_t err_len)
{
    char ifo[96];
    if (first_ifo(dir, ifo, sizeof ifo) != 0) {
        rd_set_err(err, err_len, "no dictionary");
        return NULL;
    }
    rd_dict_t *d = rd_mem_calloc(1, sizeof(*d));
    if (!d) {
        rd_set_err(err, err_len, "out of memory");
        return NULL;
    }
    char path[PATH_MAX_LEN + 8];
    ifo[strlen(ifo) - 4] = 0;
    if ((size_t)snprintf(d->base, sizeof d->base, "%s/%s", dir, ifo) >= sizeof d->base) {
        rd_set_err(err, err_len, "the dictionary's path is too long");
        goto fail;
    }
    snprintf(d->name, sizeof d->name, "%s", ifo);
    file_path(d, ".ifo", path, sizeof path);
    if (parse_ifo(d, path, err, err_len) != 0) {
        goto fail;
    }
    char idx[PATH_MAX_LEN + 8], syn[PATH_MAX_LEN + 8];
    file_path(d, ".idx", idx, sizeof idx);
    file_path(d, ".syn", syn, sizeof syn);
    if (!exists(idx)) {
        file_path(d, ".idx.gz", path, sizeof path);
        rd_set_err(err, err_len, exists(path) ? "unzip the dictionary's .idx.gz to a .idx" : "the dictionary has no .idx");
        goto fail;
    }
    file_path(d, ".dict.dz", d->data_path, sizeof d->data_path);
    d->dz = exists(d->data_path);
    if (!d->dz) {
        file_path(d, ".dict", d->data_path, sizeof d->data_path);
        if (!exists(d->data_path)) {
            rd_set_err(err, err_len, "the dictionary has no .dict or .dict.dz");
            goto fail;
        }
    }
    if (d->dz && open_dz(d, err, err_len) != 0) {
        goto fail;
    }
    d->has_syn = exists(syn);
    const uint32_t idx_size = file_size(idx), syn_size = d->has_syn ? file_size(syn) : 0;
    const uint32_t fnv = fnv_head(idx);
    if (!load_rdx(d, idx_size, syn_size, fnv)) {
        if (build_sparse(idx, idx_tail(d), &d->idx, err, err_len) != 0 ||
            (d->has_syn && build_sparse(syn, 4, &d->syn, err, err_len) != 0)) {
            goto fail;
        }
        d->built = true;
        save_rdx(d, fnv);
    }
    if (!d->idx.count) {
        rd_set_err(err, err_len, "the dictionary is empty");
        goto fail;
    }
    if (!d->wordcount) {
        d->wordcount = d->idx.count;
    }
    return d;
fail:
    rd_dict_close(d);
    return NULL;
}

void rd_dict_close(rd_dict_t *d)
{
    if (!d) {
        return;
    }
    free(d->idx.sp);
    free(d->syn.sp);
    free(d->dz_off);
    free(d->dz_buf);
    free(d);
}

const char *rd_dict_name(const rd_dict_t *d)
{
    return d ? d->name : "";
}

uint32_t rd_dict_word_count(const rd_dict_t *d)
{
    return d ? d->wordcount : 0;
}

bool rd_dict_index_built(const rd_dict_t *d)
{
    return d && d->built;
}

/* ---- searching ------------------------------------------------------------------------------ */

typedef struct {
    char word[MAX_KEY];
    uint32_t off, size;
} entry_t;

/* The records whose word equals key ignoring ASCII case (a run in StarDict's order). Calls
 * fn for each; n matches, -1 broken. */
typedef bool (*match_fn)(void *ctx, const char *word, const uint8_t *tail);

static int search(brd_t *r, const sparse_t *s, int tail_n, const char *key, match_fn fn, void *ctx)
{
    char word[MAX_KEY];
    uint8_t tail[12];
    /* the last sparse record that sorts before key */
    int lo = 0, hi = (int)s->nsp - 1, start = 0;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        brd_seek(r, s->sp[mid]);
        if (read_rec(r, word, tail, tail_n) != 1) {
            return -1;
        }
        if (ascii_casecmp(word, key) < 0) {
            start = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (!s->nsp) {
        return 0;
    }
    brd_seek(r, s->sp[start]);
    int n = 0;
    for (;;) {
        const int rc = read_rec(r, word, tail, tail_n);
        if (rc <= 0) {
            return rc < 0 ? -1 : n;
        }
        const int c = ascii_casecmp(word, key);
        if (c > 0) {
            return n;
        }
        if (c == 0) {
            n++;
            if (!fn(ctx, word, tail)) {
                return n;
            }
        }
    }
}

typedef struct {
    const rd_dict_t *d;
    entry_t *e;
    int n, max;
} collect_t;

static bool add_entry(collect_t *c, const char *word, uint32_t off, uint32_t size)
{
    for (int i = 0; i < c->n; i++) {
        if (c->e[i].off == off && c->e[i].size == size) {
            return true; /* the same entry twice */
        }
    }
    if (c->n >= c->max) {
        return false;
    }
    entry_t *e = &c->e[c->n++];
    snprintf(e->word, sizeof e->word, "%s", word);
    e->off = off;
    e->size = size;
    return true;
}

static void tail_entry(const rd_dict_t *d, const uint8_t *tail, uint32_t *off, uint32_t *size)
{
    if (d->off64) {
        /* entries past 4 GB can't be read here; the high word is almost always 0 */
        *off = be32(tail) ? UINT32_MAX : be32(tail + 4);
        *size = be32(tail + 8);
    } else {
        *off = be32(tail);
        *size = be32(tail + 4);
    }
}

static bool on_idx(void *ctx, const char *word, const uint8_t *tail)
{
    collect_t *c = ctx;
    uint32_t off, size;
    tail_entry(c->d, tail, &off, &size);
    return off == UINT32_MAX || add_entry(c, word, off, size);
}

typedef struct {
    uint32_t n[MAX_MATCH];
    int count;
} synhits_t;

static bool on_syn(void *ctx, const char *word, const uint8_t *tail)
{
    (void)word;
    synhits_t *h = ctx;
    if (h->count < MAX_MATCH) {
        h->n[h->count++] = be32(tail);
    }
    return h->count < MAX_MATCH;
}

/* The .idx record number i. */
static int idx_record(const rd_dict_t *d, brd_t *r, uint32_t i, entry_t *out)
{
    if (i >= d->idx.count) {
        return -1;
    }
    brd_seek(r, d->idx.sp[i / RD_DICT_STRIDE]);
    uint8_t tail[12];
    for (uint32_t k = i % RD_DICT_STRIDE + 1; k > 0; k--) {
        if (read_rec(r, out->word, tail, idx_tail(d)) != 1) {
            return -1;
        }
    }
    tail_entry(d, tail, &out->off, &out->size);
    return 0;
}

/* Every entry with this headword (exact case first) and every entry the .syn points to from
 * it, added to c. -1 on a read error. */
static int find_key(const rd_dict_t *d, const char *key, collect_t *c, char *err, size_t err_len)
{
    char path[PATH_MAX_LEN + 8];
    file_path(d, ".idx", path, sizeof path);
    brd_t r;
    if (!brd_open(&r, path, IO_BUF, true)) {
        rd_set_err(err, err_len, "can't read the dictionary");
        return -1;
    }
    entry_t *found_e = rd_mem_alloc(MAX_MATCH * sizeof(*found_e)); /* 2 KB: not on the UI task's stack */
    if (!found_e) {
        brd_close(&r);
        rd_set_err(err, err_len, "out of memory");
        return -1;
    }
    collect_t found = {d, found_e, 0, MAX_MATCH};
    int rc = search(&r, &d->idx, idx_tail(d), key, on_idx, &found);
    synhits_t hits = {0};
    if (rc >= 0 && d->has_syn && d->syn.nsp) {
        brd_t s;
        file_path(d, ".syn", path, sizeof path);
        if (brd_open(&s, path, IO_BUF, true)) {
            rc = search(&s, &d->syn, 4, key, on_syn, &hits) < 0 ? -1 : rc;
            brd_close(&s);
        }
    }
    if (rc < 0) {
        free(found_e);
        brd_close(&r);
        rd_set_err(err, err_len, "the dictionary's index is broken");
        return -1;
    }
    for (int pass = 0; pass < 2; pass++) { /* exact case, then the others */
        for (int i = 0; i < found.n; i++) {
            if ((strcmp(found.e[i].word, key) == 0) == (pass == 0)) {
                add_entry(c, found.e[i].word, found.e[i].off, found.e[i].size);
            }
        }
    }
    free(found_e);
    for (int i = 0; i < hits.count; i++) {
        entry_t e;
        if (idx_record(d, &r, hits.n[i], &e) == 0) {
            add_entry(c, e.word, e.off, e.size);
        }
    }
    brd_close(&r);
    return 0;
}

/* ---- reading an entry ----------------------------------------------------------------------- */

static int inflate_chunk(rd_dict_t *d, FILE *f, uint32_t chunk)
{
    if ((int)chunk == d->dz_cached) {
        return 0;
    }
    const uint32_t clen = d->dz_off[chunk + 1] - d->dz_off[chunk];
    uint8_t *in = rd_mem_alloc(clen ? clen : 1);
    tinfl_decompressor *t = DALLOC_STATE(sizeof(*t));
    int rc = -1;
    d->dz_cached = -1;
    if (in && t && fseek(f, (long)d->dz_off[chunk], SEEK_SET) == 0 && fread(in, 1, clen, f) == clen) {
        tinfl_init(t);
        size_t in_n = clen, out_n = d->dz_chlen;
        tinfl_status st = tinfl_decompress(t, in, &in_n, d->dz_buf, d->dz_buf, &out_n,
                                           TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | TINFL_FLAG_HAS_MORE_INPUT);
        /* a chunk ends on a flush, not a final block: all input used is the end of it */
        if (st == TINFL_STATUS_DONE || (st == TINFL_STATUS_NEEDS_MORE_INPUT && in_n == clen)) {
            d->dz_cached = (int)chunk;
            d->dz_cached_len = (uint32_t)out_n;
            rc = 0;
        }
    }
    free(in);
    free(t);
    return rc;
}

/* size bytes of the data at off (dictzip or plain) into buf. */
static int read_data(rd_dict_t *d, uint32_t off, uint32_t size, uint8_t *buf)
{
    FILE *f = fopen(d->data_path, "rb");
    if (!f) {
        return -1;
    }
    int rc = 0;
    if (!d->dz) {
        rc = fseek(f, (long)off, SEEK_SET) == 0 && fread(buf, 1, size, f) == size ? 0 : -1;
    } else {
        uint32_t done = 0;
        while (done < size && rc == 0) {
            const uint64_t at = (uint64_t)off + done;
            const uint32_t chunk = (uint32_t)(at / d->dz_chlen), in_chunk = (uint32_t)(at % d->dz_chlen);
            if (chunk >= d->dz_chcnt || inflate_chunk(d, f, chunk) != 0 || in_chunk >= d->dz_cached_len) {
                rc = -1;
                break;
            }
            uint32_t n = d->dz_cached_len - in_chunk;
            if (n > size - done) {
                n = size - done;
            }
            memcpy(buf + done, d->dz_buf + in_chunk, n);
            done += n;
        }
    }
    fclose(f);
    return rc;
}

/* ---- the text ------------------------------------------------------------------------------- */

typedef struct {
    char *p;
    size_t len, cap; /* cap includes the NUL */
    bool full;
} out_t;

static void put(out_t *o, const char *s, size_t n)
{
    if (o->full) {
        return;
    }
    const size_t limit = o->cap > 4 ? o->cap - 4 : 0; /* text before a "…" */
    if (o->len + n > limit) {
        /* cut at a character, then "…" */
        size_t room = limit > o->len ? limit - o->len : 0;
        if (room > n) {
            room = n;
        }
        while (room && room < n && ((unsigned char)s[room] & 0xC0) == 0x80) {
            room--;
        }
        memcpy(o->p + o->len, s, room);
        o->len += room;
        if (o->len + 4 <= o->cap) {
            memcpy(o->p + o->len, "\xE2\x80\xA6", 3);
            o->len += 3;
        }
        o->p[o->len] = 0;
        o->full = true;
        return;
    }
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = 0;
}

/* For words: what fits, no "…". */
static void put_word(out_t *o, const char *s, size_t n)
{
    if (o->full || o->len + n + 1 > o->cap) {
        o->full = true;
        return;
    }
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = 0;
}

static void putc_(out_t *o, char c)
{
    put(o, &c, 1);
}

/* A newline unless the text is empty or already ends with blank lines. */
static void newline(out_t *o, int max_run)
{
    if (!o->len) {
        return;
    }
    int run = 0;
    for (size_t i = o->len; i > 0 && o->p[i - 1] == '\n'; i--) {
        run++;
    }
    if (run < max_run) {
        /* no trailing space before a line break */
        while (o->len && o->p[o->len - 1] == ' ') {
            o->p[--o->len] = 0;
        }
        putc_(o, '\n');
    }
}

static void put_utf8(out_t *o, uint32_t cp)
{
    char b[4];
    size_t n;
    if (cp < 0x80) {
        b[0] = (char)cp, n = 1;
    } else if (cp < 0x800) {
        b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 0x3F)), n = 2;
    } else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F)), n = 3;
    } else if (cp < 0x110000) {
        b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[3] = (char)(0x80 | (cp & 0x3F)), n = 4;
    } else {
        return;
    }
    put(o, b, n);
}

/* Plain text: kept as it is, \r dropped, runs of blank lines kept to one. */
static void put_plain(out_t *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n && !o->full; i++) {
        if (s[i] == '\r') {
            continue;
        }
        if (s[i] == '\n') {
            newline(o, 2);
        } else {
            putc_(o, s[i]);
        }
    }
}

static bool tag_is(const char *t, size_t n, const char *name)
{
    size_t k = strlen(name);
    return n >= k && strncasecmp(t, name, k) == 0 && (n == k || !isalnum((unsigned char)t[k]));
}

/* Markup (HTML, XDXF, Pango): tags dropped, line-making tags become line breaks, entities
 * decoded, spaces collapsed. raw_newlines: a newline in the source text is a line break
 * (XDXF, Pango) rather than a space (HTML). */
static void put_markup(out_t *o, const char *s, size_t n, bool raw_newlines)
{
    bool skip = false; /* inside <script>/<style> */
    for (size_t i = 0; i < n && !o->full;) {
        char c = s[i];
        if (c == '<') {
            size_t j = i + 1;
            while (j < n && s[j] != '>') {
                j++;
            }
            const char *t = s + i + 1;
            size_t tn = j - i - 1;
            bool close = tn && t[0] == '/';
            if (close) {
                t++, tn--;
            }
            if (tag_is(t, tn, "script") || tag_is(t, tn, "style")) {
                skip = !close;
            } else if (tag_is(t, tn, "br")) {
                newline(o, 2);
            } else if (tag_is(t, tn, "p") || tag_is(t, tn, "div") || tag_is(t, tn, "li") ||
                       tag_is(t, tn, "tr") || tag_is(t, tn, "h1") || tag_is(t, tn, "h2") ||
                       tag_is(t, tn, "h3") || tag_is(t, tn, "h4") || tag_is(t, tn, "blockquote") ||
                       tag_is(t, tn, "def") || tag_is(t, tn, "ex")) {
                newline(o, 1);
                if (!close && tag_is(t, tn, "li")) {
                    put(o, "\xE2\x80\xA2 ", 4); /* • */
                }
            }
            i = j < n ? j + 1 : n;
            continue;
        }
        if (skip) {
            i++;
            continue;
        }
        if (c == '&') {
            size_t j = i + 1;
            while (j < n && j - i < 12 && s[j] != ';' && s[j] != '<' && s[j] != ' ') {
                j++;
            }
            if (j < n && s[j] == ';') {
                const char *e = s + i + 1;
                size_t en = j - i - 1;
                uint32_t cp = 0;
                if (en > 1 && e[0] == '#') {
                    cp = (uint32_t)strtoul((e[1] == 'x' || e[1] == 'X') ? e + 2 : e + 1, NULL,
                                           (e[1] == 'x' || e[1] == 'X') ? 16 : 10);
                } else {
                    static const struct {
                        const char *n;
                        uint32_t cp;
                    } ents[] = {{"lt", '<'},      {"gt", '>'},      {"amp", '&'},     {"quot", '"'},
                                {"apos", '\''},   {"nbsp", ' '},    {"mdash", 0x2014}, {"ndash", 0x2013},
                                {"hellip", 0x2026}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C},
                                {"rdquo", 0x201D}, {"middot", 0xB7}, {"deg", 0xB0}};
                    for (size_t k = 0; k < sizeof ents / sizeof ents[0]; k++) {
                        if (strlen(ents[k].n) == en && !strncmp(ents[k].n, e, en)) {
                            cp = ents[k].cp;
                        }
                    }
                }
                if (cp) {
                    if (cp == ' ' && (!o->len || o->p[o->len - 1] == ' ' || o->p[o->len - 1] == '\n')) {
                        /* a space only between words */
                    } else {
                        put_utf8(o, cp);
                    }
                    i = j + 1;
                    continue;
                }
            }
        }
        if (c == '\r') {
            i++;
            continue;
        }
        if (c == '\n' && raw_newlines) {
            newline(o, 2);
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n') {
            if (o->len && o->p[o->len - 1] != ' ' && o->p[o->len - 1] != '\n') {
                putc_(o, ' ');
            }
            i++;
            continue;
        }
        putc_(o, c);
        i++;
    }
}

static void put_field(out_t *o, char type, const char *s, size_t n)
{
    switch (type) {
    case 'm':
    case 'l':
    case 'y':
        put_plain(o, s, n);
        break;
    case 't': /* phonetic */
        put(o, "/", 1);
        put_plain(o, s, n);
        put(o, "/", 1);
        break;
    case 'h':
    case 'w':
        put_markup(o, s, n, false);
        break;
    case 'g':
    case 'x':
    case 'k':
        put_markup(o, s, n, true);
        break;
    default:
        return; /* pictures, sounds, resources */
    }
    newline(o, 1);
}

/* An entry's data, by its types (rd_dict.h on StarDict's two layouts). */
static void put_entry(const rd_dict_t *d, out_t *o, const uint8_t *data, uint32_t size)
{
    const char *p = (const char *)data;
    size_t left = size;
    const char *seq = d->types;
    for (size_t k = 0; left && !o->full; k++) {
        char type;
        if (*seq) {
            type = seq[k];
            if (!type) {
                break;
            }
        } else {
            type = *p++;
            left--;
        }
        const bool last = *seq && !seq[k + 1];
        size_t n;
        if (isupper((unsigned char)type)) {
            if (last) {
                n = left;
            } else {
                if (left < 4) {
                    break;
                }
                n = be32((const uint8_t *)p);
                p += 4, left -= 4;
                if (n > left) {
                    n = left;
                }
            }
            put_field(o, type, p, n); /* skipped: binary */
            p += n, left -= n;
            continue;
        }
        if (last) {
            n = left;
            while (n && !p[n - 1]) {
                n--;
            }
        } else {
            n = 0;
            while (n < left && p[n]) {
                n++;
            }
        }
        put_field(o, type, p, n);
        const size_t used = n < left ? n + 1 : n;
        p += used, left -= used;
        if (last) {
            break;
        }
    }
}

/* ---- looking up ----------------------------------------------------------------------------- */

static void out_trim(out_t *o)
{
    while (o->len && (o->p[o->len - 1] == '\n' || o->p[o->len - 1] == ' ') && !o->full) {
        o->p[--o->len] = 0;
    }
}

/* The text of entries e[from..to), each one's data read in turn. */
static int put_entries(rd_dict_t *d, out_t *o, const entry_t *e, int from, int to, char *err, size_t err_len)
{
    for (int i = from; i < to && !o->full; i++) {
        uint32_t size = e[i].size > MAX_ENTRY ? MAX_ENTRY : e[i].size;
        uint8_t *buf = rd_mem_alloc(size ? size : 1);
        if (!buf) {
            rd_set_err(err, err_len, "out of memory");
            return -1;
        }
        if (read_data(d, e[i].off, size, buf) != 0) {
            free(buf);
            rd_set_err(err, err_len, "can't read the dictionary's definitions");
            return -1;
        }
        if (i > from) {
            newline(o, 2);
        }
        put_entry(d, o, buf, size);
        free(buf);
    }
    return 0;
}

/* The headword, cut at a character if it's longer than the field. */
static void set_head(rd_dict_result_t *out, const char *w)
{
    size_t n = strlen(w);
    if (n >= sizeof out->head) {
        n = sizeof out->head - 1;
        while (n && ((unsigned char)w[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out->head, w, n);
    out->head[n] = 0;
}

static void result_init(rd_dict_result_t *out, char *text, size_t cap)
{
    memset(out, 0, sizeof(*out));
    out->text = text;
    if (cap) {
        text[0] = 0;
    }
}

int rd_dict_lookup_exact(rd_dict_t *d, const char *key, char *text, size_t text_cap, rd_dict_result_t *out,
                         char *err, size_t err_len)
{
    result_init(out, text, text_cap);
    if (!d || !key[0] || text_cap < 8) {
        return 0;
    }
    entry_t e[MAX_MATCH];
    collect_t c = {d, e, 0, MAX_MATCH};
    if (find_key(d, key, &c, err, err_len) != 0) {
        return -1;
    }
    if (!c.n) {
        return 0;
    }
    out_t o = {text, 0, text_cap, false};
    set_head(out, e[0].word);
    if (put_entries(d, &o, e, 0, c.n, err, err_len) != 0) {
        return -1;
    }
    out_trim(&o);
    out->len = o.len;
    out->cut = o.full;
    return 1;
}

/* rd_dict_lookup's tables (about 5.8 KB): from the heap, as the SD card driver below it needs
 * the rest of the UI task's 12 KB stack. */
typedef struct {
    char cand[RD_DICT_MAX_CANDIDATES][RD_DICT_WORD_MAX];
    entry_t e[MAX_MATCH], sorted[MAX_MATCH];
} lookup_t;

static int lookup(rd_dict_t *d, const char *word, char *text, size_t text_cap, rd_dict_result_t *out,
                  char *err, size_t err_len, lookup_t *w)
{
    char clean[RD_DICT_WORD_MAX];
    rd_dict_clean_word(word, strlen(word), clean, sizeof clean);
    char(*cand)[RD_DICT_WORD_MAX] = w->cand;
    int own = 0;
    const int nc = rd_dict_candidates(clean, cand, RD_DICT_MAX_CANDIDATES, &own);
    entry_t *e = w->e;
    collect_t c = {d, e, 0, MAX_MATCH};
    /* the first entry of each headword found, in order */
    int head_at[RD_DICT_MAX_HEADS], heads = 0;
    for (int i = 0; i < nc && heads < RD_DICT_MAX_HEADS && c.n < MAX_MATCH; i++) {
        if (heads && i >= own) {
            break; /* the word itself, or the first inflection undone that's in the dictionary */
        }
        const int before = c.n;
        if (find_key(d, cand[i], &c, err, err_len) != 0) {
            return -1;
        }
        for (int k = before; k < c.n; k++) {
            bool seen = false;
            for (int h = 0; h < heads && !seen; h++) {
                seen = ascii_casecmp(e[head_at[h]].word, e[k].word) == 0;
            }
            if (!seen) {
                if (heads == RD_DICT_MAX_HEADS) {
                    c.n = k; /* a fourth headword: left out */
                    break;
                }
                head_at[heads++] = k;
            }
        }
    }
    if (!heads) {
        return 0;
    }
    /* the entries in groups, one per headword (its entries in the order found) */
    entry_t *sorted = w->sorted;
    int ns = 0, bounds[RD_DICT_MAX_HEADS + 1];
    for (int h = 0; h < heads; h++) {
        bounds[h] = ns;
        for (int k = 0; k < c.n; k++) {
            int g = 0;
            while (g < heads && ascii_casecmp(e[k].word, e[head_at[g]].word) != 0) {
                g++;
            }
            if (g == h) {
                sorted[ns++] = e[k];
            }
        }
    }
    bounds[heads] = ns;
    out_t o = {text, 0, text_cap, false};
    set_head(out, sorted[0].word);
    for (int h = 0; h < heads && !o.full; h++) {
        if (h) {
            newline(&o, 1);
            newline(&o, 2);
            put(&o, sorted[bounds[h]].word, strlen(sorted[bounds[h]].word));
            newline(&o, 1);
        }
        if (put_entries(d, &o, sorted, bounds[h], bounds[h + 1], err, err_len) != 0) {
            return -1;
        }
        out_trim(&o);
    }
    out->len = o.len;
    out->cut = o.full;
    return 1;
}

int rd_dict_lookup(rd_dict_t *d, const char *word, char *text, size_t text_cap, rd_dict_result_t *out,
                   char *err, size_t err_len)
{
    result_init(out, text, text_cap);
    if (!d || text_cap < 8) {
        return 0;
    }
    lookup_t *w = rd_mem_alloc(sizeof(*w));
    if (!w) {
        rd_set_err(err, err_len, "out of memory");
        return -1;
    }
    const int rc = lookup(d, word, text, text_cap, out, err, err_len, w);
    free(w);
    return rc;
}

/* ---- words ---------------------------------------------------------------------------------- */

static uint32_t utf8_next(const unsigned char *s, size_t len, size_t *i)
{
    const unsigned char c = s[*i];
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (*i + n > len) {
        n = 1;
    }
    uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
    for (int k = 1; k < n; k++) {
        cp = (cp << 6) | (s[*i + k] & 0x3F);
    }
    *i += n;
    return cp;
}

void rd_dict_clean_word(const char *in, size_t len, char *out, size_t cap)
{
    if (!cap) {
        return;
    }
    out_t o = {out, 0, cap, false};
    out[0] = 0;
    const unsigned char *s = (const unsigned char *)in;
    for (size_t i = 0; i < len && !o.full;) {
        const size_t at = i;
        const uint32_t cp = utf8_next(s, len, &i);
        switch (cp) {
        case 0x2019:
        case 0x2018:
        case 0x02BC:
        case 0x2032:
            put_word(&o, "'", 1);
            break;
        case 0x2010:
        case 0x2011:
            put_word(&o, "-", 1); /* the hyphens rd_layout_word_at joins a compound across */
            break;
        case 0x00AD:
        case 0x200B:
        case 0x200C:
        case 0x200D:
        case 0x2060:
        case 0xFEFF:
            break;
        case 0xFB00:
            put_word(&o, "ff", 2);
            break;
        case 0xFB01:
            put_word(&o, "fi", 2);
            break;
        case 0xFB02:
            put_word(&o, "fl", 2);
            break;
        case 0xFB03:
            put_word(&o, "ffi", 3);
            break;
        case 0xFB04:
            put_word(&o, "ffl", 3);
            break;
        default:
            put_word(&o, in + at, i - at);
        }
    }
    size_t a = 0, b = o.len;
    while (a < b && (out[a] == '\'' || out[a] == '.')) {
        a++;
    }
    while (b > a && (out[b - 1] == '\'' || out[b - 1] == '.')) {
        b--;
    }
    memmove(out, out + a, b - a);
    out[b - a] = 0;
}

/* The small letter of a capital that is two bytes in UTF-8 and stays two: Latin-1, Latin
 * Extended-A (Ł, Ő, Œ ...), Greek and Cyrillic; cp itself for anything else. last: cp ends
 * the word (Greek's final sigma). */
static uint32_t lower_cp(uint32_t cp, bool last)
{
    if (cp == 0x3A3) {
        return last ? 0x3C2 : 0x3C3; /* Σ: ς or σ */
    }
    if ((cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) || (cp >= 0x391 && cp <= 0x3AB && cp != 0x3A2) ||
        (cp >= 0x410 && cp <= 0x42F)) {
        return cp + 0x20;
    }
    if (cp >= 0x400 && cp <= 0x40F) {
        return cp + 0x50; /* Ѐ..Џ (Ё) */
    }
    if (cp >= 0x100 && cp <= 0x17F) {
        if (cp == 0x130 || cp == 0x138 || cp == 0x149 || cp == 0x17F) {
            return cp; /* İ (whose small letter is one byte), ĸ, ŉ, ſ */
        }
        if (cp == 0x178) {
            return 0xFF; /* Ÿ */
        }
        if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17E)) {
            return (cp & 1) ? cp + 1 : cp; /* capitals on odd code points */
        }
        return (cp & 1) ? cp : cp + 1;
    }
    switch (cp) { /* Greek capitals with tonos */
    case 0x386:
        return 0x3AC;
    case 0x388:
    case 0x389:
    case 0x38A:
        return cp + 0x25;
    case 0x38C:
        return 0x3CC;
    case 0x38E:
    case 0x38F:
        return cp + 0x3F;
    default:
        return cp;
    }
}

/* in in small letters, the same length in bytes (rd_dict_candidates cuts a possessive from
 * the word as written by the lowered one's length). */
static void lower(const char *in, char *out, size_t cap)
{
    const unsigned char *s = (const unsigned char *)in;
    const size_t len = strlen(in);
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        const size_t at = i;
        const uint32_t cp = utf8_next(s, len, &i);
        const size_t k = i - at;
        if (n + k >= cap) {
            break;
        }
        if (cp >= 'A' && cp <= 'Z') {
            out[n++] = (char)(cp + 32);
            continue;
        }
        const uint32_t lc = k == 2 ? lower_cp(cp, i == len) : cp;
        if (lc != cp && lc >= 0x80 && lc < 0x800) {
            out[n++] = (char)(0xC0 | lc >> 6);
            out[n++] = (char)(0x80 | (lc & 0x3F));
            continue;
        }
        memcpy(out + n, in + at, k);
        n += k;
    }
    out[n] = 0;
}

static int add_cand(char out[][RD_DICT_WORD_MAX], int n, int max, const char *s, size_t len, size_t min)
{
    if (n >= max || len < min || len >= RD_DICT_WORD_MAX) {
        return n;
    }
    for (int i = 0; i < n; i++) {
        if (strlen(out[i]) == len && !memcmp(out[i], s, len)) {
            return n;
        }
    }
    memcpy(out[n], s, len);
    out[n][len] = 0;
    return n + 1;
}

static bool is_vowel(char c)
{
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

static bool ends(const char *s, size_t n, const char *suf)
{
    size_t k = strlen(suf);
    return n > k && !memcmp(s + n - k, suf, k);
}

/* æ and œ spelt out (ae, oe), as English dictionaries have them: "encyclopædia", "œuvre". The
 * same length in bytes. */
static void spell_ligatures(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (size_t i = 0; in[i] && n + 1 < cap; i++) {
        const unsigned char c = (unsigned char)in[i], c2 = (unsigned char)in[i + 1];
        const char *rep = c == 0xC3 && c2 == 0xA6   ? "ae"
                          : c == 0xC3 && c2 == 0x86 ? "Ae"
                          : c == 0xC5 && c2 == 0x93 ? "oe"
                          : c == 0xC5 && c2 == 0x92 ? "Oe"
                                                    : NULL;
        if (rep && n + 2 < cap) {
            out[n++] = rep[0];
            out[n++] = rep[1];
            i++;
            continue;
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
}

/* Inflections of base undone: WordNet's morphy rules (noun, verb, adjective; a stem + e before
 * the bare stem: finest -> fine, not fin), then a few more. */
static int undo_inflections(const char *base, size_t bl, char out[][RD_DICT_WORD_MAX], int n, int max)
{
    static const char *const rules[][2] = {
        {"s", ""},     {"ses", "s"},  {"xes", "x"},  {"zes", "z"},  {"ches", "ch"}, {"shes", "sh"},
        {"men", "man"}, {"ies", "y"},  {"es", "e"},   {"es", ""},   {"ed", "e"},    {"ed", ""},
        {"ing", "e"},  {"ing", ""},   {"er", "e"},   {"er", ""},   {"est", "e"},   {"est", ""},
        {"ied", "y"},  {"ier", "y"},  {"iest", "y"}, {"ily", "y"}, {"ly", ""},     {"ves", "f"},
        {"ves", "fe"},
    };
    char buf[RD_DICT_WORD_MAX];
    for (size_t r = 0; r < sizeof rules / sizeof rules[0]; r++) {
        const char *suf = rules[r][0], *rep = rules[r][1];
        const size_t sl = strlen(suf), rl = strlen(rep);
        if (!ends(base, bl, suf) || bl - sl < 2) {
            continue;
        }
        if (!strcmp(suf, "s") && bl >= 2 && (base[bl - 2] == 's' || base[bl - 2] == '\'')) {
            continue; /* "glass" isn't "glas" + s */
        }
        const size_t stem = bl - sl;
        memcpy(buf, base, stem);
        memcpy(buf + stem, rep, rl);
        n = add_cand(out, n, max, buf, stem + rl, 2);
        /* a doubled consonant: running -> run, stopped -> stop, bigger -> big */
        if (!rl && (!strcmp(suf, "ing") || !strcmp(suf, "ed") || !strcmp(suf, "er") || !strcmp(suf, "est")) &&
            stem >= 3 && base[stem - 1] == base[stem - 2] && !is_vowel(base[stem - 1]) &&
            isalpha((unsigned char)base[stem - 1])) {
            n = add_cand(out, n, max, base, stem - 1, 2);
        }
    }
    return n;
}

int rd_dict_candidates(const char *word, char out[][RD_DICT_WORD_MAX], int max, int *own)
{
    int n = 0;
    char low[RD_DICT_WORD_MAX];
    lower(word, low, sizeof low);
    const size_t wl = strlen(word), ll = strlen(low);
    n = add_cand(out, n, max, word, wl, 1);
    n = add_cand(out, n, max, low, ll, 1);
    /* a possessive: John's, James' */
    char base[RD_DICT_WORD_MAX];
    snprintf(base, sizeof base, "%s", low);
    size_t bl = ll;
    if (bl > 2 && !strcmp(base + bl - 2, "'s")) {
        bl -= 2;
        n = add_cand(out, n, max, word, wl - 2, 1);
    } else if (bl > 2 && base[bl - 1] == '\'' && base[bl - 2] == 's') {
        bl -= 1;
        n = add_cand(out, n, max, word, wl - 1, 1);
    }
    base[bl] = 0;
    n = add_cand(out, n, max, base, bl, 1);
    /* other spellings of the base (the lookup ignores ASCII case, so the base is enough): æ
     * and œ spelt out, then a hyphenated compound as the dictionary may have it, open
     * ("ice-cream" -> ice cream) */
    char forms[3][RD_DICT_WORD_MAX];
    int nf = 0;
    snprintf(forms[nf++], RD_DICT_WORD_MAX, "%s", base);
    spell_ligatures(base, forms[nf], RD_DICT_WORD_MAX);
    nf += strcmp(forms[nf], base) != 0;
    if (strchr(forms[nf - 1], '-')) {
        memcpy(forms[nf], forms[nf - 1], bl + 1);
        for (char *p = forms[nf]; (p = strchr(p, '-')) != NULL;) {
            *p = ' ';
        }
        nf++;
    }
    for (int i = 1; i < nf; i++) {
        n = add_cand(out, n, max, forms[i], bl, 1);
    }
    if (own) {
        *own = n;
    }
    for (int i = 0; i < nf; i++) {
        n = undo_inflections(forms[i], bl, out, n, max);
    }
    return n;
}
