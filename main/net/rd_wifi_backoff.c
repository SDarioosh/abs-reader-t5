#include "rd_wifi_backoff.h"

int64_t rd_wifi_backoff_wait_ms(int fails)
{
    if (fails <= 0) {
        return 0;
    }
    int64_t ms = BACKOFF_FIRST_MS;
    for (int i = 1; i < fails && ms < BACKOFF_MAX_MS; i++) {
        ms *= 2;
    }
    return ms < BACKOFF_MAX_MS ? ms : BACKOFF_MAX_MS;
}

void rd_wifi_backoff_failed(rd_wifi_backoff_t *b, int64_t now_ms)
{
    if (b->fails < 1000) {
        b->fails++;
    }
    b->until_ms = now_ms + rd_wifi_backoff_wait_ms(b->fails);
}

void rd_wifi_backoff_ok(rd_wifi_backoff_t *b)
{
    b->fails = 0;
    b->until_ms = 0;
}

bool rd_wifi_backoff_skip(const rd_wifi_backoff_t *b, int64_t now_ms)
{
    return b->fails > 0 && now_ms < b->until_ms;
}
