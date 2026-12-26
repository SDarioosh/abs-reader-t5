/* The pure parts of updates (net/rd_ota_util.c) and of the card's log (app/rd_log_util.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "rd_log_util.h"
#include "rd_ota_util.h"

/* ---- updates ---- */

static void sibling_urls(void)
{
    char out[128];
    CHECK_EQ_INT(rd_ota_sibling_url("https://github.com/o/r/releases/latest/download/abs_reader_t5.bin",
                                    RD_OTA_SHA_SUFFIX, out, sizeof(out)),
                 0);
    CHECK_EQ_STR(out, "https://github.com/o/r/releases/latest/download/abs_reader_t5.bin.sha256");
    CHECK_EQ_INT(rd_ota_sibling_url("https://h/fw.bin?x=1#f", RD_OTA_NOTES_SUFFIX, out, sizeof(out)), 0);
    CHECK_EQ_STR(out, "https://h/fw.bin.notes?x=1#f");
    CHECK_EQ_INT(rd_ota_sibling_url("https://h/fw.bin", ".sha256", out, 18), -1); /* doesn't fit */
    CHECK_EQ_STR(out, "");
    CHECK_EQ_INT(rd_ota_sibling_url(NULL, ".sha256", out, sizeof(out)), -1);
}

static void sha_files(void)
{
    const char *hex = "9F86D081884C7D659A2FEAA0C55AD015A3BF4F1B2B0B822CD15D6C15B0F00A08";
    uint8_t want[32], got[32];
    CHECK_EQ_INT(rd_ota_parse_sha256(hex, strlen(hex), want), 0);
    CHECK_EQ_INT(want[0], 0x9f);
    CHECK_EQ_INT(want[31], 0x08);
    char line[160];
    snprintf(line, sizeof(line), "  %s  abs_reader_t5.bin\n", "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08");
    CHECK_EQ_INT(rd_ota_parse_sha256(line, strlen(line), got), 0);
    CHECK(rd_ota_sha_equal(want, got));
    got[17] ^= 1;
    CHECK(!rd_ota_sha_equal(want, got));
    char back[65];
    rd_ota_sha_hex(want, back);
    CHECK_EQ_STR(back, "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08");
    /* not a checksum: an HTML error page, too short, a bad digit, 65 digits, nothing */
    const char *html = "<!DOCTYPE html><html><body>Not Found</body></html>";
    CHECK_EQ_INT(rd_ota_parse_sha256(html, strlen(html), got), -1);
    CHECK_EQ_INT(rd_ota_parse_sha256(hex, 63, got), -1);
    snprintf(line, sizeof(line), "%s", hex);
    line[10] = 'g';
    CHECK_EQ_INT(rd_ota_parse_sha256(line, strlen(line), got), -1);
    snprintf(line, sizeof(line), "%sA", hex);
    CHECK_EQ_INT(rd_ota_parse_sha256(line, strlen(line), got), -1);
    CHECK_EQ_INT(rd_ota_parse_sha256("", 0, got), -1);
    CHECK_EQ_INT(rd_ota_parse_sha256(NULL, 0, got), -1);
    /* a file that stops right after the digits (no newline) */
    CHECK_EQ_INT(rd_ota_parse_sha256(hex, 64, got), 0);
}

static void notes(void)
{
    const char *md =
        "- **Search**: a Search button on the All books tab finds ebooks by title. Type a few letters.\n"
        "- The Downloaded tab sorts by **Recent** first, so the book you read last is on top.\n"
        "  It works offline.\n"
        "\n"
        "- Updates show what is new, see [the changelog](https://example.com/CHANGELOG.md).\n"
        "- `log.txt` on the card keeps warnings and errors.\n";
    char out[400];
    size_t n = rd_ota_notes_shorten(md, strlen(md), out, sizeof(out), 400);
    CHECK_EQ_STR(out, "Search: a Search button on the All books tab finds ebooks by title. The Downloaded "
                      "tab sorts by Recent first, so the book you read last is on top. Updates show what "
                      "is new, see the changelog. log.txt on the card keeps warnings and errors.");
    CHECK_EQ_INT(n, strlen(out));
    /* a budget: whole items only, then " And more." */
    n = rd_ota_notes_shorten(md, strlen(md), out, sizeof(out), 170);
    CHECK_EQ_STR(out, "Search: a Search button on the All books tab finds ebooks by title. The Downloaded "
                      "tab sorts by Recent first, so the book you read last is on top. And more.");
    CHECK(n <= 170);
    /* a first item longer than the budget: cut at a word, with an ellipsis */
    n = rd_ota_notes_shorten(md, strlen(md), out, sizeof(out), 40);
    CHECK(n <= 40);
    CHECK_EQ_STR(out, "Search: a Search button on the All\xe2\x80\xa6");
    /* headings, code fences and blank input give nothing; a plain paragraph works */
    CHECK_EQ_INT(rd_ota_notes_shorten("## 0.3.0\n```\ncode\n```\n", 22, out, sizeof(out), 100), 0);
    CHECK_EQ_STR(out, "");
    CHECK_EQ_INT(rd_ota_notes_shorten(NULL, 0, out, sizeof(out), 100), 0);
    const char *para = "Fixes a crash when\nthe card is full\r\n";
    rd_ota_notes_shorten(para, strlen(para), out, sizeof(out), 100);
    CHECK_EQ_STR(out, "Fixes a crash when the card is full.");
    /* versions and abbreviations don't end a sentence; dashes read as commas; UTF-8 kept whole */
    const char *v = "- Needs 0.3.0 or newer e.g. after a USB flash \xe2\x80\x94 not before. Second.\n"
                    "- Gr\xc3\xb6\xc3\x9f" "ere Schrift f\xc3\xbcr \xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac\n";
    rd_ota_notes_shorten(v, strlen(v), out, sizeof(out), 400);
    CHECK_EQ_STR(out, "Needs 0.3.0 or newer e.g. after a USB flash, not before. Gr\xc3\xb6\xc3\x9f" "ere Schrift "
                      "f\xc3\xbcr \xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac.");
    for (size_t max = 5; max < 60; max++) {
        n = rd_ota_notes_shorten(v + 60, strlen(v + 60), out, sizeof(out), max);
        CHECK(n <= max);
        /* never a cut UTF-8 sequence: every continuation byte follows a lead or continuation */
        for (size_t k = 0; k < n; k++) {
            if (((unsigned char)out[k] & 0xC0) == 0x80) {
                CHECK(k > 0 && ((unsigned char)out[k - 1] & 0x80));
            }
        }
        if (n && ((unsigned char)out[n - 1] & 0x80)) {
            CHECK(((unsigned char)out[n - 1] & 0xC0) == 0x80); /* ends on a full character */
        }
    }
    /* a tiny output buffer */
    char small[8];
    n = rd_ota_notes_shorten(md, strlen(md), small, sizeof(small), 400);
    CHECK(n < sizeof(small));
    CHECK_EQ_INT(strlen(small), n);
}

static void versions(void)
{
    CHECK(rd_ota_version_cmp("0.3.0", "0.2.1") > 0);
    CHECK(rd_ota_version_cmp("0.2.10", "0.2.9") > 0);
    CHECK(rd_ota_version_cmp("v0.2.1", "0.2.1") == 0);
    CHECK(rd_ota_version_cmp("0.2.1", "0.2.1") == 0);
    CHECK(rd_ota_version_cmp("0.2.1", "0.3.0") < 0);
    CHECK(rd_ota_version_cmp("1.0", "0.9.9") > 0);
    CHECK(rd_ota_version_cmp("0.3.0.1", "0.3.0") > 0);
    CHECK(rd_ota_version_cmp("0.9.2-test", "0.9.2") < 0);
    CHECK(rd_ota_version_cmp("0.9.2", "0.9.2-test") > 0);
    CHECK(rd_ota_version_cmp("0.9.3-test", "0.9.2") > 0);
    CHECK(rd_ota_version_cmp("", "0.1") < 0);
    CHECK(rd_ota_version_cmp(NULL, NULL) == 0);
    CHECK(rd_ota_version_cmp("dev", "dev") == 0);
}

/* Pre-release numbers count as numbers too: a reader on rc10 isn't offered rc9 as an update,
 * and one on rc9 is offered rc10. */
static void prerelease_versions(void)
{
    CHECK(rd_ota_version_cmp("0.5.0-rc10", "0.5.0-rc9") > 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc9", "0.5.0-rc10") < 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc.10", "0.5.0-rc.9") > 0);
    CHECK(rd_ota_version_cmp("v0.5.0-beta.2", "0.5.0-beta.11") < 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc.2", "0.5.0-rc.2") == 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc.02", "0.5.0-rc.2") == 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc.1", "0.5.0-rc.1.1") < 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc1", "0.5.0-beta1") > 0);
    CHECK(rd_ota_version_cmp("0.5.0-rc10", "0.5.0") < 0);
    CHECK(rd_ota_version_cmp("0.5.0-test", "0.5.0-test") == 0);
}

/* The small files next to the image, as fetch_small collects them. */
static void small_files(void)
{
    char buf[32];
    rd_ota_small_t b = {.buf = buf, .cap = sizeof(buf)};
    rd_ota_small_add(&b, "0123456789", 10);
    rd_ota_small_add(&b, "abcdef", 6);
    CHECK_EQ_INT(rd_ota_small_end(&b, 200, RD_OTA_SHA_SUFFIX), 16);
    CHECK(strcmp(buf, "0123456789abcdef") == 0);
    rd_ota_small_t none = {.buf = buf, .cap = sizeof(buf)};
    CHECK_EQ_INT(rd_ota_small_end(&none, 404, RD_OTA_NOTES_SUFFIX), 0);
    CHECK_EQ_INT(rd_ota_small_end(&none, 500, RD_OTA_NOTES_SUFFIX), -1);
    CHECK_EQ_INT(rd_ota_small_end(&none, 200, RD_OTA_SHA_SUFFIX), 0);
    /* a checksum or dictionary list that doesn't fit is damaged: never used cut */
    rd_ota_small_t big = {.buf = buf, .cap = sizeof(buf)};
    for (int i = 0; i < 4; i++) {
        rd_ota_small_add(&big, "0123456789", 10);
    }
    CHECK(big.too_big);
    CHECK_EQ_INT(rd_ota_small_end(&big, 200, RD_OTA_SHA_SUFFIX), -1);
    big.too_big = false;
    big.len = 0;
    for (int i = 0; i < 4; i++) {
        rd_ota_small_add(&big, "0123456789", 10);
    }
    CHECK_EQ_INT(rd_ota_small_end(&big, 200, RD_OTA_DICT_SUFFIX), -1);
}

/* Release notes longer than the reader's buffer (0.3.0's were 8141 bytes of 8191): the Install
 * dialog still gets what's new from their start, and the start is cut at a line end. */
static void big_notes(void)
{
    enum { CAP = 8192 };
    static char md[CAP], out[400];
    rd_ota_small_t b = {.buf = md, .cap = CAP};
    const char *first = "- Pages turn faster. Other text.\n";
    rd_ota_small_add(&b, first, strlen(first));
    char line[64];
    snprintf(line, sizeof(line), "- Another change of the release, with words \xc3\xa9.\n");
    for (int i = 0; i < 400; i++) { /* about 20 KB in pieces, as the HTTP client hands them */
        rd_ota_small_add(&b, line, strlen(line));
    }
    const int n = rd_ota_small_end(&b, 200, RD_OTA_NOTES_SUFFIX);
    CHECK(n > 0);
    CHECK(n < CAP);
    CHECK(n > 0 && md[n - 1] == '\n'); /* whole lines only */
    CHECK_EQ_INT(strlen(md), n);
    CHECK(rd_ota_notes_shorten(md, (size_t)(n > 0 ? n : 0), out, sizeof(out), 150) > 0);
    CHECK(strncmp(out, "Pages turn faster.", 18) == 0);
}

/* ---- the log ---- */

static void levels(void)
{
    CHECK_EQ_INT(rd_log_level_of("W (%lu) %s: no network: %s\n"), 'W');
    CHECK_EQ_INT(rd_log_level_of("E (%lu) %s: x"), 'E');
    CHECK_EQ_INT(rd_log_level_of("I (%lu) %s: x"), 'I');
    CHECK_EQ_INT(rd_log_level_of("%s"), 0);
    CHECK_EQ_INT(rd_log_level_of("Wifi"), 0);
    CHECK_EQ_INT(rd_log_level_of(""), 0);
    CHECK_EQ_INT(rd_log_level_of(NULL), 0);
}

static void scrub(void)
{
    char l[256];
    snprintf(l, sizeof(l), "W (12) http: GET https://abs.example.com/api/items/x/cover?width=96&token=abcdef: HTTP 500");
    rd_log_scrub(l);
    CHECK_EQ_STR(l, "W (12) http: GET https://abs.example.com/api/items/x/cover?***: HTTP 500");
    snprintf(l, sizeof(l), "setup at http://192.168.1.40/?c=K7QX3M now");
    rd_log_scrub(l);
    CHECK_EQ_STR(l, "setup at http://192.168.1.40/?*** now");
    snprintf(l, sizeof(l), "proxy https://user:hunter2@host.example/path failed");
    rd_log_scrub(l);
    CHECK_EQ_STR(l, "proxy https://***@host.example/path failed");
    snprintf(l, sizeof(l), "header Authorization: Bearer eyJhbGciOi.payload.sig sent");
    rd_log_scrub(l);
    CHECK(strstr(l, "eyJ") == NULL);
    CHECK(strstr(l, "sent") != NULL);
    snprintf(l, sizeof(l), "{\"password\":\"p4ss word\",\"ssid\":\"Home\"} api_key=XYZ123&x=1 Token: abc");
    rd_log_scrub(l);
    CHECK(strstr(l, "p4ss") == NULL);
    CHECK(strstr(l, "XYZ123") == NULL);
    CHECK(strstr(l, "abc") == NULL);
    CHECK(strstr(l, "Home") != NULL);
    CHECK(strstr(l, "x=1") != NULL);
    /* nothing secret: unchanged */
    snprintf(l, sizeof(l), "W (5) net: sync all : Can't reach the server (20012 ms)");
    rd_log_scrub(l);
    CHECK_EQ_STR(l, "W (5) net: sync all : Can't reach the server (20012 ms)");
    snprintf(l, sizeof(l), "https://host/path?");
    rd_log_scrub(l);
    CHECK_EQ_STR(l, "https://host/path?");
    rd_log_scrub(NULL);
}

static void ring(void)
{
    char buf[32];
    size_t len = 0;
    len = rd_log_ring_append(buf, sizeof(buf), len, "one\n", 4);
    len = rd_log_ring_append(buf, sizeof(buf), len, "two two\n", 8);
    CHECK_EQ_INT(len, 12);
    len = rd_log_ring_append(buf, sizeof(buf), len, "three three three\n", 18); /* 30: fits */
    CHECK_EQ_INT(len, 30);
    len = rd_log_ring_append(buf, sizeof(buf), len, "four\n", 5); /* "one" goes */
    CHECK_EQ_INT(len, 31);
    CHECK(memcmp(buf, "two two\nthree three three\nfour\n", 31) == 0);
    len = rd_log_ring_append(buf, sizeof(buf), len, "a much longer line here\n", 24);
    CHECK(len <= sizeof(buf));
    CHECK(memcmp(buf + len - 24, "a much longer line here\n", 24) == 0);
    CHECK(memcmp(buf, "four\n", 5) == 0);
    /* a line longer than the buffer: it alone, cut */
    char big[64];
    memset(big, 'x', sizeof(big));
    len = rd_log_ring_append(buf, sizeof(buf), len, big, sizeof(big));
    CHECK_EQ_INT(len, sizeof(buf));
    CHECK(!rd_log_should_rotate(0, 500, 100));
    CHECK(!rd_log_should_rotate(50, 50, 100));
    CHECK(rd_log_should_rotate(60, 50, 100));
}

static void dict_lists(void)
{
    const char *A = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    char t[1024];
    rd_ota_dict_file_t f[RD_OTA_DICT_MAX_FILES];
    /* the .ifo goes last, whatever its place; blank lines and CRLF are fine */
    snprintf(t, sizeof(t), "%s  wordnet.ifo\r\n\n%s  wordnet.idx\n%s *wordnet.dict.dz\n", A, A, A);
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, RD_OTA_DICT_MAX_FILES), 3);
    CHECK(strcmp(f[0].name, "wordnet.idx") == 0);
    CHECK(strcmp(f[1].name, "wordnet.dict.dz") == 0);
    CHECK(strcmp(f[2].name, "wordnet.ifo") == 0);
    CHECK(f[2].sha[0] == 0xaa && f[2].sha[31] == 0xaa);
    /* refused: no .ifo, two, paths, hidden names, odd characters, duplicates, too many */
    snprintf(t, sizeof(t), "%s  wordnet.idx\n", A);
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 8), -1);
    snprintf(t, sizeof(t), "%s  a.ifo\n%s  b.ifo\n", A, A);
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 8), -1);
    const char *bad[] = {"../x.ifo", "dir/x.ifo", ".x.ifo", "x y.ifo", "x\\y.ifo", ""};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        snprintf(t, sizeof(t), "%s  %s\n", A, bad[i]);
        CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 8), -1);
    }
    snprintf(t, sizeof(t), "%s  x.ifo\n%s  x.ifo\n", A, A);
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 8), -1);
    snprintf(t, sizeof(t), "%s  x.ifo\n%s  x.idx\n", A, A);
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 1), -1);
    CHECK_EQ_INT(rd_ota_dict_parse("<html>Not Found</html>", 22, f, 8), -1);
    snprintf(t, sizeof(t), "%.63s  x.ifo\n", A);
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 8), -1);
    snprintf(t, sizeof(t), "%sx.ifo\n", A); /* no space after the digits */
    CHECK_EQ_INT(rd_ota_dict_parse(t, strlen(t), f, 8), -1);

    char u[128];
    CHECK_EQ_INT(rd_ota_neighbour_url("https://github.com/o/r/releases/latest/download/abs_reader_t5.bin",
                                      "wordnet.idx", u, sizeof(u)), 0);
    CHECK(strcmp(u, "https://github.com/o/r/releases/latest/download/wordnet.idx") == 0);
    CHECK_EQ_INT(rd_ota_neighbour_url("http://h:1/a.bin?sig=x", "w.ifo", u, sizeof(u)), 0);
    CHECK(strcmp(u, "http://h:1/w.ifo") == 0);
    CHECK_EQ_INT(rd_ota_neighbour_url("https://host", "w.ifo", u, sizeof(u)), -1);
    CHECK_EQ_INT(rd_ota_neighbour_url("https://host/a/b.bin", "w.ifo", u, 12), -1);
}

int main(void)
{
    RUN(sibling_urls);
    RUN(sha_files);
    RUN(notes);
    RUN(versions);
    RUN(prerelease_versions);
    RUN(small_files);
    RUN(big_notes);
    RUN(dict_lists);
    RUN(levels);
    RUN(scrub);
    RUN(ring);
    CHECK_DONE();
}
