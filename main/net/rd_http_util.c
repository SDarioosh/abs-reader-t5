/* Pure helpers of the HTTP transport interface (no ESP-IDF). */
#include "rd_http.h"

#include <stdlib.h>
#include <string.h>

void rd_http_resp_free(rd_http_resp_t *resp)
{
    if (!resp) return;
    free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
}

/* Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's days_from_civil), so
 * no timegm()/TZ dependence: newlib's mktime uses the local zone. */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int parse_num(const char **p, int digits)
{
    int v = 0;
    for (int i = 0; i < digits; i++) {
        if (**p < '0' || **p > '9') return -1;
        v = v * 10 + (**p - '0');
        (*p)++;
    }
    return v;
}

int64_t rd_http_parse_date(const char *value)
{
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (!value) return 0;
    const char *p = value;
    while (*p == ' ') p++;
    /* IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT" (the only form RFC 9110 lets servers send) */
    const char *comma = strchr(p, ',');
    if (!comma || comma - p != 3) return 0;
    p = comma + 1;
    if (*p++ != ' ') return 0;
    int day = parse_num(&p, 2);
    if (day < 1 || day > 31 || *p++ != ' ') return 0;
    int mon = -1;
    for (int i = 0; i < 12; i++) {
        if (strncmp(p, months[i], 3) == 0) { mon = i + 1; break; }
    }
    if (mon < 0) return 0;
    p += 3;
    if (*p++ != ' ') return 0;
    int year = parse_num(&p, 4);
    if (year < 1970 || *p++ != ' ') return 0;
    int hh = parse_num(&p, 2);
    if (hh < 0 || hh > 23 || *p++ != ':') return 0;
    int mm = parse_num(&p, 2);
    if (mm < 0 || mm > 59 || *p++ != ':') return 0;
    int ss = parse_num(&p, 2);
    if (ss < 0 || ss > 60 || strncmp(p, " GMT", 4) != 0) return 0;
    int64_t days = days_from_civil(year, (unsigned)mon, (unsigned)day);
    return ((days * 24 + hh) * 60 + mm) * 60000LL + ss * 1000LL;
}
