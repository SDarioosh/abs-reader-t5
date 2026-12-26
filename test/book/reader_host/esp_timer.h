/* Host stand-in (test_reader_ui.c): the test sets the clock. */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
