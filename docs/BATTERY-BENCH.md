# Battery bench: status and handoff

Branch `battery-bench` (from main after PR 2). Goal: bench-test and apply the remaining
battery-audit fixes (M4 Wi-Fi power save + TX cap, M3 HTTP keep-alive, H1 phase-scoped PM
locks; investigate M2 front-light lock and button interrupts). Nothing of those is started.

## RESOLVED: convert failure (found and fixed)

Cause: `rd_convert.c` kept its long-lived tables (item/spine/TOC strings, growth arrays, each
chapter's `block_starts`) in internal RAM, because every malloc <= 16 KB goes there
(`SPIRAM_MALLOC_ALWAYSINTERNAL`). Free DMA heap fell ~600 B per chapter until a write could not
get its bounce buffer. Fix: those allocations now use `heap_caps_realloc(..., MALLOC_CAP_SPIRAM)`
(`keep_realloc` in `rd_convert.c`). Verified on the T5: 32-chapter book converts ("ok", 14.8 s)
and free DMA heap is flat (22.6 KB) at every chapter start. The 4 KB bounce buffer and
PSRAM inflate state below were probably not needed; try dropping them. Still to check: side
button, BOOT short/long press, then the bench table.

## Original state (before the fix): blocked on the baseline

The T5 (COM105 on the author's PC) boots, joins Wi-Fi, syncs (`sync all: ok (3135 ms)`) and
downloads books, but **converting a downloaded EPUB fails with "can't write to the SD card"**.
The side button, BOOT short press and BOOT long press (sleep) were not yet checked.

Log signature (a convert job, so PR 2's Wi-Fi-hold change is not involved):

    E sdmmc_cmd: allocate_dma_buf: not enough mem, err=0x101
    E diskio_sdmmc: sdmmc_write_blocks failed (0x101)    (or sdmmc_read_blocks)

What was learned:
- IDF's `allocate_dma_buf` halves its request until a single 512-byte block fails, so the
  internal DMA heap is effectively empty at the moment of the failure. At convert start it has
  37 KB free (largest block 19 KB).
- Zip step log: on the third entry (a deflated one) free DMA heap fell 28 KB -> 5.5 KB. Cause:
  `rd_zip.c` took an 11 KB `tinfl_decompressor` and a 16 KB input buffer from the internal heap
  (`SPIRAM_MALLOC_ALWAYSINTERNAL=16384` sends every malloc <= 16 KB to internal RAM).
- After moving those out, the convert ran ~10 s longer and then a *write* failed. After routing
  `rd_write_file_atomic`/`rd_zip` I/O through a static 4 KB internal buffer, it still fails
  (4.4 s into a convert job, on a write). So another writer, or the FATFS/VFS side, still
  needs internal DMA memory that is gone. Not yet found.

## Uncommitted-before-this-commit experiments (all in this WIP commit)
- `rd_zip.c`: inflate state to PSRAM, 4 KB internal read buffer, reads via `rd_io_read`.
- `rd_cache.c` / `rd_book_internal.h`: `rd_io_read` / `rd_io_write` (static 4 KB bounce buffer
  with an atomic busy flag; falls back to 4 KB pieces from the caller's buffer).
- Earlier commit 2194f1b (4 KB chunked writes in `rd_cache.c`/`rd_sd.c`) was superseded;
  the `rd_sd.c` change is reverted here.
None of this has fixed the failure; keep or drop it once the real cause is found.

## Next steps to find the cause
1. Log `heap_caps_get_free_size(MALLOC_CAP_DMA)` / largest block at each convert step
   (per spine item, before each write) and find where it collapses; also log the failing
   write's size. Candidates: the XHTML converter (`rd_xhtml.c`, `rd_cache.c` chapter buffers,
   `grow()`/`realloc` in `rd_convert.c`: all <= 16 KB mallocs land in internal RAM), and the
   cover writer `rd_cover.c` (one big `fwrite` of a PSRAM buffer).
2. Probable real fix: lower `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` (e.g. 1024-4096) in
   `sdkconfig.defaults` so mid-size allocations go to PSRAM and internal RAM stays free for
   the SD driver. This is an sdkconfig default change: ask the owner first.
3. To rule PR 2 out, flash `5e6cf61` and run the same convert.
4. Once download + convert + open pass, check the side button, BOOT short press and BOOT long
   press, then record baselines below and start M4.

## Status of the audit items

- M4 (Wi-Fi MAX_MODEM + 15 dBm TX cap): done in `rd_wifi.c` (`radio_tune`), works (sync, download,
  convert, buttons checked on the T5). Battery gain not measured.
- M3 (HTTP keep-alive): in since 2026-12-27 (`rd_http_esp.c`). A first try was dropped: the
  author's nginx front end answered the second request on a kept connection with a plain "400 Bad
  Request" every time, never explained. The new version keeps the connection between the
  requests of one job, only after an answer was read to its end, and got no 400 from the same
  server. If one comes ("400 on a kept connection" in the log), the request is repeated
  on a new connection and nothing is kept until the next start. On the T5 the first sync after a
  start went from four TLS handshakes to one: 12.4-13.8 s to mostly 8.3-10.4 s, joining Wi-Fi
  included, with single runs of 12.9 and 16 s (Wi-Fi or the server; not traced).
- H1 (phase-scoped PM locks): tried a CPU_FREQ_MAX lock around the conversion only (PR 2 left it
  with no lock). Convert time 13.4 s vs 14.8 s: noise, so dropped; it is not clock-bound. The
  other idea (release the Wi-Fi no-light-sleep/CPU locks in idle gaps inside a job) can't be judged
  without on-battery readings and may slow downloads; not built.
- M2 (front-light lock): not started.

## Bench table (nothing measured yet)

| State | Before | After M4 | After M3 | After H1 |
|---|---|---|---|---|
| Idle on a page, light off | | | | |
| Reading, light 50% | | | | |
| Library sync | | | | |
| Download of the same mid-size EPUB | | | | |
| Conversion after it | | | | |
| Deep sleep | | | | |

Notes: while USB power is present the firmware holds a no-light-sleep lock, so USB readings
say nothing about sleep; measure on battery, or use relative checks (download time, the
`rd_net` "<job> <id>: ok (N ms)" durations, how long the radio stays up). The Wi-Fi driver
already runs `pm start, type: 1` (MIN_MODEM) by default, so M4's gain is MAX_MODEM while
associated-idle plus the TX power cap.

## Deep sleep current (2026-12-21)

Owner's overnight run on main e046bda (asleep by BOOT long press, on battery): about 8.75 mA
for 16 h, then the battery cut off. That is the GT911 touch controller in normal mode (8 mA
typical, GT911 datasheet 10.4): `rd_touch_sleep()` sent the sleep command with INT left as an
input (the datasheet asks for INT low first), and INT and RST then floated through the sleep.
LilyGo's factory firmware drives INT low, sends the command, holds RST low, and shows
0.87 mA asleep on its README bench photo.

Fixed in `rd_touch_sleep()` and `park_pins_for_sleep()` / `pca_int_clear()` /
`quiet_chips()` in `rd_board.c`. Expected after the fix: under 1 mA, in the range of LilyGo's
0.87 mA.

What firmware can't reach (schematic V1.0 24-12-24): the two ME6217 LDOs' quiescent current
(main 3.3 V and the switched LoRa/GPS rail), the BQ25896 on battery (32 uA typical, BATFET on),
the BQ27220 gauge, the SD card's own standby current (on the main 3.3 V, no switch), and the
10K pull-ups on PCA_INT and RTC_INT whenever a chip holds its INT low. Going lower than about
0.5 mA would take a board change (a load switch on the SD card, BATFET off "ship mode" with a
button wake).

Bench check, on battery only (USB power keeps parts of the board up):
1. Meter in series with the battery lead (mA range, then uA if it reads under 2 mA), USB
   unplugged.
2. Wake it, wait for the library, hold BOOT 1 s, wait 30 s for the Asleep screen to finish.
3. Read the current for a minute. Expect under 1 mA; 8 mA or more means the touch chip is
   still awake.
4. Wake with BOOT and check a tap still works (touch comes back from its reset).

| State | Before (e046bda) | After |
|---|---|---|
| Deep sleep, on battery | ~8.75 mA (16 h average) | ~4.18 mA (54 h average, 223 mAh) |

### Second pass (2026-12-24)

The owner's 54 h run after PR 8 used 223 mAh, about 4.18 mA: half the old draw, but well above
LilyGo's 0.87 mA. Nothing wakes the reader in this sleep: `sleep_now()` and `cannot_start()`
both call `t5_board_deep_sleep(0)`, EXT0 on BOOT is the only wake, and the only timer wake is the
60 s recheck when BOOT is still held down 10 s after the sleep starts. So the 4.18 mA should be
a steady draw; the bench check below tells the two apart. What was still leaking, from the
schematic (V1.0 24-12-24) and epdiy's v7 board:

- SD card MOSI (GPIO13) and SCLK (GPIO14) floated. They are RTC pads, so they lose their level
  in deep sleep unless held, they have no pull-ups (R13 and R15 are not fitted; only MISO has
  R16 10K), and the card stays powered on the main 3.3 V. A powered card with floating clock and
  command inputs can draw anywhere from nothing to a few mA, depending on the card. Now held low.
- e-paper STV (GPIO45) stayed high. epdiy idles STV high, and `gpio_deep_sleep_hold_en()` holds
  the digital pads (41, 42, 45, 48) at their last level, while the panel's logic supply (EPD_VDD,
  the TPS65185's V3P3 switch) is off in sleep: the panel was powered through its STV input. Now
  STV, STH, LEH and CKV are driven low before the hold.
- UART0 RX (GPIO44, from the GPS TX) kept the ESP32's weak pull-up into the GPS's switched-off
  rail. Now a plain input.

What firmware still can't change: SPI MISO's 10K pull-up (R16) also feeds the switched-off
LoRa radio's MISO pin, up to about 0.25 mA; and the SD card's own standby current.

Bench check, steady draw or periodic wakes (battery only, USB unplugged, meter in series with
the battery lead):
1. Sleep the reader (hold BOOT 1 s) and wait 30 s for the Asleep screen to finish.
2. Watch the meter for two minutes, with its min/max mode on if it has one. A steady reading
   is a steady draw. Jumps to 30 mA or more every so often are wakes; note how often.
3. Still asleep, push the memory card in to release it and take it out, then read the meter
   again. The drop is the card's share. Put the card back before waking the reader.

| State | Before (PR 8) | After |
|---|---|---|
| Deep sleep, card in | ~4.18 mA (54 h average) | |
| Deep sleep, card out | | |

## Idle power audit (2026-12-22)

A code audit of what wakes the chip, and what holds it awake, while a page is on screen and
nothing happens (branch polish/power). Nothing here is measured yet: the "What to measure on
the T5" list below is how to check it. Not redone: H1 (the CPU lock
around conversion was noise), M4 (modem sleep and TX cap, done).

### What woke the chip while reading, and what does now

| Source | Before | After |
|---|---|---|
| Side button (PCA9535 over I2C) | read 10 times a second | PCA9535 INT (GPIO38) and BOOT (GPIO0) as low-level interrupts that also wake light sleep; one safety-net read every 2 s once INT has proved itself; back to 100 ms polling if INT misses a press, storms or stays low |
| USB power check | every second | with the button safety net, every 2 s |
| Network task | every second, Wi-Fi off or not | when the radio's 15 s linger ends, or every 15 s while it is off |
| UI tick | every second (CPU at 40 MHz, see below) | unchanged; the battery is read from it once a minute (since slowed, see "Fewer idle wake-ups") |
| Touch safety net | 1 s once INT is trusted (earlier work) | unchanged (since slowed, see "Fewer idle wake-ups") |

That is about 13 wakes a second before (ten of them with an I2C transfer, which holds light
sleep off while it runs) and about 2 to 3 after.

### What held light sleep off

- **The front light.** Its PWM ran on the 80 MHz APB clock, which stops in light sleep, so
  the light held a no-light-sleep lock the whole time it was lit (the light-on time, 1 to 10
  minutes per touch, or always). The PWM now runs on RC_FAST with the LEDC driver's
  keep-alive sleep mode, so the chip sleeps between wakes with the light steady; RC_FAST is
  kept powered in sleep only while the light is lit (`backlight_keep_clock()`). If that clock
  can't be set up the old behaviour stays (XTAL clock, lock held while lit) with a warning.
  `power` on the console says which one runs.
- Nothing else holds a lock while a page is on screen: I2C takes one only for a transfer,
  the panel's CPU lock only for a refresh, Wi-Fi's only while held.

### Responsiveness

- **UI drawing ran at 40 MHz.** Only the panel refresh held the CPU at 240 MHz, so laying out
  and drawing a page, the library and the menus ran at the minimum clock. The UI task now
  holds a CPU lock while it handles any input or redraws, and drops it before it waits (a
  tick that changes nothing stays at 40 MHz).
- **The panel temperature** was read before every refresh (a TPS65185 conversion polled
  over I2C); it is kept for 5 minutes.
- **A toast** (and its going away) refreshed the whole panel; now only its box.

### Wi-Fi

- A try that joins nothing used to leave the radio searching for the 15 s linger; it is
  switched off at once.
- Away from every saved network, the background push every 5 minutes, the pull on opening a
  book and library covers each scanned for every network again (several seconds at the
  radio's highest current, each time). After a failed try, that automatic work now skips
  Wi-Fi for 5, 10, 20, 40 and then 60 minutes (`rd_wifi_backoff.h`); anything the user asks
  for always tries, the push before deep sleep tries once (bounded by its own 5 s Wi-Fi wait), and
  a success clears the wait.

### Memory

- cJSON's nodes (a library page or `/api/me` is thousands of small blocks, all under the
  16 KB "always internal" size) and HTTP response bodies now come from PSRAM, so a big list
  no longer fills and fragments the internal RAM the SD card's DMA and the radio need.
  The download buffer stays internal on purpose (SD DMA).
- Baseline build: 130 KB of the 342 KB internal DRAM free at link time; the biggest static
  users are the network task's static stack (16 KB, kept static on purpose), the drawing
  scratch (4 KB) and two 4 KB I/O buffers. No leak found in the paths read.

### Deep sleep and waking

- PR 8's pin parking re-checked: the button interrupts are now switched off before the pins
  are parked (`btn_stop()` first in `t5_board_deep_sleep()`), so neither line can fire or
  wake anything on the way down; EXT0 on BOOT stays the only wake.
- The gauge's learning settings were read back over I2C on every start (about 0.1 s). They
  are lost only when the gauge itself loses power, which also resets the ESP32, so after a
  deep-sleep wake the check is skipped when an RTC flag says it passed.

### Low battery

- The battery percentage shown is steadied (`batt_filter.c`): while discharging it only goes
  down, while charging only up, and a jump of 5 points or more is taken at once, so the
  header no longer flickers 41, 42, 41.
- Empty now also counts the voltage: under 3350 mV (two readings a minute apart) saves the
  position and sleeps even when the gauge's percentage lags, before the board browns out in
  the middle of a write. The percentage rule (5 % or less, twice) is unchanged.

### Findings for the reader screens (not changed here)

- The reader's background push (`push_now()`, every 5 minutes while pages turn) gives Wi-Fi
  the default 20 s; 8 s would be plenty for a known network and halves the worst case when
  one is out of range (the backoff above now bounds the repeats).
- The reader's per-second tick only checks timers; nothing in it refreshes the panel (it
  now runs every 5 s, see "Fewer idle wake-ups").

### What to measure on the T5

All on battery, USB unplugged (USB holds light sleep off), meter in series with the battery.

1. `power` on the console (with `"console": true`): CPU 40 to 240 MHz, automatic light sleep
   on, "front light: PWM on RC_FAST", "buttons: INT (trusted)" after a few presses, and no
   lock but the ones named there active while a page is on screen.
2. Reading current, light off, a page on screen, 1 minute: before vs after this branch.
3. The same with the light at 50 %: it should now be close to (2) plus the LED, not tens of
   mA more; and the light must look steady (no flicker) at 10 %, 50 % and 100 %.
4. Side button: 20 presses, each one must register (short and long); the log says
   "buttons: INT works" once. If it ever says "polling (INT missed a press)", report it.
5. Page turn: 20 turns, the `epd:` line of `power` (last refresh times), and how quick the page feels
   compared with main (drawing now at 240 MHz).
6. Away from Wi-Fi (or with the router off), read for 20 minutes: the log should show one
   failed try, then "trying again in N min" skips, and the radio off between them.
7. BOOT wake to the first page, from deep sleep, with a stopwatch: before vs after.
8. Battery header over half an hour of reading: it should only count down.

| State | main | polish/power |
|---|---|---|
| Reading, light off (mA) | | |
| Reading, light 50 % (mA) | | |
| BOOT wake to page (s) | | |

## Glyphs unpacked once (perf-glyph-cache)

Every letter on a page used to be unzipped from the compressed font each time it was drawn
(docs/DESIGN.md "Drawing text"). Now each glyph is unzipped once into PSRAM and reused. The
pixels drawn are identical (ctest `font_cache` checks every font). What the T5 should show:

1. `power` on the console after 20 page turns: the new `draw:` line gives the last screen's
   draw time in ms (before the panel update) and the cache's size. Compare the draw time with
   main, where it isn't printed: on main, time a turn from tap to the panel starting to change.
2. The `epd:` line (panel update times) should be unchanged; the panel's own refresh is not
   touched here.
3. `heap` after a few chapters and menus: internal free and largest block steady, PSRAM lower
   by the cache's size (a few hundred KB) and then flat.
4. A book with Greek or Cyrillic text, and the menus' arrows and check marks: they look as on
   main.
5. Reading current over 10 minutes with a turn every 30 s: page turns spend less time at
   240 MHz, so the average should drop a little; the idle current between turns is unchanged.

| | main | perf-glyph-cache |
|---|---|---|
| `draw:` time, reader page (ms) | n/a | |
| Tap to page change (s) | | |
| Reading, a turn every 30 s (mA) | | |

## Fewer idle wake-ups (perf-idle-wakes)

Two regular wakes were left while a page sits on screen: the UI tick (every second) and the
touch safety net. Nothing in either refreshes the panel; each wake only takes the chip out of
light sleep, and the touch one also reads the GT911 over I2C, which holds light sleep off
while it runs.

| Source | Before | After |
|---|---|---|
| UI tick (`ui_tick.h`) | every second on every screen | every 5 s on the reader, the library and menus; every second on Status, setup and phone setup, and while a toast is showing |
| Touch safety net, INT trusted | every second | every 3 s (`TOUCH_IDLE_TRUSTED_MS`) |
| Touch safety net after a wake | 250 ms until 3 touches came by INT again | the trust (or a missed INT) is kept in RTC memory, so it carries on at 3 s; a power cut starts it again |

While reading with INT trusted that is about 2.2 wakes a second less than before (1 tick and
1 safety-net read becoming 0.2 and 0.33), and in the first minutes after every wake about 4.

What it costs: idle sleep can come up to 5 s late; a tap that the touch INT ever missed
would wait up to 3 s once (it then falls back to 250 ms polling for good, as before). The
position is still saved every 10 s at most, the battery read once a minute, and the
background push still runs every 5 minutes.

### What to measure on the T5

1. `power` on the console: "ui tick: every 5000 ms" with a page on screen, "every 1000 ms"
   on Status; the touch line shows INT trusted and a 3000 ms net.
2. Reading current, light off, a page on screen, 1 minute, INT trusted (a few taps first):
   main vs this branch.
3. Sleep, wake with BOOT, and read the touch line at once: it should still say trusted.
4. 30 taps and 20 page turns: every one must register at once. If the log ever says a touch
   was found by a poll, report it.
5. Leave it on the reader past the sleep time: it should sleep within 5 s of it.

| State | main | perf-idle-wakes |
|---|---|---|
| Reading, light off (mA) | | |
| Reading right after a wake (mA) | | |
