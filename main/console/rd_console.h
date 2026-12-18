/* USB console ("abs>" prompt on the USB Serial/JTAG port): drive the UI without touching the
 * panel (screen, tap, swipe, button), dump the framebuffer, and look at Wi-Fi, the SD card,
 * settings and sync. README.md lists the commands. */
#pragma once

void rd_console_start(void);
