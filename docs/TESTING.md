# Testing

## ABS client and progress sync (main/abs, main/sync)

### Host tests

Pure C11 with ASan/UBSan, no ESP-IDF:

```sh
cmake -S test -B build-host && cmake --build build-host -j && ctest --test-dir build-host --output-on-failure
```

The `sync_*` tests (sources in `test/sync/`):

| Test | What it covers |
|---|---|
| `sync_config` | `config.json` parsing and errors (no `wifi` is allowed; old username/password entries are ignored), the lists of Wi-Fi networks added on the reader (newest first, same name replaced, oldest dropped, forget, merge with config.json's) |
| `sync_merge` | the merge rules: every case of the Android app's `ProgressMergeTest` and `ClockSkewTest`, plus push log, apply, resetMissing rules and HTTP `Date` parsing |
| `sync_progress` | `progress.json` JSON round trip and atomic save/load (including the FAT `.tmp` fallback) |
| `sync_client` | `abs_client` against a fake transport: API key sign-in (`/api/me` with the key as Bearer, a revoked key, an outage that isn't a bad key, no refresh attempt on a 401), login with `x-return-tokens`, refresh on 401 with token rotation, legacy tokens, the ebooks filter, minified and expanded items, progress GET/PATCH/DELETE, `/api/me` walked record by record (and the progress list left out of the login and refresh answers), libraries beyond the limit (book libraries kept), downloads via `.part` (network drop keeps it and the next try continues with Range, a server that ignores Range, cancel, 404, SD error) |
| `sync_util` | small firmware helpers that need no ESP-IDF: release notes shortened for the Install dialog (bullets, first sentences, links and Markdown dropped, UTF-8 safe), the release checksum file parsed and compared, the sibling `.sha256`/`.notes` addresses, version order, and the card log's line level, secret scrubbing (URL queries, user info, Bearer tokens, `key=`/`password:` values), buffer that drops whole old lines, and rotation |
| `sync_engine` | the sync engine against an in-memory fake ABS: push, pull, stale echo, hide/unhide, mark unread (DELETE), offline queueing, clock skew from `Date` headers, `rd_sync_all` with resetMissing and the open book; the file lock is never held during a request and pages saved meanwhile are kept, an audiobook played elsewhere, an unreadable record |

### Live test against a real Audiobookshelf

`tools/abs_live_test` (built by the same CMake run when libcurl's dev headers are installed;
it is not a ctest because it needs a server) signs in, lists libraries and ebooks, downloads
an EPUB, pushes a position and reads it back, has a second login ("device B") move the
position and checks the T5 code takes it, reproduces a stale echo (a slow push landing after
a page turn back), runs `rd_sync_all` (merge and reset of a discarded record), marks the book
unread (DELETE) and exercises the refresh-token flow (forced 401 and explicit refresh; the firmware itself signs in with an API key and never refreshes). Its
cover section downloads the book's cover at 540 and 96 px, reports which decoder the device
would use, compares the built-in decoder with libjpeg on it, makes and reloads the sleep,
detail and thumbnail images, and checks an unknown item's cover is a 404.

A throwaway server with one generated test EPUB (`tools/abs_live_epub.py`, fictional text
and a generated PNG cover; `--grey` makes the cover greyscale):

```sh
tools/abs_live_server.sh up          # docker container "abs-test" on localhost:13378
build-host/tools/abs_live_test http://localhost:13378 root t5-live-test-pw
tools/abs_live_server.sh down        # removes the container and its data
```

The script's credentials exist only in that local container (override with `ABS_USER` /
`ABS_PASSWORD`, data directory with `ABS_DATA`). It turns off ABS's login rate limit there,
because each run signs in several times. To test another server, pass its URL and a test
account (or set `ABS_TEST_URL`, `ABS_TEST_USER`, `ABS_TEST_PASSWORD`; `ABS_TEST_CA` for a
private CA bundle). It writes and deletes reading progress for the first EPUB it finds, so
don't point it at an account you read with.

## Book engine (main/book, main/fonts)

### Host tests

`test/book` builds the converter, CFI code and layout with the real reader fonts against a
host stand-in for epdiy's drawing (`test/host/epdiy_host.c`, which uses epdiy's own font
structs and zlib for the compressed glyphs). The test EPUBs are generated at build time by
`tools/make_test_epubs.py` (fictional text) and cover EPUB 3 nav and EPUB 2 NCX books,
sloppy HTML, entities, CDATA, nested divs, lists, a 126 KB chapter, a data descriptor, a
missing spine file, DRM (`encryption.xml`), font obfuscation (allowed), a bad CRC, an
encrypted zip entry, a truncated file and a book with no container.xml. `images.epub` holds
pictures of every kind the converter meets (the generator writes its own PNGs and baseline
JPEGs): grey and colour JPEG, PNG in each colour type and depth, palette and alpha
transparency, interlaced, a 2400 x 3200 photo, a tall strip, a 1 px spacer, a lone plate page
and an `<svg>`-wrapped cover, `../../Images` paths, a picture used twice, and the failures
(damaged PNG and JPEG, too many pixels, too wide, missing file, GIF, web address, SVG drawing).

    cmake -S test -B build-host && cmake --build build-host -j
    ctest --test-dir build-host -R book --output-on-failure

| Test | What it checks |
|---|---|
| `book_convert` | block kinds, text, runs and CFI element paths; TOC mapping; error messages; a damaged chapter left empty and an oversized one cut short while the rest of the book converts; cancel and progress callback; cache rebuild; pictures: stored sizes, transparency on white, the spacer hidden, failures left as alt text, a reused picture stored once |
| `book_positions` | CFI parsing (epub.js forms, ranges, `^` escapes, id assertions) and round trips; progress to position and back |
| `book_layout` | every byte on exactly one page in order, for eight settings sets (with and without hyphenation); a settings change keeps the page's block; cached page tables reload identically and a damaged one is rebuilt; crafted chapters at many page heights: no orphan or widow line, a heading never ends a page, no blank paragraph at a page top, hyphen minimums (2 and 3 letters) and at most 2 in a row, no dictionary hyphens in all-caps words, digits or URLs, none in a French book; writes the Text and font sample and the progress bar footer to PNGs; pictures fit the column and page, a too-tall one starts a page, a lone plate is centred; timings |
| `book_hyph` | Liang hyphenation of known English words, capitals, minimum lengths, long words, the language check; speed |
| `book_pace` | reading speed learning, flips and long pauses ignored, outliers, NVS packing, the "time left" wording |
| `book_reading` | the footer: every choice's wording (low battery, no title, the Back chip, long titles, bad stored values), the tap cycle (each choice once, Nothing last, old NVS numbers kept), each drawn with no missing glyph in both families (`footer-split*.png` in the work dir); Back to where I was: the offer, its percent, staleness after five turns, no offer on the same page, jumping around keeps the first place, taking it ends it; which pages hold a picture; when a turn flashes clean (chapter start, picture, leaving a picture in Faster mode, never extra at "every page") |
| `book_bookinfo` | the Continue reading panel's and sleep screen's details: the contents entry of a position (by block), words left after a progress, "47% read · 5 h 10 min left" (rounded down, never 100 % early), a position from another device (no locator), no cache |
| `book_wordhit` | the word under a touch, swept over every line of real pages in 2 px steps (justified and not, three sizes, margins): each word found matches the text, with curly apostrophes, soft hyphens, words hyphenated across lines and accents; compounds (`well-known`), possessives; margins, gaps and the footer find nothing; a bad page is an error |
| `book_dict` | StarDict lookups in generated dictionaries (`test/book/make_test_dicts.py`, made-up definitions, built with `tools/make_dict.py`): forms (`.syn`, inflections, case, possessives, ligatures, curly apostrophes), the first match winning, several headwords; dictzip with small and big chunks and a plain `.dict`, the same text from each; the `.rdx` index cache built, reused and rebuilt when stale; HTML and multi-field entries, a long entry cut with "…", 64-bit offsets; the error messages (no `.idx`, gzipped `.idx`, unsorted, plain gzip, empty); timings |
| `book_reader_ui` | the reading screen itself (`main/ui/ui_reader.c`, built with stand-ins for the board, network, settings and the other screens in `test/book/reader_host` and the test) on converted books: the footer and the Jump offer name the section the page is in, also inside a chapter file; a book with nothing to show and Retry (no book left open); every page once forward to the end (asked once) and back to the first, for six books |
| `book_render` | renders pages for each family and size, and every page of `images.epub` at two margins, to PNGs in `build-host/book/render`, checks nothing is drawn outside the panel and no glyph is missing |

Look at the PNGs after changing the layout or fonts: descenders, margins, justification,
footer.

### A real book

`test_book_real` converts, paginates and renders any EPUB, checks page starts and CFI round
trips, and prints timings. Keep the book outside the repo:

    cmake -S test -B build-host -DRD_REAL_EPUB=/path/to/book.epub
    cmake --build build-host -j && ctest --test-dir build-host -R book_real -V

With Standard Ebooks' Pride and Prejudice (65 spine items, 694 KB of text) on an x86 host
with ASan: conversion 125 ms, all 1130 pages paginated in 28 ms, 5 ms to render a page.
Device timings are still to be measured.

## Cover art (main/cover, main/ui/ui_sleep.c)

`test/cover` (ctest `cover`, needs libjpeg's dev headers) builds the cover pipeline with the
host decoder (libjpeg, `test/host/rd_jpeg_libjpeg.c`) and test JPEGs generated in memory:

| Part | What it checks |
|---|---|
| fit and scale | box fitting keeps the aspect ratio; the chosen 1/2/4/8 reduction never drops below the box |
| decoders agree | the built-in decoder against libjpeg for grey, 4:4:4, 4:2:2, 4:2:0, 4:4:0, ffmpeg's 1x2 layout, restart markers and odd sizes, at four box sizes |
| bad input | progressive, truncated and bit-flipped files, a PNG and NULLs fail with an error, never crash |
| render | output size and aspect, every pixel on the 16 levels, tone stretch |
| file format | `.rdc` header, nibble order, odd widths, round trip, damaged files rejected |
| make | JPEG file to `.rdc` for each kind |
| half size | `rd_cover_half`: 2 x 2 means rounded, odd widths and heights, the padding nibble, a 200 x 300 cover to 100 x 150 |
| sleep screen | `gfx_image4` nibble order; renders the sleep screen (light and dark covers with and without the book's details, a square cover with a long title on three lines and the progress bar, a tall cover, and the text fallback with and without details) to PNGs in `build-host/cover/render` and checks bars, the title above, the details and hint below, the bar and centring; the progress line's wording |

`cover_png` (needs libpng's dev headers) checks the PNG decoder (`main/cover/rd_png.c`)
against libpng: 54 PNGs written by libpng with every filter, in each colour type, bit depth,
interlace and transparency, compared pixel for pixel at reductions 1 to 3; then truncated
data, a bad filter byte, missing rows, no IDAT, illegal depth, a palette PNG without a
palette, too wide and too many pixels, all refused with an error.

Look at the PNGs after changing the tone curve or the sleep layout.

### Fonts

`tools/make_fonts.sh` regenerates the reader fonts; see `main/fonts/README.md`.

## Setup from a phone (main/net/rd_setup_form.c)

`test/setup` (ctest `setup_form`) checks the setup page's pure parts: form decoding (`+`,
`%xx`, bad escapes, `%00`, overflow), the API key check shared with the console, server
address cleanup (scheme, trailing slashes, spaces and quotes refused), the one-time code
(alphabet, case-insensitive compare, empty never matches), HTML escaping, and that the
longest setup address fits a small QR code. In the emulator, `screen phone` opens the screen;
QEMU's user network needs `hostfwd=tcp::8080-:80` on `-nic` to reach the page from the host.

## Power policies (main/board, main/net)

`test/power` (ctest `power`) checks the pure parts of the idle and battery code: when the
button task may trust the PCA9535's INT line and sleep 2 s between safety-net polls, and when
it falls back to 100 ms polling (a press INT missed, an interrupt storm, a line held low)
(`button_idle.c`); the steadied battery percentage (only down while discharging, only up
while charging, a big jump taken at once) (`batt_filter.c`); the touch idle policy
(`touch_idle.c`); how often the UI tick runs (`ui_tick.h`); and the Wi-Fi backoff for automatic work (5, 10, 20, 40, then 60 min after
tries that join nothing; a success clears it) (`rd_wifi_backoff.c`). What they save is
measured on the T5: `docs/BATTERY-BENCH.md` "Idle power audit".

## Emulator run (main/qemu, tools/qemu)

The whole firmware also runs in Espressif's QEMU (`qemu-system-xtensa` esp_develop_9.2.2,
shipped in the `espressif/idf:v5.5.2` image), as one app: start-up, sign-in, the home screen
with covers, Search, download, reading, text settings, sync both ways, sleep and wake. It is a separate
build variant, `CONFIG_RD_TARGET_QEMU` from `sdkconfig.qemu`, built into `build-qemu/`; the
normal `idf.py build` doesn't compile any of it.

```sh
python3 tools/qemu/walk.py --out /tmp/walk   # build, flash, ABS server, walk, tear down
```

`walk.py` starts the throwaway ABS container (`tools/abs_live_server.sh`) with three generated
books (one PNG-sourced cover, so the built-in fallback JPEG decoder runs; two JPEG covers
for the ROM decoder; one is marked as started on the server, so the home screen's Reading tab
lists it before anything is downloaded), builds and boots the emulator, drives it over its serial console and
saves every screen as a PNG made from the firmware's own framebuffer, `01-boot.png` to
`17-continued-same-page.png`. It finds the book to download with Search
(`02b-search-results.png`); after the wake it goes back home, `16-home-continue.png`, and
opens the book again from the Continue reading panel. It checks the pushed position on the server, moves it there with
`PATCH /api/me/progress` and checks that the device offers the jump. It exits non-zero if a
step fails and removes both containers and the server's data at the end (`--keep` leaves
them running). The steps by hand:

```sh
tools/qemu/run.sh build              # build-qemu/
tools/qemu/run.sh flash SD_DIR       # flash image; SD_DIR/abs-reader/config.json goes in the "SD card"
tools/qemu/run.sh qemu 5555          # console on tcp 5555: nc localhost 5555, or tools/qemu/emu.py
tools/qemu/fb2png.py console.log out/  # every framebuffer dump in a console log to PNGs
```

The emulator signs in like a real reader: `walk.py` makes an API key on the throwaway server
(`POST /api/api-keys`, no expiry) and, once the first start shows the setup screen, sends
`apikey <server> <key>` over the console; the reader restarts and signs in with it. `config.json`
holds no account.

The server URL in `config.json` is `http://10.0.2.2:13378`: QEMU's user network reaches the
host there. Touch and buttons come from the console's `tap x y`, `swipe`, `button boot [long]`;
`reboot` after sleep stands for the BOOT wake.

What differs from the T5 (`main/qemu/`):

| Part | In the emulator |
|---|---|
| Wi-Fi | QEMU's OpenCores Ethernet (`open_eth`) with DHCP; "Wi-Fi off" keeps the link, because QEMU gives no new lease after the driver restarts |
| SD card | a FAT partition in flash (`partitions_qemu.csv`, 10 MB, wear levelling), made with `wl_fatfsgen.py` |
| E-paper | epdiy runs with a do-nothing board: drawing, fonts and rotation are real; each update prints the framebuffer (RLE, base64, CRC) to the console instead of driving the panel |
| Touch, buttons, RTC, fuel gauge, charger, front light | stubs (battery 80 %, clock from the server's `Date` header) |
| Deep sleep | the sleep screen is drawn, then the task stops; `reboot` restarts as a BOOT wake |
| Flash mode | DIO: in QIO mode QEMU returns the app's flash reads two bytes off |

Not covered by the emulator, so still checked on the T5: the Wi-Fi radio and its power
saving, the SD card over SPI, the panel's waveforms, refresh timing and ghosting, the GT911
touch driver and gestures, PCA9535 buttons, the I2C chips, light sleep, real deep sleep and
the EXT0 wake, the front light, SNTP, and HTTPS to a real server.

### Emulator scenarios: faults and edge cases

```sh
python3 tools/qemu/scenarios.py --out /tmp/scen     # build, flash, server, all scenarios, tear down
python3 tools/qemu/scenarios.py --no-build --only reading,chunked
```

`scenarios.py` reuses `walk.py`'s set-up, but the device reaches the server through
`tools/qemu/faultproxy.py` (port 13379), which can drop the connection, answer 401/500 or
garbage, delay an answer, cut a download short (with its real `Content-Length`, or chunked
before the last chunk) or send it chunked. The server has 62 items: walk.py's three books,
one with no cover and awkward chapters under a title with accents, CJK and an emoji (an empty
chapter, one long paragraph with a 420-letter word and a long URL, a table, nested lists,
non-Latin text; `abs_live_epub.py --edge`), one with a very long title and author, a
DRM-marked EPUB (`--drm`), a PDF and 55 small fillers, in a "Books" library behind an empty
"Audio" library that is the account's default, so Search has to look past it. `config.json`
carries an unknown field. Books are opened the way the reader offers them: Search for a word
of the title, or the Reading tab. Every scenario saves its screens as `<scenario>-<what>.png`; one failing
doesn't stop the others. The console has a `heap` command (free internal RAM and PSRAM,
the tasks' stack high-water marks) for the leak check.

| Scenario | Checks |
|---|---|
| `down_at_boot` | server unreachable at the first boot: "Sign-in failed", Retry signs in; the home screen syncs and asks for no library's item list |
| `reading` | three books started on the server, none on the card: the panel is the one read last, the Reading row under it the next, each opens its book's screen |
| `search` | Search typed on the keyboard: "filler" lists many from both book libraries (the empty default one and "Books"), a second page, one opened and Back to the results; nonsense lists none; the server down shows a message and Retry finds the book once it is back |
| `card_sort` | On this reader: four Sort presses go round Recent, title, author, newest and back, with no list request to the server |
| `card_grid` | On this reader as a grid of covers: the button left of Sort switches to the grid and back, a cell opens its book's screen |
| `server_errors` | HTTP 500, non-JSON and a dropped connection on Refresh (the sync's `/api/me`) each show a message; a clean Refresh recovers |
| `detail_edge` | the no-cover, non-ASCII book's screen; a download cut short is an error and leaves no `book.epub`; the retry works |
| `chunked` | a chunked sync answer and a whole chunked download work; one cut before its last chunk is an error |
| `drm_book` | a DRM-marked EPUB downloads and is refused with the converter's reason, not an SD card error |
| `leave_during_download` | leaving the book screen mid-download and opening it again shows the download, and only one download runs |
| `reader_edges` | before the first page stays; the empty chapter is skipped both ways; the end asks once; Go to 0 % and 100 % |
| `text_extremes` | every text setting at both ends and back: after each relayout the page still starts at or before the first word |
| `dictionary` | a word held on a plain page opens its definition (the log's `define: <word> -> <headword>` is checked against the scenario dictionary built by `make_dict.py`: inflections found, other words "Not in the dictionary"), Close and a tap outside close it and the page turns again, a press in the margin opens the menu; after a wake without the `.rdx`, "Preparing the dictionary" and the index built on the card; after a wake with no dictionary, the panel downloads one from the update server: none published (how to add one), one file damaged (refused, nothing kept, the reason shown), then a good one (the panel while it downloads; a sync meanwhile, which the download steps aside for and then continues with a `Range` request; every missing file fetched, the one already on the card not; the word looked up) |
| `offline_then_sync` | Sync with the server gone says so; the position lands after it is back |
| `server_conflicts` | marked finished on the server: the device asks, Stay pushes its page; progress deleted on the server: pushed again |
| `heap` | free internal RAM and PSRAM over three rounds of page turns and syncs: no steady loss |
| `sleep_cycles` | three sleep/wake cycles in the reader: the same page each time |
| `sleep_during_download` | sleep while a download runs: no `.part` left |
| `delete_last_then_sleep` | the last read book deleted: the Asleep screen falls back to text |
| `key_revoked` | the API key revoked (every `/api/` call answers 401): a message, no refresh tried, the key checked again; after the server accepts it again a restart signs in with the stored key |
| `update` | Status > Update against a local update server that answers with a redirect, as GitHub's latest-release links do: a missing image (404) and the same build are told; a damaged image is refused with no restart; *Stop update* halfway keeps the running build; an image whose published `.sha256` doesn't match is refused before it may start; with the right `.sha256` and a `.notes` file, the notes are read and the checksum matches; a good image (`tools/qemu/ota_image.py` stamps it 0.9.2-test) installs into the other slot and the reader restarts into it and opens the home screen |

The update scenario can't test the rollback of a build that fails its first start: the
bootloader's flash writes hang in Espressif's QEMU, so the emulator build turns rollback off
and `run.sh` writes the OTA data itself. Test that on a real T5: flash build A over USB, then
update to a build B that crashes before its first screen is drawn (or on it, with the card
mounted, before `rd_ota_confirm()` in `ui_main.c`); after the crash the reader should be back on
A and Status should show A's version.
