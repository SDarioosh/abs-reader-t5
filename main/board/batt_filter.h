/* The battery percentage the screens show (rd_board.c t5_battery_read). Pure C; host-tested
 * (test/power).
 *
 * The BQ27220's state of charge moves a point or two either way around a load (a Wi-Fi burst,
 * a refresh) and when it re-learns; shown as is, the header reads 61, 60, 61 on three
 * screens in a row. So while discharging the shown value only goes down (at once: the
 * low-battery warning and the empty-battery sleep go by it), and while charging only up. A
 * move the "wrong" way of BATT_JUMP points or more is the gauge re-deriving its level (after
 * an OCV reading or a learning write) and is taken as it is. A change between charging and
 * not charging starts again from the gauge's value. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BATT_JUMP 5

typedef struct {
    int shown; /* -1 until the first reading */
    bool charging;
} batt_filter_t;

#define BATT_FILTER_INIT {.shown = -1}

/* raw: the gauge's 0-100, or -1 if unknown (returned as -1, the state kept). */
int batt_filter_feed(batt_filter_t *f, int raw, bool charging);

#ifdef __cplusplus
}
#endif
