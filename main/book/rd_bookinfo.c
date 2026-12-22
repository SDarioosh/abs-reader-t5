#include "rd_bookinfo.h"

#include <stdio.h>
#include <string.h>

#include "rd_pace.h"

const char *rd_bookinfo_chapter(const rd_toc_entry_t *toc, int n, int spine, int block)
{
    const char *t = "";
    for (int i = 0; toc && i < n; i++) {
        const rd_toc_entry_t *e = &toc[i];
        if (e->spine_index > spine || (e->spine_index == spine && e->block > block)) {
            break; /* the contents are in reading order */
        }
        t = e->title;
    }
    return t;
}

uint32_t rd_bookinfo_words_left(const rd_book_t *b, double progress)
{
    uint64_t total = 0;
    const int n = rd_book_spine_count(b);
    for (int i = 0; i < n; i++) {
        total += rd_book_spine_size(b, i);
    }
    if (progress < 0) {
        progress = 0;
    } else if (progress > 1) {
        progress = 1;
    }
    const uint64_t left = (uint64_t)((double)total * (1.0 - progress));
    return (uint32_t)(left / RD_PACE_BYTES_PER_WORD);
}

bool rd_bookinfo_read(const char *cache_dir, const char *locator, double progress, rd_bookinfo_t *out)
{
    memset(out, 0, sizeof(*out));
    rd_book_t *b = rd_book_open(cache_dir);
    if (!b) {
        return false;
    }
    rd_pos_t pos;
    if (!locator || !rd_pos_parse(locator, &pos) || pos.spine < 0 || pos.spine >= rd_book_spine_count(b)) {
        /* a position taken from another device: only its progress is known here */
        pos = rd_book_pos_at_progress(b, progress);
    }
    const rd_toc_entry_t *toc = NULL;
    const int n = rd_book_toc(b, &toc);
    snprintf(out->chapter, sizeof(out->chapter), "%s", rd_bookinfo_chapter(toc, n, pos.spine, pos.block));
    out->words_left = rd_bookinfo_words_left(b, progress);
    rd_book_close(b);
    return true;
}

void rd_bookinfo_progress_text(double progress, bool finished, uint32_t seconds_left, char *out, size_t len)
{
    if (finished) {
        snprintf(out, len, "Finished");
        return;
    }
    int pct = (int)(progress * 100.0 + 1e-6); /* 0.47 is 46.999...: still 47 */
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    if (seconds_left == 0) {
        snprintf(out, len, "%d%% read", pct);
        return;
    }
    char t[32];
    rd_pace_format(seconds_left, t, sizeof(t));
    snprintf(out, len, "%d%% read \xc2\xb7 %s", pct, t);
}
