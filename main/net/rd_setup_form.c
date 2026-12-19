/* See rd_setup_form.h. Pure C. */
#include "rd_setup_form.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const char CODE_CHARS[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool rd_form_get(const char *body, const char *name, char *out, size_t len)
{
    if (!out || len == 0) return false;
    out[0] = '\0';
    if (!body || !name || !*name) return false;
    const size_t nl = strlen(name);
    const char *p = body;
    while (*p) {
        const char *end = strchr(p, '&');
        if (!end) end = p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        const char *kend = eq ? eq : end;
        if ((size_t)(kend - p) == nl && memcmp(p, name, nl) == 0) {
            size_t o = 0;
            for (const char *v = eq ? eq + 1 : end; v < end; v++) {
                char c = *v;
                if (c == '+') {
                    c = ' ';
                } else if (c == '%') {
                    if (end - v < 3) goto bad; /* fewer than two hex digits left */
                    const int hi = hexval(v[1]), lo = hexval(v[2]);
                    if (hi < 0 || lo < 0) goto bad;
                    c = (char)(hi * 16 + lo);
                    if (c == '\0') goto bad;
                    v += 2;
                }
                if (o + 1 >= len) goto bad;
                out[o++] = c;
            }
            out[o] = '\0';
            return true;
        bad:
            memset(out, 0, len); /* a half-decoded key doesn't linger */
            return false;
        }
        p = *end ? end + 1 : end;
    }
    return false;
}

const char *rd_apikey_problem(const char *key, size_t max_len)
{
    if (!key || !*key) return "The key is empty. Paste the API key from Audiobookshelf.";
    const size_t n = strlen(key);
    if (strpbrk(key, " \t\r\n\"'")) return "That doesn't look like an API key: it is one long token with no spaces.";
    if (n < 16) return "That key is too short to be an Audiobookshelf API key.";
    if (n >= max_len) return "That key is too long for the reader.";
    for (const char *p = key; *p; p++) {
        if ((unsigned char)*p < 0x21 || (unsigned char)*p > 0x7e) {
            return "That doesn't look like an API key: it has characters a key doesn't use.";
        }
    }
    return NULL;
}

char *rd_setup_trim(char *s)
{
    if (!s) return s;
    size_t start = strspn(s, " \t\r\n");
    size_t len = strlen(s + start);
    while (len > 0 && strchr(" \t\r\n", s[start + len - 1])) len--;
    memmove(s, s + start, len);
    s[len] = '\0';
    return s;
}

const char *rd_server_problem(const char *in, char *out, size_t out_len)
{
    if (!out || out_len == 0) return "no room";
    out[0] = '\0';
    char tmp[512];
    if (!in || strlen(in) >= sizeof(tmp)) return "That address is too long.";
    snprintf(tmp, sizeof(tmp), "%s", in);
    rd_setup_trim(tmp);
    if (!tmp[0]) return "Type the server's address, as you open it in a browser.";
    if (strpbrk(tmp, " \t\r\n\"'<>\\")) return "The server address can't have spaces or quotes in it.";
    const bool has_scheme = strncmp(tmp, "http://", 7) == 0 || strncmp(tmp, "https://", 8) == 0;
    if (!has_scheme && strstr(tmp, "://")) return "The server address must start with https:// or http://.";
    char *host = has_scheme ? strstr(tmp, "://") + 3 : tmp;
    size_t len = strlen(host); /* a trailing "/" goes, as abs_normalize_url drops it */
    while (len > 0 && host[len - 1] == '/') host[--len] = '\0';
    if (!*host || *host == '/' || *host == ':' || *host == '?' || *host == '#') {
        return "The server address has no host name.";
    }
    const int n = snprintf(out, out_len, "%s%s", has_scheme ? "" : "https://", tmp);
    if (n < 0 || (size_t)n >= out_len) {
        out[0] = '\0';
        return "That address is too long.";
    }
    return NULL;
}

void rd_setup_code_make(uint32_t (*rnd)(void), char out[RD_SETUP_CODE_LEN + 1])
{
    const uint32_t nchars = (uint32_t)(sizeof(CODE_CHARS) - 1);
    for (int i = 0; i < RD_SETUP_CODE_LEN; i++) {
        uint32_t v;
        do {
            v = rnd();
        } while (v >= UINT32_MAX - (UINT32_MAX % nchars)); /* no bias towards the first letters */
        out[i] = CODE_CHARS[v % nchars];
    }
    out[RD_SETUP_CODE_LEN] = '\0';
}

bool rd_setup_code_eq(const char *given, const char *expected)
{
    if (!given || !expected) return false;
    const size_t ne = strlen(expected), ng = strlen(given);
    unsigned diff = ng != ne;
    for (size_t i = 0; i < ne; i++) { /* the same work whatever matches */
        const char g = i < ng ? given[i] : '\0';
        diff |= (unsigned)(toupper((unsigned char)g) ^ toupper((unsigned char)expected[i]));
    }
    return ne > 0 && diff == 0;
}

char *rd_html_escape(const char *s, char *out, size_t len)
{
    if (!out || len == 0) return out;
    size_t o = 0;
    for (; s && *s; s++) {
        const char *rep = NULL;
        switch (*s) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&#39;"; break;
        default: break;
        }
        const size_t n = rep ? strlen(rep) : 1;
        if (o + n >= len) break;
        if (rep) {
            memcpy(out + o, rep, n);
        } else {
            out[o] = *s;
        }
        o += n;
    }
    out[o] = '\0';
    return out;
}
