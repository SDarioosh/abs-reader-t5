/* The pure parts of updates (rd_ota.c), built on the host for tests: the release's checksum
 * file, its notes shortened for the Install dialog, the addresses of the files that sit next
 * to the image, and which of two versions is newer. No ESP-IDF here. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_OTA_SHA_SUFFIX ".sha256" /* abs_reader_t5.bin.sha256: "sha256sum" output */
#define RD_OTA_NOTES_SUFFIX ".notes" /* abs_reader_t5.bin.notes: the CHANGELOG section */

/* The address of a file published next to the image: url with suffix added to its path (a
 * query string, if any, stays at the end). 0, or -1 when it doesn't fit. */
int rd_ota_sibling_url(const char *url, const char *suffix, char *out, size_t len);

/* A checksum file as sha256sum writes it ("<64 hex digits>  abs_reader_t5.bin"), or the bare
 * digits; upper or lower case, surrounding white space allowed. 0 and the 32 bytes in out,
 * or -1 for anything else (an HTML error page, a short or damaged file). */
int rd_ota_parse_sha256(const char *text, size_t len, uint8_t out[32]);
/* Compares every byte (no early exit). */
bool rd_ota_sha_equal(const uint8_t a[32], const uint8_t b[32]);
/* 64 lower-case hex digits and a NUL. */
void rd_ota_sha_hex(const uint8_t h[32], char out[65]);

/* A CHANGELOG section (Markdown bullets) as one short plain paragraph for the dialog: the first
 * sentence of each item, markup and links removed, items joined until max_chars would be
 * passed; when items had to be left out it ends with " And more." if that fits, and a first
 * item longer than max_chars is cut at a word with an ellipsis. Cuts never split a UTF-8
 * character. Returns the length written (0: nothing usable, out is ""). */
size_t rd_ota_notes_shorten(const char *md, size_t md_len, char *out, size_t out_len, size_t max_chars);

/* Dotted versions ("0.2.10", "v0.3.0", "0.3.0-test"): > 0 when a is newer than b, < 0 when
 * older, 0 when the same. Numbers compare as numbers; a suffix after the numbers ("-test",
 * "-rc1") makes a version older than the same numbers without one. */
int rd_ota_version_cmp(const char *a, const char *b);

#ifdef __cplusplus
}
#endif
