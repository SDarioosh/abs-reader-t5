/* Server clock offset from HTTP Date headers (abs-reader's ServerClock / ClockOffsets). */
#include "rd_sync.h"

bool rd_clock_record(rd_clock_t *c, int64_t server_ms, int64_t local_ms)
{
    /* Date has one-second resolution: the true server time is on average 0.5 s later. */
    int64_t estimate = server_ms + 500 - local_ms;
    bool had = c->known;
    int64_t previous = c->offset_ms;
    c->offset_ms = estimate;
    c->known = true;
    int64_t diff = previous - estimate;
    if (diff < 0) diff = -diff;
    /* Persist only real changes, not sub-second jitter, to keep NVS writes rare. */
    return !had || diff > 1000;
}

int64_t rd_clock_to_server(const rd_clock_t *c, int64_t local_ms)
{
    return local_ms + (c && c->known ? c->offset_ms : 0);
}
