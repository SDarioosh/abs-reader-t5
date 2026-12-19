/* Phone setup: form fields, key and server checks, the one-time code, escaping, and that the
 * setup page's address fits a small QR code. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "qrcodegen.h"
#include "rd_setup_form.h"

static void form_fields(void)
{
    char v[64];
    const char *body = "c=AB2CD3&server=https%3A%2F%2Fabs.example.com%2Fabs&key=eyJ.a-b_c%2Bd&empty=&flag";
    CHECK(rd_form_get(body, "c", v, sizeof(v)));
    CHECK_EQ_STR(v, "AB2CD3");
    CHECK(rd_form_get(body, "server", v, sizeof(v)));
    CHECK_EQ_STR(v, "https://abs.example.com/abs");
    CHECK(rd_form_get(body, "key", v, sizeof(v)));
    CHECK_EQ_STR(v, "eyJ.a-b_c+d");
    CHECK(rd_form_get(body, "empty", v, sizeof(v)));
    CHECK_EQ_STR(v, "");
    CHECK(rd_form_get(body, "flag", v, sizeof(v)));
    CHECK_EQ_STR(v, "");
    CHECK(!rd_form_get(body, "missing", v, sizeof(v)));
    CHECK_EQ_STR(v, "");
    /* a name is matched whole, not as a prefix of another */
    CHECK(!rd_form_get("keyx=1", "key", v, sizeof(v)));
    CHECK(rd_form_get("a=one+two", "a", v, sizeof(v)));
    CHECK_EQ_STR(v, "one two");
}

static void form_rejects_bad_input(void)
{
    char v[8];
    CHECK(!rd_form_get("a=%zz", "a", v, sizeof(v)));
    CHECK(!rd_form_get("a=%4", "a", v, sizeof(v)));
    CHECK(!rd_form_get("a=%00x", "a", v, sizeof(v)));
    CHECK(!rd_form_get("a=12345678", "a", v, sizeof(v))); /* doesn't fit in 8 with the NUL */
    CHECK_EQ_STR(v, "");
    CHECK(rd_form_get("a=1234567", "a", v, sizeof(v)));
    CHECK_EQ_STR(v, "1234567");
    CHECK(!rd_form_get(NULL, "a", v, sizeof(v)));
}

static void api_keys(void)
{
    CHECK(rd_apikey_problem("eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.e30.abc", 1024) == NULL);
    CHECK(rd_apikey_problem("", 1024) != NULL);
    CHECK(rd_apikey_problem("short", 1024) != NULL);
    CHECK(rd_apikey_problem("eyJhbGciOiJIUzI1 NiIsInR5cCI6", 1024) != NULL);
    CHECK(rd_apikey_problem("eyJhbGciOiJIUzI1\"NiIsInR5cCI6", 1024) != NULL);
    CHECK(rd_apikey_problem("eyJhbGciOiJIUzI1\xc3\xa9NiIsInR5", 1024) != NULL);
    CHECK(rd_apikey_problem("0123456789abcdef", 16) != NULL); /* no room for the NUL */
    CHECK(rd_apikey_problem("0123456789abcdef", 17) == NULL);
}

static void servers(void)
{
    char out[64];
    CHECK(rd_server_problem("abs.example.com", out, sizeof(out)) == NULL);
    CHECK_EQ_STR(out, "https://abs.example.com");
    CHECK(rd_server_problem("  http://192.168.1.5:13378/ ", out, sizeof(out)) == NULL);
    CHECK_EQ_STR(out, "http://192.168.1.5:13378");
    CHECK(rd_server_problem("https://host/audiobookshelf//", out, sizeof(out)) == NULL);
    CHECK_EQ_STR(out, "https://host/audiobookshelf");
    CHECK(rd_server_problem("", out, sizeof(out)) != NULL);
    CHECK(rd_server_problem("https://", out, sizeof(out)) != NULL);
    CHECK(rd_server_problem("https:///path", out, sizeof(out)) != NULL);
    CHECK(rd_server_problem("ftp://host", out, sizeof(out)) != NULL);
    CHECK(rd_server_problem("my host", out, sizeof(out)) != NULL);
    CHECK(rd_server_problem("https://host\"><script>", out, sizeof(out)) != NULL);
    CHECK(rd_server_problem("https://a-very-long-host-name-that-will-not-fit.example.com/x", out, 32) != NULL);
    CHECK_EQ_STR(out, "");
}

static void trim(void)
{
    char s[] = " \t key \r\n";
    CHECK_EQ_STR(rd_setup_trim(s), "key");
    char e[] = "   ";
    CHECK_EQ_STR(rd_setup_trim(e), "");
}

static uint32_t s_seq;
static uint32_t fake_rnd(void)
{
    return s_seq++ * 2654435761u;
}

static void codes(void)
{
    char a[RD_SETUP_CODE_LEN + 1], b[RD_SETUP_CODE_LEN + 1];
    s_seq = 1;
    rd_setup_code_make(fake_rnd, a);
    rd_setup_code_make(fake_rnd, b);
    CHECK_EQ_INT(strlen(a), RD_SETUP_CODE_LEN);
    CHECK(strcmp(a, b) != 0);
    for (int i = 0; i < RD_SETUP_CODE_LEN; i++) {
        CHECK(strchr("0O1IL", a[i]) == NULL);
    }
    CHECK(rd_setup_code_eq(a, a));
    char lower[RD_SETUP_CODE_LEN + 1];
    for (int i = 0; i <= RD_SETUP_CODE_LEN; i++) {
        lower[i] = (char)((a[i] >= 'A' && a[i] <= 'Z') ? a[i] + 32 : a[i]);
    }
    CHECK(rd_setup_code_eq(lower, a));
    CHECK(!rd_setup_code_eq(b, a));
    CHECK(!rd_setup_code_eq("", a));
    char shorter[RD_SETUP_CODE_LEN];
    memcpy(shorter, a, RD_SETUP_CODE_LEN - 1);
    shorter[RD_SETUP_CODE_LEN - 1] = '\0';
    CHECK(!rd_setup_code_eq(shorter, a));
    char longer[RD_SETUP_CODE_LEN + 2];
    snprintf(longer, sizeof(longer), "%sX", a);
    CHECK(!rd_setup_code_eq(longer, a));
    CHECK(!rd_setup_code_eq("", ""));
    CHECK(!rd_setup_code_eq(NULL, a));
}

static void escaping(void)
{
    char out[64];
    CHECK_EQ_STR(rd_html_escape("https://h/?a=1&b=\"<x>'", out, sizeof(out)),
                 "https://h/?a=1&amp;b=&quot;&lt;x&gt;&#39;");
    char small[8];
    CHECK_EQ_STR(rd_html_escape("ab&cd", small, sizeof(small)), "ab&amp;"); /* cut whole */
    CHECK_EQ_STR(rd_html_escape("abc&d", small, sizeof(small)), "abc");
}

/* The setup screen draws the QR code of "http://<ip>/?c=<code>" at ECC level M; the longest
 * address must stay a version 3 code (29 modules), which the screen draws at 8 px a module. */
static void qr_fits(void)
{
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
    CHECK(qrcodegen_encodeText("http://255.255.255.255/?c=ABCDEF", tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 3,
                               qrcodegen_Mask_AUTO, true));
    CHECK(qrcodegen_getSize(qr) <= 29);
}

int main(void)
{
    RUN(form_fields);
    RUN(form_rejects_bad_input);
    RUN(api_keys);
    RUN(servers);
    RUN(trim);
    RUN(codes);
    RUN(escaping);
    RUN(qr_fits);
    CHECK_DONE();
}
