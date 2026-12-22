/* The pure parts of the card's log: rd_log_util.h. */
#include "rd_log_util.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

char rd_log_level_of(const char *fmt)
{
    if (!fmt || !strchr("EWIDV", fmt[0]) || fmt[0] == '\0' || fmt[1] != ' ' || fmt[2] != '(') {
        return 0;
    }
    return fmt[0];
}

static bool ends_value(char c)
{
    return c == '\0' || c == ' ' || c == '"' || c == '\'' || c == ',' || c == '&' || c == '}' ||
           c == ')' || c == ';' || c == '\n' || c == '\r';
}

/* Replaces line[from, to) by "***" (only when that makes it shorter or equal). */
static void mask(char *line, size_t from, size_t to)
{
    if (to <= from) {
        return;
    }
    const size_t n = to - from < 3 ? to - from : 3;
    memmove(line + from + n, line + to, strlen(line + to) + 1);
    memset(line + from, '*', n);
}

static size_t url_end(const char *s, size_t i)
{
    while (s[i] && !isspace((unsigned char)s[i]) && s[i] != '"' && s[i] != '\'' && s[i] != ')' && s[i] != '>') {
        /* "...?a=1: HTTP 500": punctuation before a space ends the sentence, not the URL */
        if (strchr(",;:.", s[i]) && (s[i + 1] == '\0' || isspace((unsigned char)s[i + 1]))) {
            break;
        }
        i++;
    }
    return i;
}

static void scrub_urls(char *line)
{
    for (char *p = strstr(line, "://"); p; p = strstr(p, "://")) {
        const size_t host = (size_t)(p - line) + 3;
        size_t end = url_end(line, host);
        for (size_t k = host; k < end && line[k] != '/'; k++) {
            if (line[k] == '@') { /* user:password@host */
                mask(line, host, k);
                end = url_end(line, host);
                break;
            }
        }
        for (size_t k = host; k < end; k++) {
            if (line[k] == '?' || line[k] == '#') {
                if (k + 1 < end) {
                    mask(line, k + 1, end);
                    end = url_end(line, host);
                }
                break;
            }
        }
        p = line + end;
    }
}

/* strcasestr, which isn't in every C library's default view. */
static char *find_nocase(char *hay, const char *needle)
{
    const size_t n = strlen(needle);
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, n) == 0) {
            return hay;
        }
    }
    return NULL;
}

static void scrub_keys(char *line)
{
    static const char *const keys[] = {"authorization", "password", "api_key", "apikey", "secret",
                                        "token", "key"};
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
        const size_t kl = strlen(keys[k]);
        for (char *p = line; (p = find_nocase(p, keys[k])) != NULL; p += kl) {
            char *v = p + kl;
            if (*v == '"' || *v == '\'') {
                v++;
            }
            while (*v == ' ') {
                v++;
            }
            if (*v != '=' && *v != ':') {
                continue;
            }
            v++;
            while (*v == ' ' || *v == '"' || *v == '\'') {
                v++;
            }
            if (strncasecmp(v, "bearer ", 7) == 0) {
                v += 7;
            }
            char *e = v;
            while (!ends_value(*e)) {
                e++;
            }
            if (e > v && strncmp(v, "***", 3) != 0) {
                mask(line, (size_t)(v - line), (size_t)(e - line));
            }
        }
    }
    for (char *p = line; (p = find_nocase(p, "bearer ")) != NULL; p += 7) {
        char *v = p + 7, *e = v;
        while (!ends_value(*e)) {
            e++;
        }
        if (e > v && strncmp(v, "***", 3) != 0) {
            mask(line, (size_t)(v - line), (size_t)(e - line));
        }
    }
}

void rd_log_scrub(char *line)
{
    if (line) {
        scrub_urls(line);
        scrub_keys(line);
    }
}

size_t rd_log_ring_append(char *buf, size_t cap, size_t len, const char *line, size_t line_len)
{
    if (!buf || cap == 0 || !line) {
        return len;
    }
    if (line_len > cap) {
        line_len = cap; /* the newest line alone, cut */
    }
    if (len > cap) {
        len = cap;
    }
    if (len + line_len > cap) {
        /* drop whole lines from the front until the new one fits */
        const size_t need = len + line_len - cap;
        size_t cut = need;
        while (cut < len && buf[cut - 1] != '\n') {
            cut++;
        }
        if (cut >= len) {
            len = 0;
        } else {
            memmove(buf, buf + cut, len - cut);
            len -= cut;
        }
    }
    memcpy(buf + len, line, line_len);
    return len + line_len;
}

bool rd_log_should_rotate(long size, size_t add, long max)
{
    return size > 0 && size + (long)add > max;
}
