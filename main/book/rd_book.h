/* Books: EPUB -> on-SD cache (docs/DESIGN.md "Format choice"), positions and CFIs.
 * Pure C (stdio for files, miniz tinfl for inflate); host-tested. Memory: the converter
 * handles one spine item at a time and may hold that item's XHTML in memory (capped at
 * 4 MB; malloc goes to PSRAM on the device), plus the zip central directory. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 2: pictures (image ids and sizes in the block records, imgNNNN.rdc files) */
#define RD_BOOK_CACHE_VERSION 2

/* Inline style bits of a run. */
enum {
    RD_STYLE_BOLD = 1 << 0,
    RD_STYLE_ITALIC = 1 << 1,
    RD_STYLE_SUP = 1 << 2,
    RD_STYLE_SUB = 1 << 3,
};

typedef enum {
    RD_BLK_PARA = 0,
    RD_BLK_H1, RD_BLK_H2, RD_BLK_H3, RD_BLK_H4, RD_BLK_H5, RD_BLK_H6,
    RD_BLK_QUOTE,
    RD_BLK_LIST_ITEM, /* text starts with the bullet or number, e.g. "• " / "3. " */
    RD_BLK_PRE,       /* keep line breaks and spaces */
    RD_BLK_HR,        /* no text */
    RD_BLK_IMAGE,     /* a picture (image >= 0), else text "[image]" or "[image: alt]" */
} rd_block_kind_t;

enum {
    RD_BLKF_CENTER = 1 << 0,   /* text-align:center */
    RD_BLKF_NO_INDENT = 1 << 1,/* first paragraph after a heading, or the book said so */
};

typedef struct {
    uint16_t start; /* byte offset in the block's text where this run starts */
    uint8_t style;  /* RD_STYLE_* */
} rd_run_t;

/* One block of a chapter, as loaded from chNNNN.blk. Text is UTF-8, NUL-terminated; '\n'
 * is a forced line break (<br>, or a newline in PRE); U+00AD soft hyphens are kept. */
typedef struct {
    uint8_t kind;          /* rd_block_kind_t */
    uint8_t flags;         /* RD_BLKF_* */
    uint8_t depth;         /* blockquote / list nesting (indent) */
    const char *text;
    uint32_t text_len;
    const rd_run_t *runs;  /* runs[0].start == 0 */
    uint16_t nruns;
    const char *cfi_path;  /* epub.js element path from <html>, e.g. "/4/2/10" (no "!") */
    /* RD_BLK_IMAGE: the picture's id in the book's cache (imgNNNN.rdc) and its stored size,
     * RD_IMG_NONE when it couldn't be decoded (the text is drawn instead), RD_IMG_HIDDEN for a
     * spacer pixel or similar that takes no room. The text stays "[image: alt]" either way: it
     * is the block's progress weight, and a position in an image block is always offset 0. */
    int32_t image;
    uint16_t img_w, img_h;
} rd_block_t;

#define RD_IMG_NONE (-1)
#define RD_IMG_HIDDEN (-2)

typedef struct {
    char title[160];
    int spine_index;       /* OPF spine index (counting linear="no" items, as epub.js does) */
    int block;             /* first block of the entry (0 when the TOC points at the file) */
    uint8_t level;         /* 0 = top level */
} rd_toc_entry_t;

typedef struct rd_book rd_book_t;

/* Progress of a conversion: spine items done / total. Return false to cancel. */
typedef bool (*rd_book_progress_fn)(int done, int total, void *arg);

/* Convert epub_path into cache_dir (created; an old cache there is replaced). Returns 0, or
 * -1 with a one-line reason in err ("not an EPUB", "DRM-protected", "SD card full", ...).
 * A damaged chapter is left empty and one over RD_MAX_DOC_BYTES keeps only its first part; the
 * rest converts. Then it returns 0 with a note in err ("1 chapter left empty or cut short
 * (...)"); err is empty on a clean success. */
int rd_book_convert(const char *epub_path, const char *cache_dir, rd_book_progress_fn progress,
                    void *arg, char *err, size_t err_len);
/* True if cache_dir holds a complete cache of RD_BOOK_CACHE_VERSION. */
bool rd_book_cache_ok(const char *cache_dir);

rd_book_t *rd_book_open(const char *cache_dir);
void rd_book_close(rd_book_t *b);

const char *rd_book_title(const rd_book_t *b);
const char *rd_book_author(const rd_book_t *b);
const char *rd_book_language(const rd_book_t *b); /* dc:language as written, "" if none */
int rd_book_spine_count(const rd_book_t *b);
/* Text bytes of a spine item (0 for an empty or non-linear one): overall progress weights. */
uint32_t rd_book_spine_size(const rd_book_t *b, int spine);
bool rd_book_spine_linear(const rd_book_t *b, int spine); /* false: linear="no" in the OPF */
const char *rd_book_spine_idref(const rd_book_t *b, int spine); /* for the CFI id assertion */
int rd_book_toc(const rd_book_t *b, const rd_toc_entry_t **out); /* returns count */

/* Load one chapter's blocks (frees the previous one; blocks stay valid until the next call
 * or rd_book_close). Returns the block count, or -1. */
int rd_book_load_chapter(rd_book_t *b, int spine, const rd_block_t **blocks);

/* ---- positions -------------------------------------------------------------------------- */

typedef struct {
    int spine;
    int block;
    uint32_t offset; /* byte offset in the block's text */
} rd_pos_t;

/* "spine:block:offset" <-> rd_pos_t (the locator kept in progress.json). */
void rd_pos_format(const rd_pos_t *p, char *out, size_t len);
bool rd_pos_parse(const char *s, rd_pos_t *out);

/* Overall progress 0..1 of a position (chapter sizes + offset in the chapter). */
double rd_book_progress_of(rd_book_t *b, const rd_pos_t *p);
/* The position at overall progress 0..1 (start of the block holding it). */
rd_pos_t rd_book_pos_at_progress(rd_book_t *b, double progress);

/* epub.js CFI for a position: epubcfi(/6/<2(spine+1)>[idref]!<block cfi_path>). */
void rd_book_cfi_of(rd_book_t *b, const rd_pos_t *p, char *out, size_t len);
/* The position of a CFI written by ABS's web reader, abs-reader or this device: spine from the
 * spine step, block from the longest matching element path prefix; when the path matches
 * nothing, the block at `progress` (0..1, overall) inside that spine item. Returns false when
 * the CFI isn't usable (then the caller uses rd_book_pos_at_progress). */
bool rd_book_pos_of_cfi(rd_book_t *b, const char *cfi, double progress, rd_pos_t *out);

#ifdef __cplusplus
}
#endif
