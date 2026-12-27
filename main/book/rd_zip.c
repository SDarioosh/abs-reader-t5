/* Minimal zip reader for EPUBs: central directory, stored and deflated entries (raw inflate
 * with miniz's tinfl), CRC check. Sizes come from the central directory, so entries written
 * with data descriptors (sizes after the data) read the same way. Zip64 is refused cleanly. */
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
/* The inflate state goes to PSRAM and the read buffer is a small internal DMA one: the 11 KB state and a
 * 16 KB buffer taken from the internal heap left the SD driver unable to get even one 512-byte DMA
 * buffer ("can't write to the SD card"). */
#define ZALLOC_STATE(n) (heap_caps_malloc((n), MALLOC_CAP_SPIRAM) ?: malloc(n))
#define ZALLOC_IO(n) (heap_caps_malloc((n), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) ?: malloc(n))
#else
#define ZALLOC_STATE(n) malloc(n)
#define ZALLOC_IO(n) malloc(n)
#endif
#include "miniz_tinfl.h"
#include "rd_book_internal.h"

#define SIG_EOCD 0x06054b50u
#define SIG_EOCD64_LOC 0x07064b50u
#define SIG_CDH 0x02014b50u
#define SIG_LFH 0x04034b50u
#define MAX_CD_BYTES (4u * 1024u * 1024u)

void rd_set_err(char *err, size_t len, const char *fmt, ...)
{
    if (!err || !len) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, len, fmt, ap);
    va_end(ap);
}

static uint32_t crc_table[256];
static bool crc_ready;

uint32_t rd_crc32(uint32_t crc, const void *data, size_t len)
{
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            crc_table[i] = c;
        }
        crc_ready = true;
    }
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

void rd_zip_close(rd_zip_t *z)
{
    if (z->f) {
        fclose(z->f);
    }
    free(z->entries);
    free(z->names);
    memset(z, 0, sizeof(*z));
}

int rd_zip_open(rd_zip_t *z, const char *path, char *err, size_t err_len)
{
    memset(z, 0, sizeof(*z));
    z->f = fopen(path, "rb");
    if (!z->f) {
        rd_set_err(err, err_len, "can't open the file");
        return -1;
    }
    if (fseek(z->f, 0, SEEK_END) != 0) {
        goto bad;
    }
    long fsize = ftell(z->f);
    if (fsize < 22) {
        goto bad;
    }
    /* The end record sits in the last 22 bytes plus a comment of up to 64 KB. */
    long tail = fsize < 65557 ? fsize : 65557;
    uint8_t *buf = rd_mem_alloc((size_t)tail);
    if (!buf) {
        rd_set_err(err, err_len, "out of memory");
        rd_zip_close(z);
        return -1;
    }
    if (fseek(z->f, fsize - tail, SEEK_SET) != 0 || rd_io_read(z->f, buf, (size_t)tail) != (size_t)tail) {
        free(buf);
        goto bad;
    }
    long eocd = -1;
    for (long i = tail - 22; i >= 0; i--) {
        if (rd_le32(buf + i) == SIG_EOCD) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        free(buf);
        goto bad;
    }
    const uint8_t *e = buf + eocd;
    uint16_t entries = rd_le16(e + 10);
    uint32_t cd_size = rd_le32(e + 12), cd_off = rd_le32(e + 16);
    bool zip64 = entries == 0xFFFF || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu ||
                 (eocd >= 20 && rd_le32(e - 20) == SIG_EOCD64_LOC);
    free(buf);
    if (zip64) {
        rd_set_err(err, err_len, "zip64 EPUB not supported");
        rd_zip_close(z);
        return -1;
    }
    if (cd_size > MAX_CD_BYTES || (long)cd_off + (long)cd_size > fsize) {
        goto bad;
    }
    uint8_t *cd = rd_mem_alloc(cd_size ? cd_size : 1);
    z->entries = rd_mem_calloc(entries ? entries : 1, sizeof(rd_zip_entry_t));
    z->names = rd_mem_alloc(cd_size + 1);
    if (!cd || !z->entries || !z->names) {
        free(cd);
        rd_set_err(err, err_len, "out of memory");
        rd_zip_close(z);
        return -1;
    }
    if (fseek(z->f, (long)cd_off, SEEK_SET) != 0 || rd_io_read(z->f, cd, cd_size) != cd_size) {
        free(cd);
        goto bad;
    }
    size_t pos = 0, npos = 0;
    for (int i = 0; i < entries; i++) {
        if (pos + 46 > cd_size || rd_le32(cd + pos) != SIG_CDH) {
            free(cd);
            goto bad;
        }
        const uint8_t *h = cd + pos;
        uint16_t nlen = rd_le16(h + 28), xlen = rd_le16(h + 30), clen = rd_le16(h + 32);
        if (pos + 46 + nlen + xlen + clen > cd_size) {
            free(cd);
            goto bad;
        }
        rd_zip_entry_t *en = &z->entries[z->count++];
        en->flags = rd_le16(h + 8);
        en->method = rd_le16(h + 10);
        en->crc = rd_le32(h + 16);
        en->comp_size = rd_le32(h + 20);
        en->size = rd_le32(h + 24);
        en->local_offset = rd_le32(h + 42);
        if (en->comp_size == 0xFFFFFFFFu || en->size == 0xFFFFFFFFu || en->local_offset == 0xFFFFFFFFu) {
            free(cd);
            rd_set_err(err, err_len, "zip64 EPUB not supported");
            rd_zip_close(z);
            return -1;
        }
        memcpy(z->names + npos, h + 46, nlen);
        z->names[npos + nlen] = 0;
        en->name = z->names + npos;
        npos += nlen + 1u;
        pos += 46u + nlen + xlen + clen;
    }
    free(cd);
    return 0;
bad:
    rd_set_err(err, err_len, "not an EPUB (bad zip file)");
    rd_zip_close(z);
    return -1;
}

int rd_zip_find(const rd_zip_t *z, const char *name)
{
    for (int i = 0; i < z->count; i++) {
        if (strcmp(z->entries[i].name, name) == 0) {
            return i;
        }
    }
    /* Some books disagree with their own OPF about case (made on case-insensitive disks). */
    for (int i = 0; i < z->count; i++) {
        if (strcasecmp(z->entries[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static char *read_entry(rd_zip_t *z, int index, size_t max, bool head, size_t *len, char *err, size_t err_len);

char *rd_zip_read(rd_zip_t *z, int index, size_t max, size_t *len, char *err, size_t err_len)
{
    return read_entry(z, index, max, false, len, err, err_len);
}

char *rd_zip_read_head(rd_zip_t *z, int index, size_t max, size_t *len, char *err, size_t err_len)
{
    return read_entry(z, index, max, true, len, err, err_len);
}

static char *read_failed(rd_zip_t *z, char *err, size_t err_len)
{
    z->io_error = true;
    rd_set_err(err, err_len, "can't read the SD card");
    return NULL;
}

/* head: an entry bigger than max gives its first max bytes (not checksummed) instead of an error */
static char *read_entry(rd_zip_t *z, int index, size_t max, bool head, size_t *len, char *err, size_t err_len)
{
    *len = 0;
    z->io_error = false;
    if (index < 0 || index >= z->count) {
        rd_set_err(err, err_len, "missing file in EPUB");
        return NULL;
    }
    const rd_zip_entry_t *en = &z->entries[index];
    if (en->flags & 1) {
        rd_set_err(err, err_len, "DRM-protected");
        return NULL;
    }
    if (en->method != 0 && en->method != 8) {
        rd_set_err(err, err_len, "unsupported compression in EPUB");
        return NULL;
    }
    if (en->size > max && !head) {
        rd_set_err(err, err_len, "file in EPUB too large");
        return NULL;
    }
    const size_t want = en->size > max ? max : en->size; /* < en->size only for a head read */
    uint8_t lfh[30];
    clearerr(z->f);
    if (fseek(z->f, (long)en->local_offset, SEEK_SET) != 0 || fread(lfh, 1, 30, z->f) != 30 ||
        rd_le32(lfh) != SIG_LFH) {
        if (ferror(z->f)) {
            return read_failed(z, err, err_len);
        }
        rd_set_err(err, err_len, "corrupt EPUB");
        return NULL;
    }
    long data = (long)en->local_offset + 30 + rd_le16(lfh + 26) + rd_le16(lfh + 28);
    if (fseek(z->f, data, SEEK_SET) != 0) {
        rd_set_err(err, err_len, "corrupt EPUB");
        return NULL;
    }
    char *out = rd_mem_alloc(want + 1);
    if (!out) {
        rd_set_err(err, err_len, "out of memory");
        return NULL;
    }
    if (en->method == 0) {
        if (en->comp_size != en->size || rd_io_read(z->f, out, want) != want) {
            free(out);
            if (ferror(z->f)) {
                return read_failed(z, err, err_len);
            }
            rd_set_err(err, err_len, "corrupt EPUB");
            return NULL;
        }
    } else {
        /* Stream the compressed bytes through a small buffer into the whole-size output. */
        enum { IN_CHUNK = 4096 };
        tinfl_decompressor *d = ZALLOC_STATE(sizeof(*d));
        uint8_t *in = ZALLOC_IO(IN_CHUNK);
        if (!d || !in) {
            free(d);
            free(in);
            free(out);
            rd_set_err(err, err_len, "out of memory");
            return NULL;
        }
        tinfl_init(d);
        uint32_t left = en->comp_size;
        size_t in_have = 0, in_pos = 0, out_pos = 0;
        tinfl_status st = TINFL_STATUS_NEEDS_MORE_INPUT;
        for (;;) {
            if (in_pos == in_have && left) {
                size_t want = left < IN_CHUNK ? left : IN_CHUNK;
                if (rd_io_read(z->f, in, want) != want) {
                    break;
                }
                left -= (uint32_t)want;
                in_have = want;
                in_pos = 0;
            }
            size_t in_n = in_have - in_pos, out_n = want - out_pos;
            st = tinfl_decompress(d, in + in_pos, &in_n, (mz_uint8 *)out, (mz_uint8 *)out + out_pos, &out_n,
                                  TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF |
                                      (left ? TINFL_FLAG_HAS_MORE_INPUT : 0));
            in_pos += in_n;
            out_pos += out_n;
            if (st == TINFL_STATUS_DONE || st < 0) {
                break;
            }
            if (st == TINFL_STATUS_NEEDS_MORE_INPUT && in_pos == in_have && !left) {
                break; /* truncated stream */
            }
            if (st == TINFL_STATUS_HAS_MORE_OUTPUT) {
                break; /* more data than the directory said, or a head read is full */
            }
        }
        free(d);
        free(in);
        const bool head_full = want < en->size && st == TINFL_STATUS_HAS_MORE_OUTPUT && out_pos == want;
        if (!head_full && (st != TINFL_STATUS_DONE || out_pos != en->size)) {
            free(out);
            if (ferror(z->f)) {
                return read_failed(z, err, err_len);
            }
            rd_set_err(err, err_len, "corrupt EPUB (bad compressed data)");
            return NULL;
        }
    }
    if (want == en->size && rd_crc32(0, out, en->size) != en->crc) {
        free(out);
        rd_set_err(err, err_len, "corrupt EPUB (checksum)");
        return NULL;
    }
    out[want] = 0;
    *len = want;
    return out;
}
