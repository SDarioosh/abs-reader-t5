/* A small log on the card (/abs-reader/log.txt, README "Crash notes and the log"): warnings and
 * errors from every part of the firmware and a few key events (each start with why the chip
 * restarted, failed jobs, updates), for working out what went wrong on a reader far away.
 *
 * Cheap on battery: lines collect in 2 KB of RTC memory and go to the card in one write every
 * couple of minutes (or when the buffer is three quarters full), from the network task's idle
 * loop, which runs anyway. RTC memory survives a crash, a watchdog reset and deep sleep, so
 * the last lines before a crash reach the card after the restart; only switching off loses
 * what wasn't written yet. The file is rotated to log.old.txt at 128 KB (256 KB at most on the
 * card). Lines are scrubbed (rd_log_scrub): no query strings, tokens, keys or passwords. With
 * no card mounted nothing is written and the newest lines are kept in RAM. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_LOG_FILE "/sdcard/abs-reader/log.txt"
#define RD_LOG_OLD_FILE "/sdcard/abs-reader/log.old.txt"

/* Once, early in app_main (after the clock is set from the RTC): takes over ESP-IDF's log
 * output to keep its warnings and errors, and notes why the chip started. After a crash,
 * watchdog or brownout reset that reason is also kept in NVS for About this reader. */
void rd_log_init(void);
/* A key event: printed like ESP_LOGI and always kept (format as printf; no secrets). */
void rd_log_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Writes the kept lines to the card when due (called about once a second by the network
 * task while it waits for work). */
void rd_log_poll(void);
/* Writes them now (card mounted). */
void rd_log_flush(void);

/* True once per start, when this start followed a crash, a watchdog or a brownout: the UI
 * says "The reader restarted after a problem". */
bool rd_log_take_restart_note(void);
/* Why this start happened, in plain words ("Woke from sleep", "After a crash"). */
const char *rd_log_start_reason(void);
/* The last problem restart this reader had ("A crash, Dec 22 14:03"), or "" if none. */
void rd_log_last_problem(char *out, size_t len);

#ifdef __cplusplus
}
#endif
