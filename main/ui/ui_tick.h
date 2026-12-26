#pragma once

#include <stdbool.h>

/* How often the UI tick runs (ui_main.c): toast expiry, the battery check, idle sleep and the
 * top screen's on_tick. Each tick wakes the chip from light sleep. Screens that count seconds
 * (Status, setup, phone setup) and a toast on screen get it every second; otherwise (the
 * reader, the library, menus) nothing needs it that often: the reader's on_tick saves the
 * position (every 10 s at most anyway) and pushes it every 5 minutes, the battery is read once
 * a minute, and idle sleep may come up to UI_TICK_SLOW_MS late. Pure, tested in test/power. */
#define UI_TICK_MS 1000
#define UI_TICK_SLOW_MS 5000

/* toast: a toast is on screen. top_counts_seconds: the top screen has an on_tick that is
 * not the reader's. */
static inline int ui_tick_period_for(bool toast, bool top_counts_seconds)
{
    return (toast || top_counts_seconds) ? UI_TICK_MS : UI_TICK_SLOW_MS;
}
