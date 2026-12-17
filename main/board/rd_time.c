#include "rd_time.h"

static bool is_leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int days_in_month(int y, int m)
{
    static const int d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && is_leap(y) ? 29 : d[m - 1];
}

int64_t rd_time_days_from_civil(int year, int month, int day)
{
    const int64_t y = (int64_t)year - (month <= 2);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool rd_time_from_fields(const rd_time_fields_t *f, int64_t *epoch)
{
    if (f->month < 1 || f->month > 12 || f->day < 1 || f->day > days_in_month(f->year, f->month) ||
        f->hour < 0 || f->hour > 23 || f->minute < 0 || f->minute > 59 || f->second < 0 ||
        f->second > 60) {
        return false;
    }
    const int64_t days = rd_time_days_from_civil(f->year, f->month, f->day);
    *epoch = days * 86400 + f->hour * 3600 + f->minute * 60 + f->second;
    return true;
}

void rd_time_to_fields(int64_t epoch, rd_time_fields_t *f)
{
    int64_t days = epoch / 86400;
    int64_t rem = epoch % 86400;
    if (rem < 0) {
        rem += 86400;
        days -= 1;
    }
    /* civil_from_days */
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const int64_t doe = days - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = yoe + era * 400;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    const int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    f->year = (int)(y + (m <= 2));
    f->month = m;
    f->day = d;
    f->hour = (int)(rem / 3600);
    f->minute = (int)((rem % 3600) / 60);
    f->second = (int)(rem % 60);
}

bool rd_time_is_plausible(int64_t epoch)
{
    /* Between 2024-01-01 and 2100-01-01. The RTC powers up at 2000 or so. */
    return epoch >= 1704067200LL && epoch < 4102444800LL;
}
