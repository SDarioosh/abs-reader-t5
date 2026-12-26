/* The pure parts of updates: rd_ota_util.h. */
#include "rd_ota_util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int rd_ota_sibling_url(const char *url, const char *suffix, char *out, size_t len)
{
    if (!url || !suffix || !out || len == 0) {
        return -1;
    }
    const char *q = strpbrk(url, "?#");
    const size_t path = q ? (size_t)(q - url) : strlen(url);
    const int n = snprintf(out, len, "%.*s%s%s", (int)path, url, suffix, q ? q : "");
    if (n < 0 || (size_t)n >= len) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int rd_ota_parse_sha256(const char *text, size_t len, uint8_t out[32])
{
    if (!text || !out) {
        return -1;
    }
    size_t i = 0;
    while (i < len && isspace((unsigned char)text[i])) {
        i++;
    }
    if (len - i < 64) {
        return -1;
    }
    for (int k = 0; k < 32; k++) {
        const int hi = hexval(text[i + 2 * k]), lo = hexval(text[i + 2 * k + 1]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[k] = (uint8_t)(hi << 4 | lo);
    }
    i += 64;
    /* The digits end there: a 65th hex digit means it isn't a SHA-256. */
    if (i < len && !isspace((unsigned char)text[i]) && text[i] != '\0') {
        return -1;
    }
    return 0;
}

bool rd_ota_sha_equal(const uint8_t a[32], const uint8_t b[32])
{
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

void rd_ota_sha_hex(const uint8_t h[32], char out[65])
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i] = digits[h[i] >> 4];
        out[2 * i + 1] = digits[h[i] & 15];
    }
    out[64] = '\0';
}

/* ---- the small files next to the image ---- */

void rd_ota_small_add(rd_ota_small_t *b, const char *data, size_t n)
{
    if (!b || !b->buf || !data) {
        return;
    }
    size_t take = n;
    if (b->len + n >= b->cap) {
        b->too_big = true;
        take = b->cap > b->len + 1 ? b->cap - 1 - b->len : 0; /* the start is kept */
    }
    memcpy(b->buf + b->len, data, take);
    b->len += take;
}

int rd_ota_small_end(rd_ota_small_t *b, int status, const char *suffix)
{
    if (!b || !b->buf || b->cap == 0) {
        return -1;
    }
    if (status == 404) {
        return 0;
    }
    if (status < 200 || status >= 300) {
        return -1;
    }
    if (b->too_big) {
        /* Release notes longer than the buffer still have their start, which is all the
         * Install dialog shows: kept up to the last whole line. A checksum or a file list cut
         * short is damaged. */
        if (!suffix || strcmp(suffix, RD_OTA_NOTES_SUFFIX) != 0) {
            return -1;
        }
        while (b->len > 0 && b->buf[b->len - 1] != '\n') {
            b->len--;
        }
        if (b->len == 0) {
            return -1;
        }
    }
    b->buf[b->len] = '\0';
    return (int)b->len;
}

/* ---- the dictionary next to the image ---- */

static bool dict_name_ok(const char *n, size_t len)
{
    if (len == 0 || len >= RD_OTA_DICT_NAME_MAX || n[0] == '.') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        const char c = n[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool is_ifo(const char *n)
{
    const size_t l = strlen(n);
    return l > 4 && strcmp(n + l - 4, ".ifo") == 0;
}

int rd_ota_dict_parse(const char *text, size_t len, rd_ota_dict_file_t *out, int max)
{
    if (!text || !out || max <= 0) {
        return -1;
    }
    int n = 0, ifo = -1;
    size_t i = 0;
    while (i < len && text[i] != '\0') {
        size_t e = i;
        while (e < len && text[e] != '\n' && text[e] != '\0') {
            e++;
        }
        size_t a = i, b = e;
        while (a < b && isspace((unsigned char)text[a])) a++;
        while (b > a && isspace((unsigned char)text[b - 1])) b--;
        i = e < len && text[e] == '\n' ? e + 1 : e;
        if (a == b) {
            continue;
        }
        if (n >= max || b - a < 66) {
            return -1;
        }
        rd_ota_dict_file_t f;
        if (rd_ota_parse_sha256(text + a, 64, f.sha) != 0 || !isspace((unsigned char)text[a + 64])) {
            return -1;
        }
        size_t s = a + 64;
        while (s < b && isspace((unsigned char)text[s])) s++;
        if (s < b && text[s] == '*') {
            s++; /* sha256sum's binary-mode mark */
        }
        if (!dict_name_ok(text + s, b - s)) {
            return -1;
        }
        memcpy(f.name, text + s, b - s);
        f.name[b - s] = '\0';
        for (int k = 0; k < n; k++) {
            if (strcmp(out[k].name, f.name) == 0) {
                return -1;
            }
        }
        if (is_ifo(f.name)) {
            if (ifo >= 0) {
                return -1;
            }
            ifo = n;
        }
        out[n++] = f;
    }
    if (ifo < 0) {
        return -1;
    }
    const rd_ota_dict_file_t f = out[ifo];
    memmove(&out[ifo], &out[ifo + 1], (size_t)(n - ifo - 1) * sizeof(out[0]));
    out[n - 1] = f;
    return n;
}

int rd_ota_neighbour_url(const char *url, const char *name, char *out, size_t len)
{
    if (!url || !name || !out || len == 0) {
        return -1;
    }
    const char *q = strpbrk(url, "?#");
    const size_t path = q ? (size_t)(q - url) : strlen(url);
    const char *scheme = strstr(url, "://");
    const char *host = scheme && (size_t)(scheme - url) < path ? scheme + 3 : url;
    size_t slash = path;
    while (slash > (size_t)(host - url) && url[slash - 1] != '/') {
        slash--;
    }
    if (slash <= (size_t)(host - url)) {
        out[0] = '\0';
        return -1; /* no path: nowhere to put the name */
    }
    const int n = snprintf(out, len, "%.*s%s", (int)slash, url, name);
    if (n < 0 || (size_t)n >= len) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

/* ---- release notes ---- */

/* One item's text without Markdown: **, __, ` dropped, [text](link) -> text, a bare link
 * dropped, an em or en dash between words -> a comma, runs of spaces -> one. */
static void clean_item(const char *in, char *out, size_t len)
{
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < len;) {
        if ((in[i] == '*' && in[i + 1] == '*') || (in[i] == '_' && in[i + 1] == '_')) {
            i += 2;
            continue;
        }
        if (in[i] == '`') {
            i++;
            continue;
        }
        if (in[i] == '[') {
            const char *close = strstr(in + i, "](");
            const char *end = close ? strchr(close, ')') : NULL;
            if (close && end) {
                for (const char *p = in + i + 1; p < close && o + 1 < len; p++) {
                    out[o++] = *p;
                }
                i = (size_t)(end + 1 - in);
                continue;
            }
        }
        if (strncmp(in + i, "http://", 7) == 0 || strncmp(in + i, "https://", 8) == 0) {
            while (in[i] && in[i] != ' ' && in[i] != ')') {
                i++;
            }
            continue;
        }
        /* U+2014 and U+2013: " - " style asides read as a comma here */
        if ((unsigned char)in[i] == 0xE2 && (unsigned char)in[i + 1] == 0x80 &&
            ((unsigned char)in[i + 2] == 0x94 || (unsigned char)in[i + 2] == 0x93)) {
            while (o > 0 && out[o - 1] == ' ') {
                o--;
            }
            out[o++] = ',';
            i += 3;
            continue;
        }
        const char c = in[i++];
        if (c == ' ' || c == '\t') {
            if (o > 0 && out[o - 1] != ' ') {
                out[o++] = ' ';
            }
            continue;
        }
        out[o++] = c;
    }
    while (o > 0 && out[o - 1] == ' ') {
        o--;
    }
    out[o] = '\0';
}

/* A '.', '!' or '?' at p ends a sentence: a space and a capital, digit or non-ASCII letter
 * follow, and the word it ends has no other full stop ("e.g. after", "v0.3.0 is" go on). */
static bool sentence_end(const char *s, const char *p)
{
    if ((*p != '.' && *p != '!' && *p != '?') || p[1] != ' ') {
        return false;
    }
    const unsigned char next = (unsigned char)p[2];
    if (!(isupper(next) || isdigit(next) || next >= 0x80)) {
        return false;
    }
    for (const char *w = p - 1; w >= s && *w != ' '; w--) {
        if (*w == '.') {
            return false;
        }
    }
    return true;
}

/* The first sentence of an item; always ends with a full stop. */
static void first_sentence(char *s, size_t cap)
{
    for (char *p = s; *p; p++) {
        if (sentence_end(s, p)) {
            p[1] = '\0';
            break;
        }
    }
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ':' || s[n - 1] == ';' || s[n - 1] == ',')) {
        s[--n] = '\0';
    }
    if (n > 0 && s[n - 1] != '.' && s[n - 1] != '!' && s[n - 1] != '?' && n + 1 < cap) {
        s[n] = '.';
        s[n + 1] = '\0';
    }
}

/* Cut s to at most max bytes at a space (or a character boundary when one word is longer),
 * then add an ellipsis. */
static void cut_words(char *s, size_t max)
{
    if (strlen(s) <= max) {
        return;
    }
    const size_t ell = 3; /* U+2026 */
    size_t n = max > ell ? max - ell : 0;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) {
        n--;
    }
    size_t sp = n;
    while (sp > 0 && s[sp] != ' ') {
        sp--;
    }
    if (sp > n / 2) {
        n = sp;
    }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == ',' || s[n - 1] == ';')) {
        n--;
    }
    memcpy(s + n, "\xe2\x80\xa6", 4);
}

static bool is_bullet(const char *line, size_t *skip)
{
    size_t i = 0;
    while (line[i] == ' ') {
        i++;
    }
    if ((line[i] == '-' || line[i] == '*' || line[i] == '+') && line[i + 1] == ' ') {
        *skip = i + 2;
        return true;
    }
    size_t d = i;
    while (isdigit((unsigned char)line[d])) {
        d++;
    }
    if (d > i && (line[d] == '.' || line[d] == ')') && line[d + 1] == ' ') {
        *skip = d + 2;
        return true;
    }
    return false;
}

#define ITEM_MAX 600
#define MORE " And more."

/* Adds the finished item to out (budget max), or tells the caller to stop. */
static bool emit(char *item, char *out, size_t out_len, size_t max, size_t *o, bool *left_out)
{
    char clean[ITEM_MAX];
    clean_item(item, clean, sizeof(clean));
    item[0] = '\0';
    first_sentence(clean, sizeof(clean));
    if (!clean[0] || strcmp(clean, ".") == 0) {
        return true;
    }
    const size_t room = (max < out_len ? max : out_len - 1);
    const size_t sep = *o ? 1 : 0;
    if (*o == 0) {
        cut_words(clean, room);
    } else if (*o + sep + strlen(clean) > room) {
        *left_out = true;
        return false;
    }
    if (sep) {
        out[(*o)++] = ' ';
    }
    const size_t n = strlen(clean);
    memcpy(out + *o, clean, n);
    *o += n;
    out[*o] = '\0';
    return true;
}

size_t rd_ota_notes_shorten(const char *md, size_t md_len, char *out, size_t out_len, size_t max_chars)
{
    if (!out || out_len == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!md) {
        return 0;
    }
    char item[ITEM_MAX] = "";
    size_t o = 0;
    bool left_out = false, stopped = false, fence = false;
    size_t i = 0;
    while (i < md_len && md[i] && !stopped) {
        size_t e = i;
        while (e < md_len && md[e] && md[e] != '\n') {
            e++;
        }
        char line[ITEM_MAX];
        size_t ll = e - i < sizeof(line) - 1 ? e - i : sizeof(line) - 1;
        memcpy(line, md + i, ll);
        line[ll] = '\0';
        if (ll && line[ll - 1] == '\r') {
            line[--ll] = '\0';
        }
        i = e < md_len && md[e] ? e + 1 : e;
        size_t lead = 0;
        while (line[lead] == ' ' || line[lead] == '\t') {
            lead++;
        }
        if (strncmp(line + lead, "```", 3) == 0) {
            fence = !fence;
            continue;
        }
        size_t skip = 0;
        const bool blank = line[lead] == '\0';
        if (fence || line[lead] == '#' || line[lead] == '|' || line[lead] == '>') {
            continue; /* code, headings, tables and quotes don't shorten well */
        }
        if (blank || is_bullet(line, &skip)) {
            if (item[0] && !emit(item, out, out_len, max_chars, &o, &left_out)) {
                stopped = true;
                break;
            }
            if (blank) {
                continue;
            }
            snprintf(item, sizeof(item), "%s", line + skip);
            continue;
        }
        /* a continuation of the item (or a plain paragraph line) */
        const size_t il = strlen(item);
        snprintf(item + il, sizeof(item) - il, "%s%s", il ? " " : "", line + lead);
    }
    if (!stopped && item[0]) {
        emit(item, out, out_len, max_chars, &o, &left_out);
    }
    if (left_out && o + strlen(MORE) <= max_chars && o + strlen(MORE) < out_len) {
        memcpy(out + o, MORE, strlen(MORE) + 1);
        o += strlen(MORE);
    }
    return o;
}

/* ---- versions ---- */

int rd_ota_version_cmp(const char *a, const char *b)
{
    a = a ? a : "";
    b = b ? b : "";
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    for (;;) {
        const bool da = isdigit((unsigned char)*a), db = isdigit((unsigned char)*b);
        if (!da || !db) {
            /* numbers ran out on one side: more numbers is newer ("0.3" < "0.3.1") */
            if (da != db) {
                return da ? 1 : -1;
            }
            break;
        }
        char *ea, *eb;
        const unsigned long na = strtoul(a, &ea, 10), nb = strtoul(b, &eb, 10);
        if (na != nb) {
            return na > nb ? 1 : -1;
        }
        a = ea;
        b = eb;
        const bool dot_a = *a == '.' && isdigit((unsigned char)a[1]);
        const bool dot_b = *b == '.' && isdigit((unsigned char)b[1]);
        if (dot_a != dot_b) {
            return dot_a ? 1 : -1;
        }
        if (!dot_a) {
            break;
        }
        a++;
        b++;
    }
    /* same numbers: a suffix ("-test", "-rc1") is a pre-release, older than none */
    const bool sa = *a != '\0', sb = *b != '\0';
    if (sa != sb) {
        return sa ? -1 : 1;
    }
    /* two suffixes: as text, but a run of digits as its number ("-rc10" after "-rc9") */
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            size_t la = 0, lb = 0;
            while (isdigit((unsigned char)a[la])) la++;
            while (isdigit((unsigned char)b[lb])) lb++;
            if (la != lb) {
                return la > lb ? 1 : -1; /* more digits (no leading zeros): the bigger number */
            }
            const int c = strncmp(a, b, la);
            if (c != 0) {
                return c > 0 ? 1 : -1;
            }
            a += la;
            b += lb;
            continue;
        }
        if (*a != *b) {
            return (unsigned char)*a > (unsigned char)*b ? 1 : -1;
        }
        a++;
        b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}
