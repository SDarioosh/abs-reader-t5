/* The pure parts of the card's log (rd_log.c), built on the host for tests: which log level a
 * line has, taking secrets out of a line, the small RAM buffer that collects lines between two
 * writes to the card, and when the file is rotated. No ESP-IDF here. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ESP-IDF's log format ("W (1234) tag: ...", log v1, no colours): the level letter ('E', 'W',
 * 'I', 'D', 'V'), or 0 when the text isn't a log line's start. */
char rd_log_level_of(const char *fmt);

/* Takes what must never reach the card out of a line, in place: the query string and any
 * user:password@ of a URL ("https://host/path?..."), a Bearer token, and the value after
 * password, token, apikey, api_key, secret, key or authorization (= or :), each replaced by
 * "***". The line only gets shorter. */
void rd_log_scrub(char *line);

/* Appends line to buf (cap bytes, len used, no NUL kept). When it doesn't fit, the oldest
 * whole lines are dropped first, so the newest stay; a line longer than cap is cut. Returns
 * the new length. */
size_t rd_log_ring_append(char *buf, size_t cap, size_t len, const char *line, size_t line_len);

/* The file is size bytes and add more are coming: true when it should be renamed to the old
 * log first (max: the most one file holds). */
bool rd_log_should_rotate(long size, size_t add, long max);

#ifdef __cplusplus
}
#endif
