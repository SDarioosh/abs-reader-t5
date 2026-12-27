/* Cache files on the SD card: chapter files (chNNNN.blk) and helpers shared with book.idx and
 * the page tables. All little-endian, written to "<name>.tmp" and renamed into place, so a
 * file is either the old one, the new one, or missing - never half written.
 *
 * chNNNN.blk:
 *   "RDCH" u32 version u32 nblocks u32 text_bytes u32 nruns u32 path_bytes
 *   nblocks x { u8 kind, u8 flags, u8 depth, u8 0, u32 text_off, u32 text_len,
 *               u32 run_off, u32 path_off, u16 nruns, u16 image,
 *               u16 img_w, u16 img_h }                                     (28 bytes)
 *   (image: the picture's id, 0xFFFF none, 0xFFFE hidden; see rd_block_t)
 *   text pool (each block's text NUL-terminated)
 *   nruns x { u16 start, u8 style, u8 0 }
 *   path pool (NUL-terminated element paths) */
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include "rd_book_internal.h"

#define CH_HDR 24u
#define CH_REC 28u
#define IMG_FILE_NONE 0xFFFFu
#define IMG_FILE_HIDDEN 0xFFFEu

void *rd_mem_realloc(void *p, size_t n)
{
#ifdef ESP_PLATFORM
    void *q = heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (q) {
        return q;
    }
#endif
    return realloc(p, n);
}

void *rd_mem_alloc(size_t n)
{
    return rd_mem_realloc(NULL, n);
}

void *rd_mem_calloc(size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size) {
        return NULL;
    }
    void *p = rd_mem_alloc(n * size);
    if (p) {
        memset(p, 0, n * size);
    }
    return p;
}

void rd_buf_put(rd_buf_t *b, const void *data, size_t len)
{
    if (b->oom || len == 0) {
        return;
    }
    if (b->len + len > b->cap) {
        size_t n = b->cap ? b->cap : 1024;
        while (n < b->len + len) {
            n *= 2;
        }
        uint8_t *d = rd_mem_realloc(b->data, n);
        if (!d) {
            b->oom = true;
            return;
        }
        b->data = d;
        b->cap = n;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
}

void rd_buf_u8(rd_buf_t *b, uint8_t v)
{
    rd_buf_put(b, &v, 1);
}

void rd_buf_u16(rd_buf_t *b, uint16_t v)
{
    uint8_t t[2];
    rd_put16(t, v);
    rd_buf_put(b, t, 2);
}

void rd_buf_u32(rd_buf_t *b, uint32_t v)
{
    uint8_t t[4];
    rd_put32(t, v);
    rd_buf_put(b, t, 4);
}

void rd_buf_str(rd_buf_t *b, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 0xFFFF) {
        n = 0xFFFF;
    }
    rd_buf_u16(b, (uint16_t)n);
    rd_buf_put(b, s, n);
}

void rd_buf_free(rd_buf_t *b)
{
    free(b->data);
    memset(b, 0, sizeof(*b));
}

/* SD card I/O through a 4 KB internal buffer. The card's SPI driver can only DMA from internal
 * RAM: handed a PSRAM buffer it allocates a temporary internal one per call, and while a
 * conversion has the internal heap nearly used up that allocation fails ("can't write to the
 * SD card"). Static internal RAM can't run out. If another task is using it, fall back to the
 * caller's buffer in 4 KB pieces. */
static uint8_t s_io[4096] __attribute__((aligned(4)));
static atomic_flag s_io_busy = ATOMIC_FLAG_INIT;

size_t rd_io_write(FILE *f, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    const bool have = !atomic_flag_test_and_set(&s_io_busy);
    size_t done = 0;
    while (done < len) {
        const size_t n = len - done > sizeof(s_io) ? sizeof(s_io) : len - done;
        const void *src = p + done;
        if (have) {
            memcpy(s_io, src, n);
            src = s_io;
        }
        if (fwrite(src, 1, n, f) != n) {
            break;
        }
        done += n;
    }
    if (have) {
        atomic_flag_clear(&s_io_busy);
    }
    return done;
}

size_t rd_io_read(FILE *f, void *buf, size_t len)
{
    uint8_t *p = buf;
    const bool have = !atomic_flag_test_and_set(&s_io_busy);
    size_t done = 0;
    while (done < len) {
        const size_t n = len - done > sizeof(s_io) ? sizeof(s_io) : len - done;
        void *dst = have ? (void *)s_io : (void *)(p + done);
        if (fread(dst, 1, n, f) != n) {
            break;
        }
        if (have) {
            memcpy(p + done, s_io, n);
        }
        done += n;
    }
    if (have) {
        atomic_flag_clear(&s_io_busy);
    }
    return done;
}

/* Writes buf to a file opened for writing at `path` and closes it; the file is removed when
 * that fails (errno kept). */
int rd_write_file(const char *path, const void *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        return -1;
    }
    errno = 0; /* a stale one would hide the reason (a full card) of a failed flush */
    bool ok = rd_io_write(f, buf, len) == len;
    ok = ok && fflush(f) == 0;
    int e = errno;
    if (fclose(f) != 0 && ok) {
        ok = false;
        e = errno;
    }
    if (!ok) {
        remove(path);
        errno = e ? e : EIO;
        return -1;
    }
    return 0;
}

int rd_write_file_atomic(const char *path, const void *buf, size_t len)
{
    char tmp[300];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (rd_write_file(tmp, buf, len) != 0) {
        return -1;
    }
    /* FAT (ESP-IDF's VFS) can't rename over an existing file */
    remove(path);
    if (rename(tmp, path) != 0) {
        const int e = errno;
        remove(tmp);
        errno = e;
        return -1;
    }
    return 0;
}

char *rd_read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    char *buf = NULL;
    long n = -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        n = ftell(f);
    }
    if (n >= 0 && fseek(f, 0, SEEK_SET) == 0) {
        buf = rd_mem_alloc((size_t)n + 1);
        if (buf && rd_io_read(f, buf, (size_t)n) != (size_t)n) {
            free(buf);
            buf = NULL;
        }
    }
    fclose(f);
    if (buf) {
        buf[n] = 0;
        if (len) {
            *len = (size_t)n;
        }
    }
    return buf;
}

int rd_cache_write_chapter(const char *path, const rd_chapter_build_t *c)
{
    rd_buf_t b = {0};
    rd_buf_put(&b, RD_CH_MAGIC, 4);
    rd_buf_u32(&b, RD_BOOK_CACHE_VERSION);
    rd_buf_u32(&b, c->nblocks);
    rd_buf_u32(&b, c->text_len);
    rd_buf_u32(&b, c->nruns);
    rd_buf_u32(&b, c->paths_len);
    for (uint32_t i = 0; i < c->nblocks; i++) {
        const rd_blk_rec_t *r = &c->blocks[i];
        rd_buf_u8(&b, r->kind);
        rd_buf_u8(&b, r->flags);
        rd_buf_u8(&b, r->depth);
        rd_buf_u8(&b, 0);
        rd_buf_u32(&b, r->text_off);
        rd_buf_u32(&b, r->text_len);
        rd_buf_u32(&b, r->run_off);
        rd_buf_u32(&b, r->path_off);
        rd_buf_u16(&b, r->nruns);
        const bool img = r->kind == RD_BLK_IMAGE && r->image >= 0 && r->image < (int32_t)IMG_FILE_HIDDEN;
        rd_buf_u16(&b, img ? (uint16_t)r->image
                           : r->kind == RD_BLK_IMAGE && r->image == RD_IMG_HIDDEN ? IMG_FILE_HIDDEN
                                                                                    : IMG_FILE_NONE);
        rd_buf_u16(&b, img ? r->img_w : 0);
        rd_buf_u16(&b, img ? r->img_h : 0);
    }
    rd_buf_put(&b, c->text, c->text_len);
    for (uint32_t i = 0; i < c->nruns; i++) {
        rd_buf_u16(&b, c->runs[i].start);
        rd_buf_u8(&b, c->runs[i].style);
        rd_buf_u8(&b, 0);
    }
    rd_buf_put(&b, c->paths, c->paths_len);
    if (b.oom) {
        rd_buf_free(&b);
        errno = ENOMEM;
        return -1;
    }
    int r = rd_write_file(path, b.data, b.len);
    rd_buf_free(&b);
    return r;
}

void rd_chapter_free(rd_chapter_t *ch)
{
    free(ch->buf);
    free(ch->blocks);
    free(ch->runs);
    memset(ch, 0, sizeof(*ch));
    ch->spine = -1;
}

int rd_chapter_load(const char *cache_dir, int spine, rd_chapter_t *ch)
{
    memset(ch, 0, sizeof(*ch));
    ch->spine = -1;
    char path[300];
    snprintf(path, sizeof(path), "%s/ch%04d.blk", cache_dir, spine);
    size_t len = 0;
    char *buf = rd_read_file(path, &len);
    if (!buf) {
        return -1;
    }
    const uint8_t *p = (const uint8_t *)buf;
    if (len < CH_HDR || memcmp(p, RD_CH_MAGIC, 4) != 0 || rd_le32(p + 4) != RD_BOOK_CACHE_VERSION) {
        free(buf);
        return -1;
    }
    uint32_t nb = rd_le32(p + 8), tlen = rd_le32(p + 12), nr = rd_le32(p + 16), plen = rd_le32(p + 20);
    uint64_t need = (uint64_t)CH_HDR + (uint64_t)nb * CH_REC + tlen + (uint64_t)nr * 4u + plen;
    if (need != len || nb > 1000000u) {
        free(buf);
        return -1;
    }
    const uint8_t *recs = p + CH_HDR;
    char *text = buf + CH_HDR + nb * CH_REC;
    const uint8_t *runs = (const uint8_t *)text + tlen;
    char *paths = (char *)runs + nr * 4u;
    ch->blocks = rd_mem_calloc(nb ? nb : 1, sizeof(rd_block_t));
    ch->runs = rd_mem_calloc(nr ? nr : 1, sizeof(rd_run_t));
    if (!ch->blocks || !ch->runs) {
        free(buf);
        rd_chapter_free(ch);
        return -1;
    }
    for (uint32_t i = 0; i < nr; i++) {
        ch->runs[i].start = rd_le16(runs + 4 * i);
        ch->runs[i].style = runs[4 * i + 2];
    }
    for (uint32_t i = 0; i < nb; i++) {
        const uint8_t *r = recs + i * CH_REC;
        uint32_t toff = rd_le32(r + 4), tl = rd_le32(r + 8), roff = rd_le32(r + 12), poff = rd_le32(r + 16);
        uint16_t nrun = rd_le16(r + 20);
        /* every reference must stay inside its pool, and strings must end there */
        if ((uint64_t)toff + tl >= tlen || text[toff + tl] != 0 || (uint64_t)roff + nrun > nr || nrun == 0 ||
            poff >= plen || !memchr(paths + poff, 0, plen - poff)) {
            free(buf);
            rd_chapter_free(ch);
            return -1;
        }
        rd_block_t *b = &ch->blocks[i];
        b->kind = r[0];
        b->flags = r[1];
        b->depth = r[2];
        b->text = text + toff;
        b->text_len = tl;
        b->runs = ch->runs + roff;
        b->nruns = nrun;
        b->cfi_path = paths + poff;
        const uint16_t img = rd_le16(r + 22);
        b->image = RD_IMG_NONE;
        if (b->kind == RD_BLK_IMAGE && img == IMG_FILE_HIDDEN) {
            b->image = RD_IMG_HIDDEN;
        } else if (b->kind == RD_BLK_IMAGE && img != IMG_FILE_NONE && rd_le16(r + 24) && rd_le16(r + 26)) {
            b->image = img;
            b->img_w = rd_le16(r + 24);
            b->img_h = rd_le16(r + 26);
        }
    }
    ch->buf = buf;
    ch->nblocks = (int)nb;
    ch->spine = spine;
    return 0;
}
