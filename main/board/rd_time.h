/* Calendar helpers for the PCF8563 (proleptic Gregorian, UTC only). Copied from the Athena
 * recorder firmware's isotime.c (the parts the RTC driver needs). Pure C. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int year;   /* e.g. 2026 */
    int month;  /* 1..12 */
    int day;    /* 1..31 */
    int hour;   /* 0..23 */
    int minute; /* 0..59 */
    int second; /* 0..60 */
} rd_time_fields_t;

/* Days since 1970-01-01 for a civil date (Howard Hinnant's algorithm). */
int64_t rd_time_days_from_civil(int year, int month, int day);
/* Fields -> epoch seconds. Returns false if a field is out of range. */
bool rd_time_from_fields(const rd_time_fields_t *f, int64_t *epoch);
/* Epoch seconds -> fields. */
void rd_time_to_fields(int64_t epoch, rd_time_fields_t *f);
/* True if the epoch looks like a real wall-clock time (set at least once). */
bool rd_time_is_plausible(int64_t epoch);

#ifdef __cplusplus
}
#endif
