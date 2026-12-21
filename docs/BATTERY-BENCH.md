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
- M3 (HTTP keep-alive): tried and dropped. Reusing the `esp_http_client` after a GET (set_url on a
  kept connection) made the author's nginx front end answer the second request with a plain
  "400 Bad Request" every time, so the first sync on boot failed. Deleting headers before
  set_url did not help; a retry on a fresh connection hid it but wasted a request. Would need a
  packet capture or a raw-socket comparison to find out why. Not worth more time unless the
  per-request TLS handshake shows up as a real cost.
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
| Deep sleep, on battery | ~8.75 mA (16 h average) | |
