/* Emulator build only (CONFIG_RD_TARGET_QEMU): what the stand-ins in main/qemu/ share with
 * the few #if CONFIG_RD_TARGET_QEMU spots in the regular code (docs/TESTING.md
 * "Emulator run"). */
#pragma once

#include <stdbool.h>

#include "epd_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An epdiy board whose operations do nothing: epdiy's renderer starts (framebuffers,
 * rotation, fonts and drawing all work) but never touches the LCD_CAM bus or the TPS65185,
 * which QEMU doesn't emulate. */
extern const EpdBoardDefinition rd_qemu_epd_board;

/* Write the e-paper framebuffer (the physical 960x540 landscape buffer, 4 bits per pixel) to
 * the console as one block, run-length encoded and base64'd:
 *   QEMU-FB BEGIN <seq> <tag> <w> <h> <rotation> <crc32 of the raw buffer> <encoded bytes>
 *   QFB <base64> ...
 *   QEMU-FB END <seq>
 * tools/qemu/fb2png.py turns it into a portrait PNG. stdout stays locked for the block, so
 * log lines from other tasks don't land inside it. */
void rd_qemu_dump_fb(const char *tag);

/* The battery the stub reports from now on (the console's `batt <percent> [charging]`). */
void rd_qemu_set_battery(int percent, bool charging);

/* Start-up faults for the next boot (the console's `bootfault board|crash|off`). */
#define RD_QEMU_FAULT_BOARD 1
#define RD_QEMU_FAULT_CRASH 2

#ifdef __cplusplus
}
#endif
