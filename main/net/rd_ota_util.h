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

/* A small file published next to the image, collected as it arrives (rd_ota.c fetch_small):
 * buf of cap bytes (one kept for a NUL), len of it used. */
typedef struct {
    char *buf;
    size_t len, cap;
    bool too_big; /* more came than fits */
} rd_ota_small_t;
/* n bytes of the final answer's body (not a redirect's). */
void rd_ota_small_add(rd_ota_small_t *b, const char *data, size_t n);
/* The answer is complete with HTTP status `status`; suffix says which file it is. Returns its
 * length (buf NUL-terminated), 0 when the server has none (404: an older release), -1 when it
 * can't be used. A file that didn't fit is -1, except the release notes: their start, up to
 * the last whole line that fitted. */
int rd_ota_small_end(rd_ota_small_t *b, int status, const char *suffix);

/* A CHANGELOG section (Markdown bullets) as one short plain paragraph for the dialog: the first
 * sentence of each item, markup and links removed, items joined until max_chars would be
 * passed; when items had to be left out it ends with " And more." if that fits, and a first
 * item longer than max_chars is cut at a word with an ellipsis. Cuts never split a UTF-8
 * character. Returns the length written (0: nothing usable, out is ""). */
size_t rd_ota_notes_shorten(const char *md, size_t md_len, char *out, size_t out_len, size_t max_chars);

/* Dotted versions ("0.2.10", "v0.3.0", "0.3.0-test"): > 0 when a is newer than b, < 0 when
 * older, 0 when the same. Numbers compare as numbers; a suffix after the numbers ("-test",
 * "-rc1") makes a version older than the same numbers without one; two suffixes compare as
 * text with their digit runs as numbers ("-rc10" is newer than "-rc9"). */
int rd_ota_version_cmp(const char *a, const char *b);

/* ---- the dictionary published next to the image (rd_ota_dict_install) ----
 * abs_reader_t5.bin.dict lists the dictionary's files as sha256sum writes them, one per line
 * ("<64 hex digits>  wordnet.idx"); the files sit in the same folder as the image. */
#define RD_OTA_DICT_SUFFIX ".dict"
#define RD_OTA_DICT_MAX_FILES 8
#define RD_OTA_DICT_NAME_MAX 48

typedef struct {
    char name[RD_OTA_DICT_NAME_MAX]; /* a plain file name: letters, digits, '.', '_', '-' */
    uint8_t sha[32];
} rd_ota_dict_file_t;

/* Parses the list into out (at most max files), the .ifo moved to the end so it is written
 * last (the reader sees a dictionary only once its .ifo is there). Blank lines are skipped.
 * Returns the number of files, or -1 when anything is off: a line that isn't "<sha>  <name>",
 * a name with a path, a leading '.' or other characters, the same name twice, more than max
 * files, or not exactly one .ifo. */
int rd_ota_dict_parse(const char *text, size_t len, rd_ota_dict_file_t *out, int max);

/* The address of name in the folder of url (the image's): the last path segment replaced, a
 * query string dropped (a signed address is for one file). 0, or -1 when it doesn't fit. */
int rd_ota_neighbour_url(const char *url, const char *name, char *out, size_t len);

#ifdef __cplusplus
}
#endif
