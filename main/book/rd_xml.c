/* A small, forgiving XML/XHTML tokenizer: tags, text, CDATA; comments, doctypes and
 * processing instructions are skipped. It never fails: a stray '<' is text, an unterminated
 * tag ends the document. Entities (XML, HTML named, numeric) are decoded on demand. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "rd_book_internal.h"

void rd_xml_init(rd_xml_t *x, const char *buf, size_t len)
{
    memset(x, 0, sizeof(*x));
    x->p = buf;
    x->end = buf + len;
    /* UTF-8 byte order mark */
    if (len >= 3 && (uint8_t)buf[0] == 0xEF && (uint8_t)buf[1] == 0xBB && (uint8_t)buf[2] == 0xBF) {
        x->p += 3;
    }
}

static bool name_start(char c)
{
    return isalpha((unsigned char)c) || c == '_' || c == ':' || (unsigned char)c >= 0x80;
}

static bool name_char(char c)
{
    return name_start(c) || isdigit((unsigned char)c) || c == '-' || c == '.';
}

static const char *find(const char *p, const char *end, const char *s)
{
    size_t n = strlen(s);
    while (p + n <= end) {
        const char *q = memchr(p, s[0], (size_t)(end - p));
        if (!q || q + n > end) {
            return NULL;
        }
        if (memcmp(q, s, n) == 0) {
            return q;
        }
        p = q + 1;
    }
    return NULL;
}

rd_xml_tok_t rd_xml_next(rd_xml_t *x)
{
    x->cdata = false;
    for (;;) {
        const char *p = x->p, *end = x->end;
        if (p >= end) {
            return x->type = RX_EOF;
        }
        if (*p != '<' || p + 1 >= end) {
            const char *q = memchr(p + 1, '<', (size_t)(end - p - 1));
            if (!q) {
                q = end;
            }
            x->text = p;
            x->text_len = (size_t)(q - p);
            x->p = q;
            return x->type = RX_TEXT;
        }
        if (end - p >= 4 && memcmp(p, "<!--", 4) == 0) {
            const char *q = find(p + 4, end, "-->");
            x->p = q ? q + 3 : end;
            continue;
        }
        if (end - p >= 9 && memcmp(p, "<![CDATA[", 9) == 0) {
            const char *q = find(p + 9, end, "]]>");
            x->text = p + 9;
            x->text_len = (size_t)((q ? q : end) - (p + 9));
            x->p = q ? q + 3 : end;
            x->cdata = true;
            return x->type = RX_TEXT;
        }
        if (p[1] == '!') {
            /* <!DOCTYPE ...> with an optional [internal subset] */
            int bracket = 0;
            const char *q = p + 2;
            while (q < end && (*q != '>' || bracket > 0)) {
                if (*q == '[') {
                    bracket++;
                } else if (*q == ']' && bracket > 0) {
                    bracket--;
                }
                q++;
            }
            x->p = q < end ? q + 1 : end;
            continue;
        }
        if (p[1] == '?') {
            const char *q = find(p + 2, end, "?>");
            x->p = q ? q + 2 : end;
            continue;
        }
        bool closing = p[1] == '/';
        const char *n = p + (closing ? 2 : 1);
        if (n >= end || !name_start(*n)) {
            /* "a < b": not a tag */
            const char *q = memchr(p + 1, '<', (size_t)(end - p - 1));
            if (!q) {
                q = end;
            }
            x->text = p;
            x->text_len = (size_t)(q - p);
            x->p = q;
            return x->type = RX_TEXT;
        }
        const char *ne = n;
        while (ne < end && name_char(*ne)) {
            ne++;
        }
        x->name = n;
        x->name_len = (size_t)(ne - n);
        /* to '>' outside quotes */
        const char *q = ne;
        char quote = 0;
        while (q < end) {
            if (quote) {
                if (*q == quote) {
                    quote = 0;
                }
            } else if (*q == '"' || *q == '\'') {
                quote = *q;
            } else if (*q == '>') {
                break;
            }
            q++;
        }
        if (q >= end) {
            x->p = end;
            return x->type = RX_EOF;
        }
        x->p = q + 1;
        if (closing) {
            return x->type = RX_END;
        }
        const char *ae = q;
        bool empty = ae > ne && ae[-1] == '/';
        if (empty) {
            ae--;
        }
        x->attrs = ne;
        x->attrs_len = (size_t)(ae - ne);
        return x->type = empty ? RX_EMPTY : RX_START;
    }
}

static size_t local_of(const char *name, size_t len, const char **out)
{
    const char *c = memchr(name, ':', len);
    if (c) {
        len -= (size_t)(c + 1 - name);
        name = c + 1;
    }
    *out = name;
    return len;
}

bool rd_xml_is(const rd_xml_t *x, const char *local)
{
    const char *n;
    size_t len = local_of(x->name, x->name_len, &n);
    return strlen(local) == len && strncasecmp(n, local, len) == 0;
}

size_t rd_xml_local_name(const rd_xml_t *x, char *out, size_t cap)
{
    const char *n;
    size_t len = local_of(x->name, x->name_len, &n);
    if (len >= cap) {
        len = cap - 1;
    }
    for (size_t i = 0; i < len; i++) {
        out[i] = (char)tolower((unsigned char)n[i]);
    }
    out[len] = 0;
    return len;
}

/* ---- entities ------------------------------------------------------------------------------ */

/* HTML names of U+00A0..U+00FF, in order. */
static const char *const latin1_names[96] = {
    "nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect", "uml", "copy", "ordf",
    "laquo", "not", "shy", "reg", "macr", "deg", "plusmn", "sup2", "sup3", "acute", "micro",
    "para", "middot", "cedil", "sup1", "ordm", "raquo", "frac14", "frac12", "frac34", "iquest",
    "Agrave", "Aacute", "Acirc", "Atilde", "Auml", "Aring", "AElig", "Ccedil", "Egrave",
    "Eacute", "Ecirc", "Euml", "Igrave", "Iacute", "Icirc", "Iuml", "ETH", "Ntilde", "Ograve",
    "Oacute", "Ocirc", "Otilde", "Ouml", "times", "Oslash", "Ugrave", "Uacute", "Ucirc", "Uuml",
    "Yacute", "THORN", "szlig", "agrave", "aacute", "acirc", "atilde", "auml", "aring", "aelig",
    "ccedil", "egrave", "eacute", "ecirc", "euml", "igrave", "iacute", "icirc", "iuml", "eth",
    "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml", "divide", "oslash", "ugrave",
    "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml",
};

static const struct {
    const char *name;
    uint16_t cp;
} other_names[] = {
    {"quot", 34}, {"amp", 38}, {"apos", 39}, {"lt", 60}, {"gt", 62},
    {"OElig", 338}, {"oelig", 339}, {"Scaron", 352}, {"scaron", 353}, {"Yuml", 376},
    {"fnof", 402}, {"circ", 710}, {"tilde", 732},
    {"ensp", 8194}, {"emsp", 8195}, {"emsp13", 8196}, {"numsp", 8199}, {"puncsp", 8200},
    {"thinsp", 8201}, {"hairsp", 8202}, {"ZeroWidthSpace", 8203}, {"zwnj", 8204},
    {"zwj", 8205}, {"lrm", 8206}, {"rlm", 8207}, {"hyphen", 8208}, {"ndash", 8211},
    {"mdash", 8212}, {"horbar", 8213}, {"lsquo", 8216}, {"rsquo", 8217}, {"sbquo", 8218},
    {"ldquo", 8220}, {"rdquo", 8221}, {"bdquo", 8222}, {"dagger", 8224}, {"Dagger", 8225},
    {"bull", 8226}, {"nldr", 8229}, {"hellip", 8230}, {"permil", 8240}, {"prime", 8242},
    {"Prime", 8243}, {"lsaquo", 8249}, {"rsaquo", 8250}, {"oline", 8254}, {"frasl", 8260},
    {"euro", 8364}, {"trade", 8482}, {"larr", 8592}, {"uarr", 8593}, {"rarr", 8594},
    {"darr", 8595}, {"harr", 8596}, {"minus", 8722}, {"infin", 8734}, {"sim", 8764},
    {"asymp", 8776}, {"ne", 8800}, {"le", 8804}, {"ge", 8805}, {"loz", 9674},
    {"spades", 9824}, {"clubs", 9827}, {"hearts", 9829}, {"diams", 9830},
};

/* Windows-1252 0x80..0x9F (bytes that aren't UTF-8, and &#128;..&#159; as browsers read them). */
static const uint16_t cp1252[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
};

static uint32_t byte_cp(uint8_t b)
{
    return (b >= 0x80 && b < 0xA0) ? cp1252[b - 0x80] : b;
}

/* Entity at p ('&' already seen at p[-1]); returns code point and sets *len, or 0. */
static uint32_t entity(const char *p, const char *end, size_t *len)
{
    const char *semi = NULL;
    for (const char *q = p; q < end && q - p <= 32; q++) {
        if (*q == ';') {
            semi = q;
            break;
        }
        if (!isalnum((unsigned char)*q) && *q != '#') {
            break;
        }
    }
    if (!semi || semi == p) {
        return 0;
    }
    size_t n = (size_t)(semi - p);
    *len = n + 1;
    if (*p == '#') {
        unsigned long v;
        char *e;
        char tmp[16];
        if (n >= sizeof(tmp)) {
            return 0xFFFD;
        }
        memcpy(tmp, p + 1, n - 1);
        tmp[n - 1] = 0;
        if (tmp[0] == 'x' || tmp[0] == 'X') {
            v = strtoul(tmp + 1, &e, 16);
        } else {
            v = strtoul(tmp, &e, 10);
        }
        if (*e || v == 0 || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
            return 0xFFFD;
        }
        if (v >= 0x80 && v < 0xA0) {
            return cp1252[v - 0x80];
        }
        return (uint32_t)v;
    }
    for (int i = 0; i < 96; i++) {
        if (strlen(latin1_names[i]) == n && memcmp(latin1_names[i], p, n) == 0) {
            return 0xA0u + (uint32_t)i;
        }
    }
    for (size_t i = 0; i < sizeof(other_names) / sizeof(other_names[0]); i++) {
        if (strlen(other_names[i].name) == n && memcmp(other_names[i].name, p, n) == 0) {
            return other_names[i].cp;
        }
    }
    return 0; /* unknown: keep "&name;" literally */
}

uint32_t rd_xml_next_cp(const char **pp, const char *end, bool decode_entities)
{
    const uint8_t *p = (const uint8_t *)*pp;
    if (*p == '&' && decode_entities) {
        size_t len = 0;
        uint32_t cp = entity((const char *)p + 1, end, &len);
        if (cp) {
            *pp += 1 + len;
            return cp;
        }
        *pp += 1;
        return '&';
    }
    if (p[0] < 0x80) {
        *pp += 1;
        return p[0];
    }
    int n = 0;
    uint32_t cp = 0;
    if ((p[0] & 0xE0) == 0xC0) {
        n = 2;
        cp = p[0] & 0x1F;
    } else if ((p[0] & 0xF0) == 0xE0) {
        n = 3;
        cp = p[0] & 0x0F;
    } else if ((p[0] & 0xF8) == 0xF0) {
        n = 4;
        cp = p[0] & 0x07;
    }
    if (n == 0 || (const char *)p + n > end) {
        *pp += 1;
        return byte_cp(p[0]);
    }
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            *pp += 1;
            return byte_cp(p[0]);
        }
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    /* overlong forms, surrogates and out-of-range values are not text */
    if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF)) {
        *pp += 1;
        return byte_cp(p[0]);
    }
    *pp += n;
    return cp;
}

size_t rd_utf8_put(char *out, uint32_t cp)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* Decoded, whitespace-collapsed text appended to out (keeps a NUL). */
static size_t append_text(char *out, size_t cap, size_t len, const char *s, size_t n, bool entities)
{
    const char *p = s, *end = s + n;
    while (p < end) {
        uint32_t cp = rd_xml_next_cp(&p, end, entities);
        if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f') {
            if (len == 0 || out[len - 1] == ' ') {
                continue;
            }
            cp = ' ';
        }
        char u[4];
        size_t k = rd_utf8_put(u, cp);
        if (len + k + 1 > cap) {
            break;
        }
        memcpy(out + len, u, k);
        len += k;
    }
    out[len] = 0;
    return len;
}

bool rd_xml_attr(const rd_xml_t *x, const char *name, char *out, size_t cap)
{
    if (x->type != RX_START && x->type != RX_EMPTY) {
        return false;
    }
    size_t want = strlen(name);
    for (int pass = 0; pass < 2; pass++) {
        const char *p = x->attrs, *end = x->attrs + x->attrs_len;
        while (p < end) {
            while (p < end && !name_start(*p)) {
                p++;
            }
            const char *n = p;
            while (p < end && name_char(*p)) {
                p++;
            }
            size_t nlen = (size_t)(p - n);
            while (p < end && isspace((unsigned char)*p)) {
                p++;
            }
            const char *v = NULL;
            size_t vlen = 0;
            if (p < end && *p == '=') {
                p++;
                while (p < end && isspace((unsigned char)*p)) {
                    p++;
                }
                if (p < end && (*p == '"' || *p == '\'')) {
                    char q = *p++;
                    v = p;
                    while (p < end && *p != q) {
                        p++;
                    }
                    vlen = (size_t)(p - v);
                    if (p < end) {
                        p++;
                    }
                } else {
                    v = p;
                    while (p < end && !isspace((unsigned char)*p)) {
                        p++;
                    }
                    vlen = (size_t)(p - v);
                }
            }
            if (nlen == 0) {
                if (p < end) {
                    p++;
                }
                continue;
            }
            const char *cmp = n;
            size_t clen = nlen;
            if (pass == 1) {
                clen = local_of(n, nlen, &cmp);
            }
            if (clen == want && strncasecmp(cmp, name, want) == 0) {
                if (cap) {
                    out[0] = 0;
                    if (v) {
                        append_text(out, cap, 0, v, vlen, true);
                    }
                }
                return true;
            }
        }
        if (strchr(name, ':')) {
            break;
        }
    }
    return false;
}

size_t rd_xml_inner_text(rd_xml_t *x, char *out, size_t cap)
{
    size_t len = 0;
    if (cap) {
        out[0] = 0;
    }
    if (x->type != RX_START) {
        return 0;
    }
    int depth = 1;
    while (depth > 0) {
        switch (rd_xml_next(x)) {
        case RX_EOF:
            depth = 0;
            break;
        case RX_START:
            depth++;
            break;
        case RX_END:
            depth--;
            break;
        case RX_TEXT:
            if (cap) {
                len = append_text(out, cap, len, x->text, x->text_len, !x->cdata);
            }
            break;
        default:
            break;
        }
    }
    while (len > 0 && out[len - 1] == ' ') {
        out[--len] = 0;
    }
    return len;
}
