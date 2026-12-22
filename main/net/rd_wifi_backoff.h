/* When automatic server work may switch the radio on (rd_wifi.c). Pure C; host-tested
 * (test/power).
 *
 * Reading away from any saved network, the reader's own background work (the position push
 * every few minutes while pages turn, the pull when a book opens, the library's covers) would
 * switch the radio on and look for the networks again and again: each try scans every
 * channel for each saved network, a few seconds of the radio's highest current. So after a
 * try that joins nothing, automatic work skips Wi-Fi for a while, longer after each failed
 * try (BACKOFF_FIRST_MS, doubling, at most BACKOFF_MAX_MS). Anything the user asks for
 * (opening the library, Sync now, a download) always tries, and a success clears the wait.
 * The push before deep sleep still tries once (it is bounded, and the next wake starts with a
 * clear wait anyway: this lives in RAM). Skipped work isn't lost: a position stays marked
 * unsent and goes with the next push. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BACKOFF_FIRST_MS (5LL * 60 * 1000)
#define BACKOFF_MAX_MS (60LL * 60 * 1000)

typedef struct {
    int fails;        /* tries in a row that joined nothing */
    int64_t until_ms; /* automatic work skips Wi-Fi until then */
} rd_wifi_backoff_t;

void rd_wifi_backoff_failed(rd_wifi_backoff_t *b, int64_t now_ms);
void rd_wifi_backoff_ok(rd_wifi_backoff_t *b);
/* Automatic work at now_ms: true = don't switch the radio on. */
bool rd_wifi_backoff_skip(const rd_wifi_backoff_t *b, int64_t now_ms);
/* The wait after `fails` failed tries in a row (0 for none). */
int64_t rd_wifi_backoff_wait_ms(int fails);

#ifdef __cplusplus
}
#endif
