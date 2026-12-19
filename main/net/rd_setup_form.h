/* The pure parts of setting the reader up from a phone (net/rd_setup_http.c) and over the USB
 * console ("apikey"): reading an HTML form's fields, checking an API key and a server address
 * before they are stored, the one-time setup code and HTML escaping. No ESP-IDF; host-tested
 * (test/setup). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Characters of the one-time code shown on the reader and carried in the QR code's address:
 * upper case and digits without the look-alikes 0/O and 1/I/L, so it can also be typed. */
#define RD_SETUP_CODE_LEN 6

/* Value of field `name` in an application/x-www-form-urlencoded body (or a URL's query, after
 * the "?"), %-decoded and with '+' as a space. true when the field is there and fits in out
 * (len includes the NUL); a field that doesn't fit, or has a NUL or a bad %-escape, is false.
 * out is "" on false. */
bool rd_form_get(const char *body, const char *name, char *out, size_t len);

/* NULL when key can be stored as the reader's API key, else a one-line reason for the person
 * setting it up. An ABS API key is one long token: at least 16 characters, shorter than
 * max_len, no spaces or quotes. Surrounding spaces count against it: trim first
 * (rd_setup_trim). */
const char *rd_apikey_problem(const char *key, size_t max_len);

/* Normalize a server address as abs_normalize_url does (adds "https://" when there is no
 * scheme, drops a trailing "/") into out. NULL when it can be used, else a one-line reason:
 * empty, no host, spaces or quotes inside, or too long for out. */
const char *rd_server_problem(const char *in, char *out, size_t out_len);

/* Trim spaces, tabs and line ends from both ends, in place. Returns s. */
char *rd_setup_trim(char *s);

/* A new code from rnd() (esp_random on the reader): RD_SETUP_CODE_LEN characters + NUL. */
void rd_setup_code_make(uint32_t (*rnd)(void), char out[RD_SETUP_CODE_LEN + 1]);
/* Compares a typed or scanned code with the reader's, in the same time whatever matches,
 * ignoring case. */
bool rd_setup_code_eq(const char *given, const char *expected);

/* HTML-escapes s (& < > " ') into out, cut to fit. Returns out. */
char *rd_html_escape(const char *s, char *out, size_t len);

#ifdef __cplusplus
}
#endif
