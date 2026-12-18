/* Internal pieces of the book engine shared by main/book/ (not a public API): the zip
 * reader, the tolerant XML/XHTML tokenizer, the chapter builder (XHTML -> blocks), the cache
 * file format and the loaded-chapter type. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "rd_book.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Biggest spine item (XHTML) and OPF/NCX the converter holds in memory. */
#define RD_MAX_DOC_BYTES (4u * 1024u * 1024u)
/* Longest block text: run starts are 16 bit, so long paragraphs are split before this. */
#define RD_BLOCK_SPLIT_AT 30000u
#define RD_BLOCK_MAX_TEXT 60000u

void rd_set_err(char *err, size_t len, const char *fmt, ...);

/* ---- zip ---------------------------------------------------------------------------------- */

typedef struct {
    const char *name;      /* points into rd_zip_t.names */
    uint32_t comp_size, size, local_offset, crc;
    uint16_t method, flags;
} rd_zip_entry_t;

typedef struct {
    FILE *f;
    rd_zip_entry_t *entries;
    int count;
    char *names;
} rd_zip_t;

/* Reads the central directory. Returns 0, or -1 with a reason ("not an EPUB", ...). */
int rd_zip_open(rd_zip_t *z, const char *path, char *err, size_t err_len);
void rd_zip_close(rd_zip_t *z);
/* Index of an entry by its full path (exact, then ignoring ASCII case), or -1. */
int rd_zip_find(const rd_zip_t *z, const char *name);
/* The entry's bytes (malloc, NUL-terminated, *len without the NUL), or NULL with a reason. */
char *rd_zip_read(rd_zip_t *z, int index, size_t max, size_t *len, char *err, size_t err_len);
/* Like rd_zip_read, but an entry bigger than max gives its first max bytes (unchecked) */
char *rd_zip_read_head(rd_zip_t *z, int index, size_t max, size_t *len, char *err, size_t err_len);

uint32_t rd_crc32(uint32_t crc, const void *data, size_t len);

/* ---- XML tokenizer ------------------------------------------------------------------------ */

typedef enum { RX_EOF = 0, RX_TEXT, RX_START, RX_END, RX_EMPTY } rd_xml_tok_t;

typedef struct {
    const char *p, *end;
    rd_xml_tok_t type;
    const char *name;      /* tag name as written (may have a prefix) */
    size_t name_len;
    const char *attrs;     /* raw attribute text of a start tag */
    size_t attrs_len;
    const char *text;      /* raw text (entities not decoded) */
    size_t text_len;
    bool cdata;            /* text came from <![CDATA[...]]>: no entity decoding */
} rd_xml_t;

void rd_xml_init(rd_xml_t *x, const char *buf, size_t len);
rd_xml_tok_t rd_xml_next(rd_xml_t *x);
/* Tag's local name (after any "prefix:") equals `local`, ignoring ASCII case. */
bool rd_xml_is(const rd_xml_t *x, const char *local);
/* Lower-case local name into out (truncated); returns its length. */
size_t rd_xml_local_name(const rd_xml_t *x, char *out, size_t cap);
/* Attribute value, entity-decoded into out. Matches the full name first, then the local
 * name ("epub:type" also matches "type" only when asked for "type"). */
bool rd_xml_attr(const rd_xml_t *x, const char *name, char *out, size_t cap);
/* Next code point of raw XML text, decoding entities and UTF-8 (invalid bytes are read as
 * Windows-1252, which is what such books usually are). *p advances. */
uint32_t rd_xml_next_cp(const char **p, const char *end, bool decode_entities);
/* Text inside the element that just started (until its matching end), entity-decoded and
 * whitespace-collapsed, into out. Leaves the tokenizer after the end tag. */
size_t rd_xml_inner_text(rd_xml_t *x, char *out, size_t cap);
size_t rd_utf8_put(char *out, uint32_t cp); /* writes 1..4 bytes */

/* ---- chapter builder (XHTML -> blocks) ----------------------------------------------------- */

typedef struct {
    uint8_t kind, flags, depth;
    uint32_t text_off, text_len; /* into text pool (text is NUL-terminated there) */
    uint32_t run_off;            /* into runs */
    uint16_t nruns;
    uint32_t path_off;           /* into paths (NUL-terminated) */
} rd_blk_rec_t;

typedef struct {
    rd_blk_rec_t *blocks;
    uint32_t nblocks, cap_blocks;
    char *text;
    uint32_t text_len, cap_text;
    rd_run_t *runs;
    uint32_t nruns, cap_runs;
    char *paths;
    uint32_t paths_len, cap_paths;
    uint32_t text_bytes; /* sum of block text lengths: the chapter's progress weight */
    bool oom;
} rd_chapter_build_t;

/* Converts one XHTML document into blocks. ids/nids: element ids to locate (TOC fragments);
 * id_blocks[i] gets the block index of ids[i] or -1. keep_going (may be NULL) is asked every
 * few thousand tokens, so one huge document can be cancelled. Returns 0, -1 (out of memory)
 * or -2 (keep_going said no). */
typedef bool (*rd_keep_going_fn)(void *arg);
int rd_xhtml_convert(const char *doc, size_t len, rd_chapter_build_t *out, const char *const *ids,
                     int nids, int *id_blocks, rd_keep_going_fn keep_going, void *arg);
void rd_chapter_build_free(rd_chapter_build_t *c);

/* ---- cache files ---------------------------------------------------------------------------- */

#define RD_CH_MAGIC "RDCH"
#define RD_IDX_MAGIC "RDBX"
#define RD_IDX_END "END!"

/* Writes the chapter file atomically (temp + rename). Returns 0, or -1 with errno kept. */
int rd_cache_write_chapter(const char *path, const rd_chapter_build_t *c);
/* Writes buf to path via path.tmp + rename (FAT's rename does not replace, so remove first). */
int rd_write_file_atomic(const char *path, const void *buf, size_t len);
/* fwrite/fread through a small internal-RAM buffer (see rd_cache.c): the way to touch the SD card with
 * a large or PSRAM buffer. Return the bytes done. */
size_t rd_io_write(FILE *f, const void *buf, size_t len);
size_t rd_io_read(FILE *f, void *buf, size_t len);
/* Whole file into a malloc'd buffer (NUL-terminated); NULL if missing. */
char *rd_read_file(const char *path, size_t *len);

/* A loaded chapter. */
typedef struct {
    int spine;
    char *buf;           /* file contents (block texts and paths point into it) */
    rd_block_t *blocks;
    rd_run_t *runs;
    int nblocks;
} rd_chapter_t;

int rd_chapter_load(const char *cache_dir, int spine, rd_chapter_t *ch);
void rd_chapter_free(rd_chapter_t *ch);

/* The book's chapter for internal users (CFIs, layout): the chapter the caller loaded with
 * rd_book_load_chapter when it is the same spine item, else a second slot, so internal calls
 * never invalidate the caller's blocks. NULL on error. */
const rd_chapter_t *rd_book_chapter(rd_book_t *b, int spine);
const char *rd_book_cache_dir(const rd_book_t *b);
/* Cumulative text offset of each block in a spine item (n = block count), from book.idx. */
const uint32_t *rd_book_block_starts(const rd_book_t *b, int spine, int *n);
/* Block of spine item `spine` at overall progress 0..1, clamped into that item. */
int rd_book_block_at_progress_in(rd_book_t *b, int spine, double progress);

/* ---- little-endian helpers ------------------------------------------------------------------ */

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}
static inline uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void rd_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void rd_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Growable byte buffer for writing cache files. */
typedef struct {
    uint8_t *data;
    size_t len, cap;
    bool oom;
} rd_buf_t;

void rd_buf_put(rd_buf_t *b, const void *data, size_t len);
void rd_buf_u8(rd_buf_t *b, uint8_t v);
void rd_buf_u16(rd_buf_t *b, uint16_t v);
void rd_buf_u32(rd_buf_t *b, uint32_t v);
void rd_buf_str(rd_buf_t *b, const char *s); /* u16 length + bytes */
void rd_buf_free(rd_buf_t *b);

#ifdef __cplusplus
}
#endif
