/* EPUB -> cache converter: container.xml -> OPF (metadata, manifest, spine) -> TOC (EPUB3 nav
 * or EPUB2 NCX) -> one chapter file per spine item -> book.idx (written last, so a conversion
 * that stopped half way leaves no book.idx and rd_book_cache_ok() says so).
 *
 * book.idx:
 *   "RDBX" u32 version  str title  str author  u32 nspine
 *   nspine x { u8 linear, u8 0, u16 0, u32 text_size, u32 nblocks, str idref, str href,
 *              nblocks x u32 block_start (text offset of each block in the chapter) }
 *   u32 ntoc  ntoc x { u32 spine, u32 block, u8 level, str title }
 *   u32 total_text  str language (dc:language, may be "")  "END!"
 * (str = u16 length + UTF-8 bytes) */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "rd_book_internal.h"

typedef struct {
    char *id, *path, *media_type, *properties;
} item_t;

typedef struct {
    char *idref;
    int item; /* manifest index or -1 */
    bool linear;
    uint32_t text_size, nblocks;
    uint32_t *block_starts;
} spine_t;

typedef struct {
    char title[160];
    char *path, *frag;
    uint8_t level;
    int spine, block;
} toc_t;

typedef struct {
    char *path;         /* resolved path in the zip */
    int32_t image;      /* id, RD_IMG_NONE (couldn't decode) or RD_IMG_HIDDEN */
    uint16_t w, h;
} pic_t;

typedef struct {
    rd_zip_t zip;
    char opf_path[256];
    char title[256], author[256];
    char lang[16];       /* dc:language, for hyphenation */
    item_t *items;
    int nitems, cap_items;
    spine_t *spine;
    int nspine, cap_spine;
    char toc_id[128];
    toc_t *toc;
    int ntoc, cap_toc;
    char *err;
    size_t err_len;
    rd_book_progress_fn progress; /* asked inside long chapters too, for a cancel */
    void *progress_arg;
    int cur_spine;
    int nbad;            /* chapters that couldn't be read (corrupt, too big): left empty */
    char bad_err[96];    /* the first such chapter's reason */
    pic_t *pics;         /* every picture address seen, once (the same one in two chapters is
                          * decoded once) */
    int npics, cap_pics;
    int next_pic;        /* the next picture id */
} conv_t;

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = rd_mem_alloc(n);
    if (d) {
        memcpy(d, s, n);
    }
    return d;
}

static bool grow(void **p, int *cap, int need, size_t elem)
{
    if (need <= *cap) {
        return true;
    }
    int n = *cap ? *cap * 2 : 16;
    while (n < need) {
        n *= 2;
    }
    void *q = rd_mem_realloc(*p, (size_t)n * elem);
    if (!q) {
        return false;
    }
    *p = q;
    *cap = n;
    return true;
}

/* ---- paths ----------------------------------------------------------------------------------- */

static int hexv(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/* base_file's directory + href (percent-decoded, "." and ".." resolved) -> out; the fragment
 * (after '#') goes to frag. */
static void resolve(const char *base_file, const char *href, char *out, size_t cap, char *frag, size_t fcap)
{
    char rel[512];
    size_t n = 0;
    if (frag && fcap) {
        frag[0] = 0;
    }
    const char *h = href;
    while (*h && *h != '#' && *h != '?' && n < sizeof(rel) - 1) {
        if (*h == '%' && hexv(h[1]) >= 0 && hexv(h[2]) >= 0) {
            rel[n++] = (char)(hexv(h[1]) * 16 + hexv(h[2]));
            h += 3;
        } else {
            rel[n++] = *h++;
        }
    }
    rel[n] = 0;
    const char *hash = strchr(href, '#');
    if (hash && frag && fcap) {
        /* percent-decoded like the path: "#caf%C3%A9" is the element with id="café" */
        size_t k = 0;
        for (const char *f = hash + 1; *f && k < fcap - 1;) {
            if (*f == '%' && hexv(f[1]) >= 0 && hexv(f[2]) >= 0) {
                frag[k++] = (char)(hexv(f[1]) * 16 + hexv(f[2]));
                f += 3;
            } else {
                frag[k++] = *f++;
            }
        }
        frag[k] = 0;
    }
    char joined[768];
    if (rel[0] == '/') {
        snprintf(joined, sizeof(joined), "%s", rel + 1);
    } else {
        const char *slash = strrchr(base_file, '/');
        int dlen = slash ? (int)(slash - base_file + 1) : 0;
        snprintf(joined, sizeof(joined), "%.*s%s", dlen, base_file, rel);
    }
    /* normalise segment by segment */
    size_t o = 0;
    out[0] = 0;
    char *save = NULL;
    for (char *seg = strtok_r(joined, "/", &save); seg; seg = strtok_r(NULL, "/", &save)) {
        if (strcmp(seg, ".") == 0) {
            continue;
        }
        if (strcmp(seg, "..") == 0) {
            while (o > 0 && out[o - 1] != '/') {
                o--;
            }
            if (o > 0) {
                o--;
            }
            out[o] = 0;
            continue;
        }
        size_t sl = strlen(seg);
        if (o + sl + 2 > cap) {
            break;
        }
        if (o > 0) {
            out[o++] = '/';
        }
        memcpy(out + o, seg, sl);
        o += sl;
        out[o] = 0;
    }
}

static char *read_entry(conv_t *c, const char *path, size_t *len)
{
    int idx = rd_zip_find(&c->zip, path);
    if (idx < 0) {
        return NULL;
    }
    return rd_zip_read(&c->zip, idx, RD_MAX_DOC_BYTES, len, c->err, c->err_len);
}

/* ---- DRM ------------------------------------------------------------------------------------- */

static bool is_font_path(const char *uri)
{
    const char *dot = strrchr(uri, '.');
    return dot && (strcasecmp(dot, ".ttf") == 0 || strcasecmp(dot, ".otf") == 0 ||
                   strcasecmp(dot, ".woff") == 0 || strcasecmp(dot, ".woff2") == 0);
}

/* Font obfuscation (IDPF/Adobe) is not DRM; anything else encrypted is. */
static bool has_drm(conv_t *c)
{
    if (rd_zip_find(&c->zip, "META-INF/sinf.xml") >= 0) {
        return true; /* Apple FairPlay */
    }
    size_t len;
    char *xml = read_entry(c, "META-INF/encryption.xml", &len);
    if (!xml) {
        return false;
    }
    bool drm = false;
    rd_xml_t x;
    rd_xml_init(&x, xml, len);
    char v[512];
    for (rd_xml_tok_t t; (t = rd_xml_next(&x)) != RX_EOF;) {
        if (t != RX_START && t != RX_EMPTY) {
            continue;
        }
        if (rd_xml_is(&x, "EncryptionMethod") && rd_xml_attr(&x, "Algorithm", v, sizeof(v))) {
            if (strcmp(v, "http://www.idpf.org/2008/embedding") != 0 &&
                strcmp(v, "http://ns.adobe.com/pdf/enc#RC") != 0) {
                drm = true;
            }
        } else if (rd_xml_is(&x, "CipherReference") && rd_xml_attr(&x, "URI", v, sizeof(v))) {
            if (!is_font_path(v)) {
                drm = true;
            }
        }
    }
    free(xml);
    return drm;
}

/* ---- OPF ------------------------------------------------------------------------------------- */

static bool find_opf(conv_t *c)
{
    size_t len;
    char *xml = read_entry(c, "META-INF/container.xml", &len);
    if (xml) {
        rd_xml_t x;
        rd_xml_init(&x, xml, len);
        char path[256], mt[128];
        for (rd_xml_tok_t t; (t = rd_xml_next(&x)) != RX_EOF;) {
            if ((t == RX_START || t == RX_EMPTY) && rd_xml_is(&x, "rootfile") &&
                rd_xml_attr(&x, "full-path", path, sizeof(path)) && path[0]) {
                if (!rd_xml_attr(&x, "media-type", mt, sizeof(mt)) || !mt[0] ||
                    strcmp(mt, "application/oebps-package+xml") == 0) {
                    char frag[8];
                    resolve("", path, c->opf_path, sizeof(c->opf_path), frag, sizeof(frag));
                    break;
                }
            }
        }
        free(xml);
    }
    if (!c->opf_path[0] || rd_zip_find(&c->zip, c->opf_path) < 0) {
        /* no or broken container.xml: the first .opf in the zip */
        for (int i = 0; i < c->zip.count; i++) {
            const char *n = c->zip.entries[i].name;
            size_t l = strlen(n);
            if (l > 4 && strcasecmp(n + l - 4, ".opf") == 0) {
                snprintf(c->opf_path, sizeof(c->opf_path), "%s", n);
                return true;
            }
        }
        return false;
    }
    return true;
}

static int find_item(const conv_t *c, const char *id)
{
    for (int i = 0; i < c->nitems; i++) {
        if (strcmp(c->items[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

static int parse_opf(conv_t *c)
{
    size_t len;
    char *xml = read_entry(c, c->opf_path, &len);
    if (!xml) {
        rd_set_err(c->err, c->err_len, "not an EPUB (no package file)");
        return -1;
    }
    rd_xml_t x;
    rd_xml_init(&x, xml, len);
    char id[256], href[512], mt[128], props[256], path[512], text[256];
    int ncreators = 0;
    bool in_metadata = false;
    for (rd_xml_tok_t t; (t = rd_xml_next(&x)) != RX_EOF;) {
        if (t == RX_END && rd_xml_is(&x, "metadata")) {
            in_metadata = false;
            continue;
        }
        if (t != RX_START && t != RX_EMPTY) {
            continue;
        }
        if (rd_xml_is(&x, "metadata")) {
            in_metadata = t == RX_START;
        } else if (in_metadata && t == RX_START && rd_xml_is(&x, "title")) {
            rd_xml_inner_text(&x, text, sizeof(text));
            if (!c->title[0]) {
                snprintf(c->title, sizeof(c->title), "%s", text);
            }
        } else if (in_metadata && t == RX_START && rd_xml_is(&x, "language")) {
            rd_xml_inner_text(&x, text, sizeof(text));
            if (!c->lang[0]) {
                snprintf(c->lang, sizeof(c->lang), "%.15s", text); /* "en-US"; longer tags are rare */
            }
        } else if (in_metadata && t == RX_START && rd_xml_is(&x, "creator")) {
            rd_xml_inner_text(&x, text, sizeof(text));
            if (text[0] && ncreators < 3) {
                size_t l = strlen(c->author);
                snprintf(c->author + l, sizeof(c->author) - l, "%s%s", ncreators ? ", " : "", text);
                ncreators++;
            }
        } else if (rd_xml_is(&x, "item")) {
            if (!rd_xml_attr(&x, "id", id, sizeof(id)) || !rd_xml_attr(&x, "href", href, sizeof(href))) {
                continue;
            }
            if (!rd_xml_attr(&x, "media-type", mt, sizeof(mt))) {
                mt[0] = 0;
            }
            if (!rd_xml_attr(&x, "properties", props, sizeof(props))) {
                props[0] = 0;
            }
            resolve(c->opf_path, href, path, sizeof(path), NULL, 0);
            if (!grow((void **)&c->items, &c->cap_items, c->nitems + 1, sizeof(item_t))) {
                goto oom;
            }
            item_t *it = &c->items[c->nitems];
            it->id = dupstr(id);
            it->path = dupstr(path);
            it->media_type = dupstr(mt);
            it->properties = dupstr(props);
            if (!it->id || !it->path || !it->media_type || !it->properties) {
                free(it->id);
                free(it->path);
                free(it->media_type);
                free(it->properties);
                goto oom;
            }
            c->nitems++;
        } else if (rd_xml_is(&x, "spine")) {
            if (!rd_xml_attr(&x, "toc", c->toc_id, sizeof(c->toc_id))) {
                c->toc_id[0] = 0;
            }
        } else if (rd_xml_is(&x, "itemref")) {
            if (!rd_xml_attr(&x, "idref", id, sizeof(id))) {
                id[0] = 0;
            }
            char lin[16];
            bool linear = !(rd_xml_attr(&x, "linear", lin, sizeof(lin)) && strcasecmp(lin, "no") == 0);
            if (!grow((void **)&c->spine, &c->cap_spine, c->nspine + 1, sizeof(spine_t))) {
                goto oom;
            }
            spine_t *s = &c->spine[c->nspine];
            memset(s, 0, sizeof(*s));
            s->idref = dupstr(id);
            if (!s->idref) {
                goto oom;
            }
            s->linear = linear;
            s->item = -1;
            c->nspine++;
        }
    }
    free(xml);
    for (int i = 0; i < c->nspine; i++) {
        c->spine[i].item = find_item(c, c->spine[i].idref);
    }
    if (c->nspine == 0) {
        rd_set_err(c->err, c->err_len, "EPUB has no chapters");
        return -1;
    }
    return 0;
oom:
    free(xml);
    rd_set_err(c->err, c->err_len, "out of memory");
    return -1;
}

/* ---- TOC ------------------------------------------------------------------------------------- */

static void add_toc(conv_t *c, const char *base, const char *href, const char *title, int level)
{
    if (!href || !href[0] || !grow((void **)&c->toc, &c->cap_toc, c->ntoc + 1, sizeof(toc_t))) {
        return;
    }
    char path[512], frag[256];
    resolve(base, href, path, sizeof(path), frag, sizeof(frag));
    toc_t *e = &c->toc[c->ntoc];
    memset(e, 0, sizeof(*e));
    snprintf(e->title, sizeof(e->title), "%s", title);
    e->path = dupstr(path);
    e->frag = dupstr(frag);
    if (!e->path || !e->frag) {
        free(e->path);
        free(e->frag);
        return;
    }
    e->level = (uint8_t)(level < 0 ? 0 : level > 15 ? 15 : level);
    e->spine = -1;
    c->ntoc++;
}

/* EPUB 3: <nav epub:type="toc"> <ol> <li> <a href>title</a> <ol>...</ol> </li> </ol> */
static void parse_nav(conv_t *c, const char *path)
{
    size_t len;
    char *xml = read_entry(c, path, &len);
    if (!xml) {
        return;
    }
    rd_xml_t x;
    rd_xml_init(&x, xml, len);
    char v[256], href[512], title[160];
    int in_toc = 0, ol = 0;
    for (rd_xml_tok_t t; (t = rd_xml_next(&x)) != RX_EOF;) {
        if (t == RX_START && rd_xml_is(&x, "nav")) {
            if (in_toc) {
                in_toc++;
            } else if ((rd_xml_attr(&x, "type", v, sizeof(v)) && strstr(v, "toc")) ||
                       (rd_xml_attr(&x, "role", v, sizeof(v)) && strcmp(v, "doc-toc") == 0)) {
                in_toc = 1;
                ol = 0;
            }
        } else if (t == RX_END && rd_xml_is(&x, "nav") && in_toc) {
            if (--in_toc == 0) {
                break;
            }
        } else if (in_toc && t == RX_START && rd_xml_is(&x, "ol")) {
            ol++;
        } else if (in_toc && t == RX_END && rd_xml_is(&x, "ol")) {
            ol--;
        } else if (in_toc && t == RX_START && rd_xml_is(&x, "a")) {
            if (!rd_xml_attr(&x, "href", href, sizeof(href))) {
                href[0] = 0;
            }
            rd_xml_inner_text(&x, title, sizeof(title));
            add_toc(c, path, href, title, ol - 1);
        }
    }
    free(xml);
}

/* EPUB 2: <navPoint><navLabel><text>title</text></navLabel><content src/> <navPoint>... */
static void parse_ncx(conv_t *c, const char *path)
{
    size_t len;
    char *xml = read_entry(c, path, &len);
    if (!xml) {
        return;
    }
    rd_xml_t x;
    rd_xml_init(&x, xml, len);
    char src[512], title[160] = "";
    int depth = 0;
    bool in_label = false;
    for (rd_xml_tok_t t; (t = rd_xml_next(&x)) != RX_EOF;) {
        if (t == RX_START && rd_xml_is(&x, "navPoint")) {
            depth++;
            title[0] = 0;
        } else if (t == RX_END && rd_xml_is(&x, "navPoint")) {
            depth--;
        } else if (depth > 0 && t == RX_START && rd_xml_is(&x, "navLabel")) {
            in_label = true;
        } else if (t == RX_END && rd_xml_is(&x, "navLabel")) {
            in_label = false;
        } else if (depth > 0 && in_label && t == RX_START && rd_xml_is(&x, "text")) {
            rd_xml_inner_text(&x, title, sizeof(title));
        } else if (depth > 0 && (t == RX_START || t == RX_EMPTY) && rd_xml_is(&x, "content") &&
                   rd_xml_attr(&x, "src", src, sizeof(src))) {
            add_toc(c, path, src, title, depth - 1);
        }
    }
    free(xml);
}

static bool has_word(const char *list, const char *word)
{
    size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)); p += n) {
        if ((p == list || isspace((unsigned char)p[-1])) && (!p[n] || isspace((unsigned char)p[n]))) {
            return true;
        }
    }
    return false;
}

static void parse_toc(conv_t *c)
{
    for (int i = 0; i < c->nitems && c->ntoc == 0; i++) {
        if (has_word(c->items[i].properties, "nav")) {
            parse_nav(c, c->items[i].path);
        }
    }
    if (c->ntoc == 0) {
        int ncx = c->toc_id[0] ? find_item(c, c->toc_id) : -1;
        for (int i = 0; ncx < 0 && i < c->nitems; i++) {
            if (strcmp(c->items[i].media_type, "application/x-dtbncx+xml") == 0) {
                ncx = i;
            }
        }
        if (ncx >= 0) {
            parse_ncx(c, c->items[ncx].path);
        }
    }
    /* entries to spine items */
    for (int i = 0; i < c->ntoc; i++) {
        toc_t *e = &c->toc[i];
        for (int pass = 0; pass < 2 && e->spine < 0; pass++) {
            for (int s = 0; s < c->nspine; s++) {
                const spine_t *sp = &c->spine[s];
                if (sp->item < 0) {
                    continue;
                }
                const char *p = c->items[sp->item].path;
                if (pass == 0 ? strcmp(p, e->path) == 0 : strcasecmp(p, e->path) == 0) {
                    e->spine = s;
                    break;
                }
            }
        }
    }
}

/* ---- conversion ------------------------------------------------------------------------------ */

static bool is_text_doc(const item_t *it)
{
    const char *mt = it->media_type;
    if (strcmp(mt, "application/xhtml+xml") == 0 || strcmp(mt, "text/html") == 0 ||
        strcmp(mt, "application/xml") == 0 || strcmp(mt, "text/xml") == 0) {
        return true;
    }
    const char *dot = strrchr(it->path, '.');
    return !mt[0] && dot && (strcasecmp(dot, ".xhtml") == 0 || strcasecmp(dot, ".html") == 0 ||
                             strcasecmp(dot, ".htm") == 0);
}

static void write_err(conv_t *c)
{
    rd_set_err(c->err, c->err_len, errno == ENOSPC ? "SD card full" : "can't write to the SD card");
}

static void clear_cache_dir(const char *dir)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/book.idx", dir);
    remove(path); /* first: from here on the cache counts as incomplete */
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        size_t l = strlen(n);
        bool ours = (strncmp(n, "ch", 2) == 0 && l > 4 && strcmp(n + l - 4, ".blk") == 0) ||
                    (strncmp(n, "img", 3) == 0 && l > 4 && strcmp(n + l - 4, ".rdc") == 0) ||
                    (strncmp(n, "pages-", 6) == 0) || (l > 4 && strcmp(n + l - 4, ".tmp") == 0);
        if (ours) {
            snprintf(path, sizeof(path), "%s/%s", dir, n);
            remove(path);
        }
    }
    closedir(d);
}

static bool keep_converting(void *arg)
{
    conv_t *c = arg;
    return !c->progress || c->progress(c->cur_spine, c->nspine, c->progress_arg);
}

/* ---- pictures --------------------------------------------------------------------------------- */

/* A picture already seen in this book, or NULL. */
static const pic_t *known_picture(const conv_t *c, const char *path)
{
    for (int i = 0; i < c->npics; i++) {
        if (strcmp(c->pics[i].path, path) == 0) {
            return &c->pics[i];
        }
    }
    return NULL;
}

/* Decodes the picture at `path` (in the zip) into the cache and adds it to the table. Returns
 * its entry, or NULL when the SD card couldn't take the file (errno kept) or memory ran out. */
static const pic_t *picture(conv_t *c, const char *path, const char *cache_dir)
{
    if (!grow((void **)&c->pics, &c->cap_pics, c->npics + 1, sizeof(pic_t))) {
        errno = ENOMEM;
        return NULL;
    }
    pic_t *p = &c->pics[c->npics];
    memset(p, 0, sizeof(*p));
    p->image = RD_IMG_NONE;
    p->path = dupstr(path);
    if (!p->path) {
        errno = ENOMEM;
        return NULL;
    }
    c->npics++;
    const int idx = rd_zip_find(&c->zip, path);
    if (idx < 0) {
        return p; /* missing from the EPUB: the alt text stays */
    }
    char file[300];
    rd_image_path(file, sizeof(file), cache_dir, c->next_pic);
    const int r = rd_image_make(&c->zip, idx, file, &p->w, &p->h);
    if (r == 0) {
        p->image = c->next_pic++;
    } else if (r == 1) {
        p->image = RD_IMG_HIDDEN;
    } else if (r == -2) {
        return NULL;
    }
    return p;
}

/* Decodes the pictures of a converted chapter (chapter_path: its path in the zip, for the
 * relative addresses) and records their ids in the blocks. 0, -1 (SD card or memory), -2
 * (cancelled). */
static int convert_images(conv_t *c, const char *chapter_path, rd_chapter_build_t *ch, const char *cache_dir)
{
    for (uint32_t i = 0; i < ch->nblocks; i++) {
        rd_blk_rec_t *r = &ch->blocks[i];
        if (r->kind != RD_BLK_IMAGE || r->src_off == RD_NO_SRC) {
            continue;
        }
        const char *src = ch->srcs + r->src_off;
        if (strncmp(src, "data:", 5) == 0 || strstr(src, "://")) {
            continue; /* inline data or a web address: not in the EPUB */
        }
        char path[512];
        resolve(chapter_path, src, path, sizeof(path), NULL, 0);
        const pic_t *p = known_picture(c, path);
        if (!p) {
            /* decoding takes a while (up to a second on the device): a chance to cancel */
            if (!keep_converting(c)) {
                return -2;
            }
            p = picture(c, path, cache_dir);
        }
        if (!p) {
            return -1;
        }
        r->image = p->image;
        r->img_w = p->w;
        r->img_h = p->h;
    }
    return 0;
}

static int convert_spine(conv_t *c, int s, const char *cache_dir)
{
    spine_t *sp = &c->spine[s];
    rd_chapter_build_t ch = {0};
    char *doc = NULL;
    size_t len = 0;
    if (sp->item >= 0 && is_text_doc(&c->items[sp->item])) {
        int idx = rd_zip_find(&c->zip, c->items[sp->item].path);
        if (idx >= 0) {
            doc = rd_zip_read(&c->zip, idx, RD_MAX_DOC_BYTES, &len, c->err, c->err_len);
            if (!doc) {
                /* DRM or no memory stops the whole book. A damaged or oversized chapter is left
                 * empty so the rest of the book can still be read. */
                if (c->zip.io_error || strstr(c->err, "DRM") || strstr(c->err, "out of memory")) {
                    return -1;
                }
                if (c->nbad++ == 0) {
                    snprintf(c->bad_err, sizeof(c->bad_err), "%s", c->err);
                }
                const bool too_large = strstr(c->err, "too large") != NULL; /* this chapter's reason */
                c->err[0] = 0;
                if (too_large) {
                    /* one huge file (a whole novel in one chapter): keep its first part, cut
                     * after the last whole tag */
                    doc = rd_zip_read_head(&c->zip, idx, RD_MAX_DOC_BYTES, &len, c->err, c->err_len);
                    while (doc && len && doc[len - 1] != '>') {
                        len--;
                    }
                    if (doc) {
                        doc[len] = 0;
                    }
                    c->err[0] = 0;
                }
            }
        }
        /* a spine item missing from the zip reads as an empty chapter */
    }
    if (doc) {
        /* fragments the TOC wants in this file (a book in one file can have hundreds) */
        int nids = 0;
        for (int i = 0; i < c->ntoc; i++) {
            nids += c->toc[i].spine == s && c->toc[i].frag[0];
        }
        const size_t nalloc = nids ? (size_t)nids : 1u;
        const char **ids = rd_mem_alloc(nalloc * sizeof(*ids));
        int *toc_of = rd_mem_alloc(nalloc * sizeof(int)), *id_blocks = rd_mem_alloc(nalloc * sizeof(int));
        int r = -1;
        if (ids && toc_of && id_blocks) {
            nids = 0;
            for (int i = 0; i < c->ntoc; i++) {
                if (c->toc[i].spine == s && c->toc[i].frag[0]) {
                    ids[nids] = c->toc[i].frag;
                    toc_of[nids++] = i;
                }
            }
            c->cur_spine = s;
            r = rd_xhtml_convert(doc, len, &ch, ids, nids, id_blocks, keep_converting, c);
            for (int i = 0; r == 0 && i < nids; i++) {
                c->toc[toc_of[i]].block = id_blocks[i] < 0 ? 0 : id_blocks[i];
            }
        }
        free(ids);
        free(toc_of);
        free(id_blocks);
        free(doc);
        if (r != 0) {
            rd_chapter_build_free(&ch);
            rd_set_err(c->err, c->err_len, r == -2 ? "cancelled" : "out of memory");
            return -1;
        }
        r = convert_images(c, c->items[sp->item].path, &ch, cache_dir);
        if (r != 0) {
            const int e = errno;
            rd_chapter_build_free(&ch);
            errno = e;
            if (r == -2) {
                rd_set_err(c->err, c->err_len, "cancelled");
            } else if (errno == ENOMEM) {
                rd_set_err(c->err, c->err_len, "out of memory");
            } else {
                write_err(c);
            }
            return -1;
        }
    }
    sp->nblocks = ch.nblocks;
    sp->text_size = ch.text_bytes;
    sp->block_starts = rd_mem_alloc((ch.nblocks ? ch.nblocks : 1) * sizeof(uint32_t));
    if (!sp->block_starts) {
        rd_chapter_build_free(&ch);
        rd_set_err(c->err, c->err_len, "out of memory");
        return -1;
    }
    uint32_t acc = 0;
    for (uint32_t i = 0; i < ch.nblocks; i++) {
        sp->block_starts[i] = acc;
        acc += ch.blocks[i].text_len;
    }
    char path[300];
    snprintf(path, sizeof(path), "%s/ch%04d.blk", cache_dir, s);
    int r = rd_cache_write_chapter(path, &ch);
    rd_chapter_build_free(&ch);
    if (r != 0) {
        write_err(c);
        return -1;
    }
    return 0;
}

static int write_index(conv_t *c, const char *cache_dir)
{
    rd_buf_t b = {0};
    uint32_t total = 0;
    rd_buf_put(&b, RD_IDX_MAGIC, 4);
    rd_buf_u32(&b, RD_BOOK_CACHE_VERSION);
    rd_buf_str(&b, c->title);
    rd_buf_str(&b, c->author);
    rd_buf_u32(&b, (uint32_t)c->nspine);
    for (int s = 0; s < c->nspine; s++) {
        const spine_t *sp = &c->spine[s];
        rd_buf_u8(&b, sp->linear);
        rd_buf_u8(&b, 0);
        rd_buf_u16(&b, 0);
        rd_buf_u32(&b, sp->text_size);
        rd_buf_u32(&b, sp->nblocks);
        rd_buf_str(&b, sp->idref);
        rd_buf_str(&b, sp->item >= 0 ? c->items[sp->item].path : "");
        for (uint32_t i = 0; i < sp->nblocks; i++) {
            rd_buf_u32(&b, sp->block_starts[i]);
        }
        if (sp->linear) {
            total += sp->text_size;
        }
    }
    int ntoc = 0;
    for (int i = 0; i < c->ntoc; i++) {
        ntoc += c->toc[i].spine >= 0;
    }
    rd_buf_u32(&b, (uint32_t)ntoc);
    for (int i = 0; i < c->ntoc; i++) {
        const toc_t *e = &c->toc[i];
        if (e->spine < 0) {
            continue;
        }
        rd_buf_u32(&b, (uint32_t)e->spine);
        rd_buf_u32(&b, (uint32_t)e->block);
        rd_buf_u8(&b, e->level);
        rd_buf_str(&b, e->title);
    }
    rd_buf_u32(&b, total);
    rd_buf_str(&b, c->lang);
    rd_buf_put(&b, RD_IDX_END, 4);
    if (b.oom) {
        rd_buf_free(&b);
        rd_set_err(c->err, c->err_len, "out of memory");
        return -1;
    }
    char path[300];
    snprintf(path, sizeof(path), "%s/book.idx", cache_dir);
    int r = rd_write_file_atomic(path, b.data, b.len);
    rd_buf_free(&b);
    if (r != 0) {
        write_err(c);
    }
    return r;
}

static void conv_free(conv_t *c)
{
    rd_zip_close(&c->zip);
    for (int i = 0; i < c->nitems; i++) {
        free(c->items[i].id);
        free(c->items[i].path);
        free(c->items[i].media_type);
        free(c->items[i].properties);
    }
    free(c->items);
    for (int i = 0; i < c->nspine; i++) {
        free(c->spine[i].idref);
        free(c->spine[i].block_starts);
    }
    free(c->spine);
    for (int i = 0; i < c->ntoc; i++) {
        free(c->toc[i].path);
        free(c->toc[i].frag);
    }
    free(c->toc);
    for (int i = 0; i < c->npics; i++) {
        free(c->pics[i].path);
    }
    free(c->pics);
    free(c);
}

int rd_book_convert(const char *epub_path, const char *cache_dir, rd_book_progress_fn progress, void *arg,
                    char *err, size_t err_len)
{
    char dummy[8];
    if (!err || !err_len) {
        err = dummy;
        err_len = sizeof(dummy);
    }
    err[0] = 0;
    if (strlen(cache_dir) > 200) {
        rd_set_err(err, err_len, "path too long");
        return -1;
    }
    conv_t *c = rd_mem_calloc(1, sizeof(conv_t));
    if (!c) {
        rd_set_err(err, err_len, "out of memory");
        return -1;
    }
    c->err = err;
    c->err_len = err_len;
    c->progress = progress;
    c->progress_arg = arg;
    int rc = -1;
    if (rd_zip_open(&c->zip, epub_path, err, err_len) != 0) {
        free(c);
        return -1;
    }
    if (has_drm(c)) {
        rd_set_err(err, err_len, "DRM-protected");
        goto out;
    }
    if (!find_opf(c)) {
        rd_set_err(err, err_len, "not an EPUB (no package file)");
        goto out;
    }
    if (parse_opf(c) != 0) {
        goto out;
    }
    if (!c->title[0]) {
        const char *base = strrchr(epub_path, '/');
        snprintf(c->title, sizeof(c->title), "%s", base ? base + 1 : epub_path);
    }
    parse_toc(c);
    if (c->zip.io_error) {
        goto out;
    }
    err[0] = 0; /* a broken contents file is no unreadable chapter: err on success means one */

    mkdir(cache_dir, 0777);
    struct stat st;
    if (stat(cache_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        rd_set_err(err, err_len, "can't write to the SD card");
        goto out;
    }
    clear_cache_dir(cache_dir);
    uint32_t total = 0;
    for (int s = 0; s < c->nspine; s++) {
        if (progress && !progress(s, c->nspine, arg)) {
            rd_set_err(err, err_len, "cancelled");
            goto out;
        }
        if (convert_spine(c, s, cache_dir) != 0) {
            goto out;
        }
        if (c->spine[s].linear) {
            total += c->spine[s].text_size;
        }
    }
    if (total == 0) {
        rd_set_err(err, err_len, "%s", c->nbad ? c->bad_err : "no readable text in this EPUB");
        goto out;
    }
    if (write_index(c, cache_dir) != 0) {
        goto out;
    }
    if (progress) {
        progress(c->nspine, c->nspine, arg);
    }
    if (c->nbad) {
        /* success, with a note the reader shows once */
        snprintf(err, err_len, "%d chapter%s left empty or cut short (%s)", c->nbad, c->nbad == 1 ? "" : "s",
                 c->bad_err);
    }
    rc = 0;
out:
    conv_free(c);
    return rc;
}
