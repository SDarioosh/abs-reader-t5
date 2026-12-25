# abs-reader-t5 design

An Audiobookshelf (ABS) ebook reader that runs on its own on the LilyGO T5 E-Paper Pro
(ESP32-S3R8: 16 MB flash, 8 MB octal PSRAM, 4.7" ED047TC1 960x540 16-grey e-paper, GT911
touch, microSD on SPI). It signs in to an ABS server over Wi-Fi, lists the ebook libraries,
downloads EPUBs to the microSD card, renders them itself with adjustable text formatting, and
keeps the reading position in sync with ABS in both directions, so the ABS web reader and the
Android abs-reader app pick up where the T5 left off, and the other way round.

No Hardcover or other trackers.

## Sources this is built from

- **Board drivers** come from the owner's Athena PDA firmware (`SDarioosh/Athena`,
  `firmware/pda`): `t5_pins.h`, `t5_board.*` (I2C bus, PCA9535, PCF8563 RTC, BQ27220 gauge,
  BQ25896 charger, buttons, front light, power management), `pda_epd.*` (epdiy board v7 +
  refresh policy), `touch_gt911.*`, `touch_idle.*`, `gesture.*`, `gfx.*`, the Fira Sans UI
  fonts. They are copied and renamed (`rd_` prefix), BLE and feed code left out.
- **ABS server calls and sync rules** come from the owner's Android app (`SDarioosh/abs-reader`):
  `AbsClient.kt` (login with `x-return-tokens`, access/refresh tokens and the 2.26+ refresh
  flow, legacy tokens, library listing with the `ebooks.<base64("ebook")>` filter, item
  details, `GET/PATCH/DELETE /api/me/progress`, `GET /api/me`, `GET /api/items/:id/ebook`),
  `EbookLocationCodec.kt` (epub.js CFIs), `ProgressRepository.kt`/`ProgressMerge`
  (newest-wins merge with stale-echo protection) and `ServerClock.kt` (all progress times on
  the server's clock, estimated from the HTTP `Date` header).

## Format choice: EPUB only, converted once on the device

ABS stores ebooks as EPUB, PDF, CBZ/CBR and MOBI/AZW3. On a microcontroller only EPUB (and
plain text) can be reflowed, which is what text formatting options need: PDF needs a full
rendering engine (MuPDF-sized) and gives fixed pages, CBZ is images only. So the T5 reads
**EPUB**; other formats are listed but marked "not supported on this device".

Parsing XHTML on every page turn would be slow, so each book is **converted once**, right
after the download (Wi-Fi off), into a compact cache on the SD card:

```
/sdcard/abs-reader/
  config.json                 Wi-Fi + server settings, written by the owner (see README)
  ca.pem                      optional CA certificate for a self-signed server
  books/<itemId>/
    book.epub                 the downloaded file (kept so the cache can be rebuilt)
    meta.json                 title, author, ABS ids, size, format, downloaded-at
    cache/                    made by book/convert.c, deleted and rebuilt on version change
      book.idx                header, spine table, TOC, chapter sizes
      ch0000.blk ...          one file per spine item: blocks + inline style runs
      img0000.rdc ...         one per distinct picture, decoded and dithered at convert time
      pages-<hash>.pg         page break table for one settings hash, made lazily
    progress.json             local reading position + sync state (sync/progress_store.c)
```

The converter streams each spine item from the zip (central directory + raw inflate with
miniz's tinfl), runs a small tolerant XHTML tokenizer, and keeps only what a reflowing reader
needs:

- block elements become blocks: paragraph, heading 1-6, blockquote, list item, preformatted,
  horizontal rule, picture (`<img>`, or the `<image>` inside an `<svg>` wrapper; drawn from a
  pre-decoded `.rdc` file, with "[image]" plus the alt text as the fallback, see
  "Pictures in books" below);
- inline `<b>/<strong>`, `<i>/<em>/<cite>`, `<sup>/<sub>` (drawn smaller), `<br>`, `&nbsp;`,
  soft hyphens and HTML entities become style runs inside the block's UTF-8 text;
- `text-align:center` on a block (inline style or the common `.center` / `<center>` cases) is
  kept as a flag; the rest of CSS is ignored, so the owner's formatting choices always win;
- every block records the **epub.js CFI element path** of its element (`/4/2/10`: steps of
  2 x child index from `<html>`), so a page's first block gives the CFI the ABS web reader
  understands, and a CFI from the web reader finds its block again.

Text that falls outside the font coverage (Latin-1, Latin Extended-A, Greek, Cyrillic and
general punctuation: `main/fonts/README.md`) is drawn with the font's fallback glyph.

## Pagination and formatting options

`book/layout.c` lays a chapter out for one settings set and writes the page break table
(`block, byte offset` per page) to `pages-<hash>.pg`, so the next open is instant. Settings
(kept in NVS, shared by all books):

| Setting | Values |
|---|---|
| Font | Serif (Literata) or Sans (Fira Sans), each regular/bold/italic/bold-italic |
| Size | 5 steps (10, 11, 12, 14, 16 pt at the panel's 150 dpi) |
| Line spacing | 100 %, 115 %, 130 %, 150 %, 175 % |
| Margins | small / medium / large (16 / 32 / 56 px each side) |
| Alignment | left or justified |
| Paragraphs | first-line indent or a blank line between paragraphs |
| Hyphenation | on (default) or off: the book's soft hyphens, plus TeX/Liang patterns for English |
| Page footer | chapter and %, time left in the chapter and %, page X of Y in the chapter, time left in the chapter, time left in the book, a progress bar, or nothing (a tap on the footer strip cycles them) |

**Hyphenation.** `book/rd_hyph.c` is Liang's algorithm (as in TeX) over the `hyph-en-us`
patterns (4938 patterns, 14 exceptions), compiled by `tools/make_hyph.py` into a const
table in flash (`rd_hyph_en.h`, about 28 KB; entries grouped by their first two letters so a
word costs a few hundred comparisons). The line breaker only asks for a hyphen when a line
would overflow with no break, or when the line it would make stretches badly (justified:
the slack is more than half the line's spaces; ragged: more than three ems short) and it is
not the paragraph's last word. Rules: at least 2 letters before and 3 after the break, words
of ASCII letters only (no digits, URLs, words with other letters, or all-caps words), never
more than 2 hyphenated lines in a row, prose only (not headings or centred text). Patterns
are used only when the book's `<dc:language>` (kept in the cache header) is English or
missing; other languages get the book's soft hyphens only. Being a pure function of the text
and the settings, the hyphen run at a page start is recovered by replaying the block from its
start, and only when the page starts inside a word.

**Page breaks.** On top of the plain line fill, pagination keeps a heading with at least the
first two lines of what follows (a heading never ends a page, and a two-line heading is not
split), never leaves a paragraph's first line alone at the bottom (orphan) or its last line
alone at the top (widow) when the paragraph has room to give, and gives a blank paragraph at
the top of a page no height. When a rule would empty the page it is dropped for that page.
`test_layout` checks these rules, and that every byte of the chapter is on exactly one page,
over crafted chapters at many page heights.

**Footer.** The time left in the chapter comes from a reading speed learnt on the reader:
each forward turn of a page with 40 words or more, shown for at least 1.5 s, at a plausible
speed (40 to 1500 words a minute, and after three pages within three times the estimate),
moves an average, kept in NVS
(`pace`), starting at 250 words a minute and clamped to 80 to 800. Words are text bytes / 6.
The time left in the book is the text after the page (the sum of the linear chapters' sizes
times what is left of the progress) at the same pace. The battery joins the footer below 20 %
when not charging. The footer's wording, the order a tap cycles through (new choices keep
their NVS numbers; Nothing is last) and the rest of the page's small rules are pure functions
in `book/rd_reading.c`, host-tested in `test_reading`.

**Reading page input and refresh** (ideas taken from other e-ink readers: Kobo's page buttons,
Kindle and KOReader's tappable footer, KOReader's location history and its full refresh at
chapters and pictures):

- The side button turns pages on the reading page (short: next, the 1 s hold: previous) unless
  *Screen and sleep > Side button* is *Light* (`prefs.side_button`, appended to the prefs blob
  so an older blob loads with the default). `ui_main.c` asks `ui_reader_side_button()` first;
  every other screen, and a dialog over the page, keeps the light toggle and the hold for a
  clean refresh. The light and *Clear ghosting* are rows of the reader's menu. A double press
  was not used: it would delay every single press while waiting for a second one.
- The bottom 48 px of the page are taken out of the next-page zone. A tap there moves to the
  next footer choice, saves the prefs and invalidates only that strip (`ui_invalidate_area`, a
  GL16 area update that doesn't count towards the clean refresh). With *Nothing* the strip
  stays and a toast says how to bring the footer back.
- Back to where I was: `rd_back_t` keeps one place. A jump (Chapters, Jump to a place, the
  server's Jump) records the page start on screen before it, unless it lands on the same page;
  a jump while the offer is live keeps the older place. The offer ends after `RD_BACK_TURNS`
  (5) page turns, when taken, or when the book closes. While live the footer's left part is
  "‹ Back to 34%" (the bar footer becomes text) and a footer tap takes it instead of cycling;
  the menu's last row offers the same (last, so the other rows never move).
- On top of the every-N-pages clean refresh, `rd_turn_clean()` asks for one on the first page
  of a chapter reached by turning forward, on a page with a decoded picture (a block of kind
  picture with an image id between the page's start and the next page's), and with Faster
  (DU) turns on the page after a picture. Not when every turn is clean already. The reader
  invalidates clean instead of as a page; `rd_epd.c` is unchanged (a clean refresh resets its
  counter).

Fonts are epdiy compressed 4-bit fonts compiled into the app (`main/fonts/`, generated by
`tools/make_fonts.sh` with epdiy's `fontconvert.py`; both families are SIL OFL).

### Drawing text

epdiy inflates a compressed glyph every time it draws one: an 11 KB inflater state and the
bitmap are allocated from internal RAM, the glyph is unzipped, both are freed. A page of
book text is about 1,500 characters, so every page turn and every menu redraw repeated that
1,500 times (and churned the same internal heap the SD card's DMA buffers come from). All
text is now drawn through `rd_font_write()` (`main/fonts/rd_font_cache.c`), which hands epdiy
an uncompressed copy of the font whose glyphs are unzipped into PSRAM the first time each one
is drawn. Later pages only copy pixels. On a PC, getting a page's glyphs ready goes from about
5 ms to 0.3 ms; the T5's 240 MHz core is many times slower, so the saving there is larger in
absolute terms (ctest `font_cache` prints a page's draw time both ways on the host).

- Only the glyphs drawn take memory. With all of ASCII and the curly quotes drawn in the four
  reader styles and four UI fonts, the cache holds 344 KB at the default size and 408 KB at
  the largest, within a 1.5 MB budget (PSRAM is 8 MB). Past the budget the least recently drawn font is freed; with no memory at
  all a call draws from the original font, as before.
- Glyph lookups, advances and `gfx_fallback()` keep using the original `EpdFont`s; only the
  drawing call goes through the cache, so line breaks and page tables don't change.
- The fonts stay compressed in the app image on purpose: with `SPIRAM_XIP_FROM_PSRAM` the
  whole image (4.9 MB) is copied to PSRAM at every start, wake from sleep included, and
  uncompressed fonts would add 1.6 MB to that copy (and no longer fit the emulator's slots).
- `power` on the console prints the last screen's draw time and the cache's size.

The reading position is **(spine index, block index, byte offset in the block)**, which is
independent of the settings: changing the font size keeps the first word of the page on
screen. Overall progress (`ebookProgress`) = (sum of the text sizes of earlier chapters +
offset in this chapter) / total text size, which is what epub.js approximates.

## Sync with Audiobookshelf

Same rules as the Android app (`ProgressMerge`), ported to C in `sync/merge.c` with the same
tests:

- every page turn is saved locally first (`progress.json`, written at most every 10 s and on
  close/sleep), marked dirty, stamped on the server's clock (device time + offset from the
  `Date` header of the last server response, kept in NVS);
- pushes use `PATCH /api/me/progress/<itemId>` with `{ebookLocation: CFI, ebookProgress,
  isFinished, hideFromContinueListening:false}`;
- on opening a book and on "Sync now" the T5 pulls `GET /api/me/progress/<itemId>`; the
  library screen pulls `GET /api/me` (whole list). Newest wins; the server echoing a page this
  T5 already left (StaleEcho) keeps the local page and pushes again;
- a remote CFI is mapped to a block through its spine step and element path; if the path
  doesn't match a block (another app's CFI), the block is found from `ebookProgress` inside
  that chapter;
- reaching the last page offers "Mark as finished" (`isFinished:true`).

Wi-Fi is switched on only for server work (list, download, sync) and off again after
15 s idle, so reading stays on battery like the PDA. A try that joins no network switches the
radio off at once. After such a try the reader's own background work (the push every few
minutes, the pull when a book opens, library covers) skips Wi-Fi for 5 minutes, then 10, 20,
40 and at most 60 (`rd_wifi_backoff.h`), so reading away from home doesn't scan for the
networks again and again; anything the user asks for always tries, the push before sleep
tries once, and a success clears the wait.

## Tokens and credentials

The reader signs in with an Audiobookshelf **API key** (ABS 2.26+), not a username and
password. An admin makes a key with no expiry; whoever provisions the reader sets it over the
USB console (`apikey <server> <key>`, `rd_console.c`) or from a phone (below), and it is stored in NVS (`tok_a`, with the
server in `lg_srv`), never on the card and never printed. `config.json` holds the server URL
(unless the console set it) and Wi-Fi networks, and no credentials; old username, password and
keep_password entries are ignored.

The key is the Bearer token itself: no `/login`, no refresh token, no rotation, so there is
nothing to lose between two requests and no way for a session to lapse. `abs_sign_in_key`
(`abs_client.c`) checks it with `GET /api/me` and records the server's user id and username
(NVS `acc_*`, so the same key isn't checked again until the server changes). A 401 later means
the key was revoked: the account is forgotten, the key stays, one fresh check runs, and the
setup screen says why if it fails. There is no Sign out on the reader. An app update keeps NVS;
only a damaged or newer-format NVS partition is erased (`rd_settings_init`), which needs the
key set again. `abs_login` and `abs_refresh` stay in the client library for the live test and
older servers but the firmware doesn't call them. Nothing is hard-coded or committed.

Wi-Fi networks come from two places: `config.json` (read at every start) and the reader's own
list, added on the Settings > Wi-Fi screen (`ui_wifi.c`, up to 4, in NVS blob `wifi_saved`,
newest first; passwords included, as the tokens are, and never on the card or in the log).
`rd_app_apply_wifi` hands the radio the saved ones first, then config.json's (a name once,
the saved one winning). Adding a network goes through the network task: `RD_JOB_WIFI_SCAN`
lists what the radio hears (`rd_wifi_scan`), `RD_JOB_WIFI_TEST` joins the chosen network once
(`rd_wifi_try`) before it is saved. The keyboard (`ui_keyboard.c`) takes its key taps in
`on_gesture`, not as hit regions, so typing repaints only the text field.

### Setup from a phone

**Set up from your phone** on the setup screen opens `ui_phone_setup.c`. It submits
`RD_JOB_SETUP_START`; the network task takes one extra `rd_wifi_acquire` so the radio stays up
while the page is open, and `rd_setup_http.c` starts an `esp_http_server` on port 80 with a
fresh 6-character code (from `esp_random`, no 0/O/1/I/L). The screen draws the address
`http://<IP>/?c=<code>` as text and as a QR code (Nayuki's `qrcodegen`, vendored in
`components/qrcodegen/`, ECC M). `GET /` shows the form only for the right code; `POST /save`
checks the code (constant time; 10 wrong codes close the form), the server (fixed from
`config.json` when the card has one) and the key (`rd_apikey_problem`, the same check as the
console), then `rd_settings_save_key`. The UI task sees the save, toasts and runs the usual
sign-in (`ui_flow_start`). Leaving the screen submits `RD_JOB_SETUP_STOP`: the server stops and
the extra Wi-Fi hold is released. The key is never echoed, logged or put in a page; the code
is not logged either. Responses carry `Cache-Control: no-store`, `Referrer-Policy: no-referrer`
and a CSP that allows no scripts. The page is plain HTTP (no certificate on the reader), which
is the trade-off for a cable-free setup on a home network; the README says so. The form
parsing and checks are pure (`net/rd_setup_form.c`) and host-tested (`test/setup`). **Reset
this reader** needs nothing extra: the key is in NVS, which it erases.

HTTPS uses the ESP-IDF certificate bundle; a self-signed server works by putting its CA (or
the certificate itself) in `ca.pem`. Plain `http://` works for a LAN server.

## Cover art

Covers come from ABS's `GET /api/items/:id/cover?width=W&format=jpeg` (without `format=jpeg`
ABS sends WebP). They are decoded once, at download or fetch time, into small ready-to-blit
images on the SD card, so neither the list nor the sleep screen decodes a JPEG.

**Pipeline** (`main/cover/`): probe the JPEG header, decode to 8-bit grey at the largest
1/2/4/8 reduction that still covers the target box, stretch the tone (0.5 % black and white
points, gamma 0.85, for the e-paper's flat mid-tones), resample with area averaging, then
Floyd-Steinberg (serpentine) to the panel's 16 grey levels. Big buffers come from PSRAM.

**Decoders.** The device uses the ESP32-S3's ROM TJpgDec when the probe says it can (baseline,
three components, luma sampling 1x1, 2x1 or 2x2), with its built-in scaling. ABS resizes
covers with ffmpeg, which keeps a PNG source's full chroma and writes every component with
sampling 1x2; TJpgDec rejects that. So there is also a small built-in baseline decoder
(`rd_jpeg.c`, luma only: it Huffman-decodes every block but transforms only Y), used for
those files and whenever TJpgDec fails. JPEG-sourced covers come out 4:2:0 and take the ROM
path. Progressive or 12-bit files are refused cleanly and the book keeps the placeholder;
ABS's resize always writes baseline. Host tests use libjpeg behind the same
`rd_jpeg_decode_grey()` and check the built-in decoder against it.

**File format** (`.rdc`): a 12-byte header (`"RDC4"`, width and height as u16 little-endian,
version 1, bits per pixel 4, two reserved bytes), then rows of `(w+1)/2` bytes in epdiy's
nibble order (even x in the low nibble, 0xF white; an odd row's last nibble is 0xF). Written
to `.tmp` and renamed.

| File | Box | Made |
|---|---|---|
| `covers/<id>-t.rdc` | 48 x 72 | library rows, from a 96 px download, a page at a time |
| `covers/<id>-d.rdc` | 200 x 300 | book screen, from a 540 px download |
| `books/<id>/sleep.rdc` | 540 x 960 | at download, or the next open or sync while online |

The library asks the net task for the shown page's missing thumbnails (`RD_JOB_COVERS`)
after drawing it; paging abandons the job, a known miss (404, undecodable) is not asked
again until restart, and the results arrive as one fast area update of the thumbnail column.
Sleep reads `last_book` and draws its `sleep.rdc` centred with white bars (black if the
cover's edges are dark, the text then white). Each bar at least 44 px tall is used: the one
above for the title (FONT_BIG on up to three centred lines when it fits, else one SemiBold
line), the one below for "47% read · chapter" over "Press BOOT to wake" and the battery, with a
progress bar between them when the bar has room (a square cover); a bar with room for one
line gets only the hint. The text screen (no image) shows the same line and bar under the
title. The details come from the card, not the network: the title from `meta.json` (or the open
book), the position from the open book's record in RAM or `progress.json`, and the chapter
from `book.idx` (`book/rd_bookinfo.c`). The sleep screen uses a clean (GC16) refresh.

The library's Continue reading panel and the cover grid of *On this reader* draw a 100 x 150
cover: the book screen's `-d.rdc` halved (`rd_cover_half`, a 2 x 2 mean, no JPEG decode),
kept in the same RAM cache (7.5 KB each), with the thumbnail as the fallback. A book without
a `-d.rdc` is remembered and not looked for again until the card changes.

## Pictures in books

Pictures are decoded **once, during conversion**, like covers, so a page turn only copies
4-bit rows. After a chapter's XHTML is parsed, each picture block's `src` is resolved against
the chapter's path in the zip (`../Images/a.png`, `%20` escapes, `#fragments` dropped; `data:`
URIs and web addresses are not fetched). Each distinct file is decoded once per book and
shared by every block that uses it (`img0000.rdc`, numbered in order of first use).

- **Formats.** Baseline JPEG goes through the cover decoders (ROM TJpgDec or the built-in
  one). PNG has its own decoder, `main/cover/rd_png.c`: every colour type and bit depth,
  palette and `tRNS` transparency, Adam7 interlacing; transparent pixels are composited on
  white (the page colour). It streams: tinfl inflates into a 32 KB window, each row is
  unfiltered against the previous one and folded straight into an integer box reducer, so a
  2400 x 3200 picture never exists at full size. Interlaced PNGs need the whole grey image
  first and are capped at 4 Mpx. GIF, WebP, progressive JPEG and SVG drawings are not
  decoded: the block keeps the "[image]" placeholder with its alt text.
- **Size.** The stored size fits a 508 x 904 box (the text column at the narrowest margin and
  the full text height) and never enlarges a picture more than 2x, so a small icon stays
  small. Then the cover pipeline runs: tone stretch, area resample, Floyd-Steinberg to 16
  greys. Pictures under 3 px either way (spacers, tracking pixels) are hidden.
- **Limits.** Files over 6 MB, pictures over 8192 px a side or 24 Mpx, and damaged files are
  refused per picture; the book still converts and those blocks show their alt text. All
  decode buffers come from PSRAM. Cancelling a conversion is checked before each new picture.
- **Layout.** A picture is one unbreakable "line" as tall as it is drawn: scaled down (never
  up) to the column width and the page's text height, centred, and moved to the next page
  when it does not fit under the text above it. A chapter that is only one picture (a plate or
  an `<svg>` cover page) is also centred vertically. All positions inside a picture are offset
  0, so a reading position or CFI on a picture page is the picture's block.
- **Drawing.** The book keeps the last two decoded pictures in memory (a 508 x 762 picture is
  about 190 KB, in PSRAM), so turning back and forth over a picture does not re-read it. At
  the stored size the rows are copied; at a wider margin it is area-averaged and dithered
  again on the fly. If the `.rdc` file is missing, a light frame marks the picture's place.

The block record gained the picture id and its stored size, so `RD_BOOK_CACHE_VERSION` (2) and
the layout version (2) were bumped: books converted by an older build are converted again on
open and their page tables rebuilt.

## Dictionary

A long press on the reading page (`gesture.c`'s 700 ms `GESTURE_LONG`) first asks the layout
for the word under the finger; only when there is none (a margin, a picture, between
paragraphs, the footer strip) does it open the menu as before.

- **The word.** `rd_layout_word_at()` walks the page exactly as rendering does (the same
  line breaks, justification and fallback glyph widths) but draws nothing, stops at the line
  whose box holds the touch and picks the nearest letter within 12 px. A word is letters
  (Latin, Greek, Cyrillic, ligatures) joined by apostrophes, soft hyphens and zero-width
  joiners; it also reports the "compound" across hyphens (`well-known`), the box to frame and,
  for a word hyphenated across lines, the piece on this line plus its hyphen.
- **The file format.** StarDict, read straight from the card (`main/book/rd_dict.c`): it is
  the format most free dictionaries come in, the index is sorted so a lookup is a binary
  search, and `.dict.dz` (dictzip) compresses in independent ~58 KB chunks, each inflated with
  miniz's tinfl. Open English WordNet is 7 MB compressed text plus a 3 MB index.
- **Memory.** The 3 MB `.idx` isn't loaded. A sparse index keeps every 64th entry's file
  offset (152,000 words: 2,400 offsets, under 10 KB in PSRAM), so a lookup reads one 64-entry
  stretch of the `.idx` through a 2 KB buffer, then one dictzip chunk (58 KB, PSRAM). That
  sparse index is cached in `<name>.rdx` (checked against the `.idx`'s size and first 4 KB);
  without one, open builds it in one pass over the `.idx`. Lookups take a fraction of a
  millisecond on the host; on the card a few SD reads.
- **Forms.** The word as written, lower-cased and without a possessive is looked up first
  (exact case preferred, so "Paris" before "paris"), with the `.syn` file's other forms
  (WordNet's irregular forms: "geese", "ran"). Only if none is found are regular inflections
  tried, finest-grained first ("riding" → "ride" before "rid", "stopped" → "stop", "happily"
  → "happy", "leaves" → "leaf"), the first one in the dictionary winning. Up to three
  headwords show, the first in the title.
- **Text.** Entries can be plain text, HTML or XDXF-style markup: tags become line breaks or
  "• ", entities are decoded and the text is cut (with "…") at 3,000 bytes, under gfx_wrap's
  buffer; More pages through it.
- **Screen.** `ui_define.c` is an overlay (like the dialog): the page below is redrawn, the
  word framed, the panel put in the half without the word and sized to its text (at most
  half the screen). Its partial refresh leaves the page untouched apart from the panel.
- **Getting it onto the card.** The dictionary doesn't fit in the firmware (10 MB against a
  7 MB app slot), so `release.yml` publishes it next to the image: `abs_reader_t5.bin.dict`
  (sha256sum lines) and the files. `rd_ota_dict_install()` (`main/net/rd_ota.c`) reads that
  list from `update_url`'s folder with the image's rules (https, the certificate bundle for the
  default), streams each file to `<name>.part` while hashing it, keeps it only when the
  SHA-256 matches and writes the `.ifo` last, so `rd_dict_open` never sees half a dictionary;
  a file already there with the right hash is skipped, and a `.part` left by a stopped try
  is continued with a `Range` request (hashed first; a 200 starts it over, and a continued
  file that doesn't match is fetched whole once). It runs as the network task's
  `RD_JOB_DICT`, a long job (sleep stops it, and the `.part` stays) that steps aside for any other job: its progress callback stops it when the queue isn't
  empty, it is queued again behind that job, and `rd_net_busy_but_dict()` (what Open, Delete
  and the reader's position push check) doesn't count it, so it never holds a book up. It is
  queued after a sync that had Wi-Fi up while the card has no `.ifo` (NVS `dict_try` holds a
  failed try off for 12 hours), or by the panel when a word is held; the panel polls
  `rd_net_dict_state()` each second and looks the word up when the job ends.
- **Making a dictionary.** `tools/make_dict.py` turns WordNet's WNDB files (Open English
  WordNet, Princeton WordNet 3.0) into StarDict with a `.syn` from the exception lists and the
  `.rdx` precomputed, so the reader never has to index it on the card. With only an output
  folder it downloads the default, Open English WordNet 2024, from a pinned release URL and
  refuses it unless its SHA-256 matches.

## Module map

```
main/
  app_main.c            boot: board, SD, display, settings, the card log, UI loop
  app/                  app state, settings, network task and jobs, the card log (rd_log)
  board/                T5 drivers from Athena (rd_board, rd_epd, rd_touch, gesture, gfx)
  storage/              SD card (SDSPI, FAT, mounted at /sdcard), small file helpers
  net/                  Wi-Fi station, esp_http_client transport (rd_http_ops_t)
  abs/                  ABS client (pure C over rd_http_ops_t), JSON models, config.json
  sync/                 progress store, merge rules, clock offset, sync engine
  book/                 zip + tinfl, OPF/NCX/nav, XHTML -> blocks converter, layout, render, dictionary
  cover/                JPEG probe/decoders (ROM TJpgDec, built-in), PNG decoder, grey/dither, .rdc files
  ui/                   screens: setup, libraries, books, book detail, reader, menus, definitions, sleep
  fonts/                epdiy fonts (UI: Fira Sans; reading: Literata, Fira Sans)
test/                   host tests (CMake + ctest, no ESP-IDF): abs, sync, book, layout, cover
tools/                  font generator, test-EPUB generator, dictionary maker, host ABS CLI for live testing
```

Pure modules (`abs/`, `sync/`, `book/`, `cover/`) build on the host and are unit-tested in CI; the
ABS client is also exercised end to end against a real Audiobookshelf container by
`tools/abs_live_test` (host build with libcurl).
