/* Reading pace from page-turn timing (see rd_pace.h). */
#include "rd_pace.h"

#include <stdio.h>

/* A page shorter than this (a chapter's last lines, a heading page) says little. */
#define MIN_WORDS 40
/* Faster than a turn every 1.5 s is flipping through. */
#define MIN_MS 1500
/* Samples outside these are flips or a page left open (300 words in 10 minutes is 30 wpm). */
#define FLIP_WPM 1500
#define AWAY_WPM 40
/* Once it has learnt a few pages, a page more than 3 times off the estimate is ignored. */
#define SETTLED 3
#define OUTLIER 3

static uint16_t clamp_wpm(uint32_t v)
{
    return (uint16_t)(v < RD_PACE_MIN_WPM ? RD_PACE_MIN_WPM : v > RD_PACE_MAX_WPM ? RD_PACE_MAX_WPM : v);
}

void rd_pace_init(rd_pace_t *p)
{
    p->wpm = RD_PACE_DEFAULT_WPM;
    p->samples = 0;
}

bool rd_pace_page(rd_pace_t *p, uint32_t words, uint32_t ms)
{
    if (words < MIN_WORDS || ms < MIN_MS) {
        return false;
    }
    const uint32_t sample = (uint32_t)((uint64_t)words * 60000u / ms);
    if (sample > FLIP_WPM || sample < AWAY_WPM) {
        return false;
    }
    if (p->samples >= SETTLED && (sample > (uint32_t)p->wpm * OUTLIER || sample * OUTLIER < p->wpm)) {
        return false;
    }
    /* a running mean over the first pages (the default counts as one), then a slow average of
     * the last ten or so, so a change of book or of mood shows within a chapter */
    const int32_t target = clamp_wpm(sample);
    const int32_t weight = p->samples < 8 ? p->samples + 2 : 10;
    const int32_t next = p->wpm + (target - p->wpm) / weight;
    p->wpm = clamp_wpm((uint32_t)next);
    if (p->samples < 1000) {
        p->samples++;
    }
    return true;
}

uint32_t rd_pace_seconds(const rd_pace_t *p, uint32_t words)
{
    const uint32_t wpm = p->wpm ? p->wpm : RD_PACE_DEFAULT_WPM;
    return (uint32_t)((uint64_t)words * 60u / wpm);
}

void rd_pace_format(uint32_t seconds, char *out, size_t len)
{
    uint32_t min = (seconds + 30) / 60;
    if (min < 1) {
        min = 1;
    }
    if (min < 60) {
        snprintf(out, len, "%u min left", (unsigned)min);
    } else if (min % 60 == 0) {
        snprintf(out, len, "%u h left", (unsigned)(min / 60));
    } else {
        snprintf(out, len, "%u h %u min left", (unsigned)(min / 60), (unsigned)(min % 60));
    }
}

int32_t rd_pace_pack(const rd_pace_t *p)
{
    return (int32_t)p->wpm | ((int32_t)p->samples << 16);
}

void rd_pace_unpack(int32_t v, rd_pace_t *p)
{
    const uint32_t wpm = (uint32_t)v & 0xFFFF, n = ((uint32_t)v >> 16) & 0x7FFF;
    if (v <= 0 || wpm < RD_PACE_MIN_WPM || wpm > RD_PACE_MAX_WPM || n > 1000) {
        rd_pace_init(p);
        return;
    }
    p->wpm = (uint16_t)wpm;
    p->samples = (uint16_t)n;
}
