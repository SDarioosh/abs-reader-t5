/* English hyphenation (Liang's algorithm, the TeX en-us patterns compiled into flash by
 * tools/make_hyph.py). Pure C, no allocation; the layout asks it only for the word that would
 * otherwise leave a line badly stretched or cut. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Longer words (chemical names, run-together text) are left alone. */
#define RD_HYPH_MAX_WORD 40

/* Where the ASCII word w (letters only, n of them, any case) may be broken: brk[k] is true when
 * a hyphen may go between w[k-1] and w[k] (brk has n entries; brk[0] is always false). TeX's
 * en-us minimums hold: at least 2 letters before a break and 3 after. Returns how many points
 * it found (0 for words too short or too long). */
int rd_hyph_points(const char *w, int n, bool *brk);

/* The book's dc:language lets the English patterns run: English ("en", "en-GB", "eng") or no
 * language given. Other languages get only the book's own soft hyphens. */
bool rd_hyph_language_ok(const char *lang);

#ifdef __cplusplus
}
#endif
