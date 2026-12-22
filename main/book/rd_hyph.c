/* Liang's hyphenation over the compact pattern table in rd_hyph_en.h.
 *
 * A word is looked up as ".word." (dots mark its ends). For every start position, the patterns
 * whose first symbol is the letter there are scanned in sorted order; each one that matches
 * the text from that position raises the values between letters to its digits. An odd value
 * between two letters allows a break. Each group is indexed by the second symbol too, and
 * sorted, so a scan reads only patterns that share the text's next two letters and stops at the
 * first one that sorts after the text: a word costs a few dozen pattern compares. The table is
 * const data in flash (about 28 KB). */
#include "rd_hyph.h"

#include <string.h>

#include "rd_hyph_en.h"

#define LEFT_MIN 2
#define RIGHT_MIN 3

static int sym_index(char c)
{
    return c == '.' ? 0 : (c >= 'a' && c <= 'z') ? c - 'a' + 1 : -1;
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Raises vals[at + pos] for each pattern in [p, end) that matches buf from `at`; patterns are
 * sorted, so the scan stops at the first one that sorts after the text. */
static void scan(const uint8_t *p, const uint8_t *end, const char *buf, int len, int at, uint8_t *vals)
{
    while (p < end) {
        const int rest = p[0] >> 4, ndig = p[0] & 15;
        const uint8_t *letters = p + 1, *digits = p + 1 + rest;
        p = digits + ndig;
        int k = 0;
        char wc = 0;
        while (k < rest) {
            wc = at + 1 + k < len ? buf[at + 1 + k] : 0;
            if ((char)letters[k] != wc) {
                break;
            }
            k++;
        }
        if (k < rest) {
            if ((char)letters[k] > wc) {
                return; /* this and every later pattern sort after the text */
            }
            continue;
        }
        for (int d = 0; d < ndig; d++) {
            const int i = at + (digits[d] >> 4);
            const uint8_t v = digits[d] & 15;
            if (vals[i] < v) {
                vals[i] = v;
            }
        }
    }
}

/* The patterns starting at buf[at]: the one-symbol pattern, if any, then the ones whose second
 * symbol is buf[at + 1] (HYPH_SUB). buf is ".word." (len symbols). */
static void apply_at(const char *buf, int len, int at, uint8_t *vals)
{
    const int g = sym_index(buf[at]);
    if (g < 0) {
        return;
    }
    scan(HYPH_PAT + HYPH_GROUP[g], HYPH_PAT + HYPH_SUB[g][0], buf, len, at, vals);
    const int h = at + 1 < len ? sym_index(buf[at + 1]) : -1;
    if (h >= 0) {
        scan(HYPH_PAT + HYPH_SUB[g][h], HYPH_PAT + HYPH_SUB[g][h + 1], buf, len, at, vals);
    }
}

/* TeX's \hyphenation list: words the patterns get wrong. */
static bool exception(const char *low, int n, bool *brk)
{
    for (size_t e = 0; e < sizeof(HYPH_EXC) / sizeof(HYPH_EXC[0]); e++) {
        const char *x = HYPH_EXC[e];
        int k = 0;
        bool same = true;
        for (const char *q = x; *q && same; q++) {
            if (*q == '-') {
                continue;
            }
            same = k < n && low[k] == *q;
            k++;
        }
        if (!same || k != n) {
            continue;
        }
        k = 0;
        for (const char *q = x; *q; q++) {
            if (*q == '-') {
                brk[k] = true;
            } else {
                k++;
            }
        }
        return true;
    }
    return false;
}

int rd_hyph_points(const char *w, int n, bool *brk)
{
    if (n <= 0) {
        return 0;
    }
    memset(brk, 0, (size_t)n * sizeof(bool));
    if (n < LEFT_MIN + RIGHT_MIN || n > RD_HYPH_MAX_WORD) {
        return 0;
    }
    char buf[RD_HYPH_MAX_WORD + 2];
    buf[0] = '.';
    for (int k = 0; k < n; k++) {
        const char c = lower(w[k]);
        if (c < 'a' || c > 'z') {
            return 0;
        }
        buf[k + 1] = c;
    }
    buf[n + 1] = '.';
    if (!exception(buf + 1, n, brk)) {
        uint8_t vals[RD_HYPH_MAX_WORD + 3] = {0};
        const int len = n + 2;
        for (int i = 0; i < len; i++) {
            apply_at(buf, len, i, vals);
        }
        /* vals[j] sits between buf[j-1] and buf[j]: a break before w[k] is vals[k + 1] */
        for (int k = 1; k < n; k++) {
            brk[k] = vals[k + 1] & 1;
        }
    }
    int count = 0;
    for (int k = 0; k < n; k++) {
        if (k < LEFT_MIN || k > n - RIGHT_MIN) {
            brk[k] = false;
        }
        count += brk[k];
    }
    return count;
}

bool rd_hyph_language_ok(const char *lang)
{
    if (!lang || !lang[0]) {
        return true;
    }
    const char a = lower(lang[0]), b = lang[1] ? lower(lang[1]) : 0;
    if (a != 'e' || b != 'n') {
        /* "und" (undetermined) is as good as no language */
        return lower(lang[0]) == 'u' && lang[1] && lower(lang[1]) == 'n' && lang[2] && lower(lang[2]) == 'd' &&
               !lang[3];
    }
    const char c = lang[2];
    return c == 0 || c == '-' || c == '_' || (lower(c) == 'g' && !lang[3]); /* en, en-US, en_GB, eng */
}
