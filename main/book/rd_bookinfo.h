/* What the library's "Continue reading" panel and the Asleep screen say about a book that is
 * on the card: the chapter at its position and how much is left to read, from the book's
 * converted cache (book.idx only: no chapter is loaded when the position names its chapter).
 * Pure C (host-tested). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rd_book.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char chapter[96];    /* the contents entry the position is in; "" when the book has none */
    uint32_t words_left; /* after the position, at RD_PACE_BYTES_PER_WORD */
} rd_bookinfo_t;

/* The title of the contents entry a position is in: the last entry that starts at or before
 * (spine, block), so a section inside a chapter file is named from its own heading on; ""
 * when there is none (a position before the first entry, or no contents). */
const char *rd_bookinfo_chapter(const rd_toc_entry_t *toc, int n, int spine, int block);
/* Words after overall progress 0..1 (linear spine items only, as progress counts them). */
uint32_t rd_bookinfo_words_left(const rd_book_t *b, double progress);
/* Open cache_dir, find the chapter of locator ("spine:block:offset", or "" / NULL: the
 * chapter at progress) and the words left after progress. false: no usable cache. */
bool rd_bookinfo_read(const char *cache_dir, const char *locator, double progress, rd_bookinfo_t *out);

/* "47% read", "Finished", or "47% read · 5 h 10 min left" when seconds_left > 0. Percent is
 * rounded down so 99.6 % never reads as 100 % before the end. */
void rd_bookinfo_progress_text(double progress, bool finished, uint32_t seconds_left, char *out, size_t len);

#ifdef __cplusplus
}
#endif
