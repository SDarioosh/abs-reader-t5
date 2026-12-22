/* Reading pace: words per minute learnt from how long pages stay on screen, for the "time left
 * in the chapter" footer. Pure C (host-tested). A page counts only when it looks like reading:
 * enough words on it, and a time that isn't a flip past it or a page left open while the reader
 * was away. The estimate starts at an average adult pace and moves a little with each page. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_PACE_DEFAULT_WPM 250
#define RD_PACE_MIN_WPM 80
#define RD_PACE_MAX_WPM 800
/* Average UTF-8 bytes per word of English prose, spaces and punctuation included: turns text
 * sizes into words without counting them. */
#define RD_PACE_BYTES_PER_WORD 6

typedef struct {
    uint16_t wpm;     /* the estimate, RD_PACE_MIN_WPM..RD_PACE_MAX_WPM */
    uint16_t samples; /* pages it learnt from (stops counting at 1000) */
} rd_pace_t;

void rd_pace_init(rd_pace_t *p);
/* A page with `words` words was on screen for `ms` before a turn to the next page. Returns
 * true when it was used (false: too short, a flip, or a page left open). */
bool rd_pace_page(rd_pace_t *p, uint32_t words, uint32_t ms);
/* Seconds to read `words` at the estimated pace. */
uint32_t rd_pace_seconds(const rd_pace_t *p, uint32_t words);
/* "4 min left", "1 h 5 min left" (at least "1 min left"). */
void rd_pace_format(uint32_t seconds, char *out, size_t len);

/* For keeping it in NVS as one number; unpack checks the range (else the default). */
int32_t rd_pace_pack(const rd_pace_t *p);
void rd_pace_unpack(int32_t v, rd_pace_t *p);

#ifdef __cplusplus
}
#endif
