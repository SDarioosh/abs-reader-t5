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
| `sync_config` | `config.json` parsing and errors, stripping the password after the first login |
| `sync_merge` | the merge rules: every case of the Android app's `ProgressMergeTest` and `ClockSkewTest`, plus push log, apply, resetMissing rules and HTTP `Date` parsing |
| `sync_progress` | `progress.json` JSON round trip and atomic save/load (including the FAT `.tmp` fallback) |
| `sync_client` | `abs_client` against a fake transport: login with `x-return-tokens`, refresh on 401 with token rotation, legacy tokens, the ebooks filter, minified and expanded items, progress GET/PATCH/DELETE, `/api/me`, downloads via `.part` (network drop, cancel, 404, SD error) |
| `sync_engine` | the sync engine against an in-memory fake ABS: push, pull, stale echo, hide/unhide, mark unread (DELETE), offline queueing, clock skew from `Date` headers, `rd_sync_all` with resetMissing and the open book |

### Live test against a real Audiobookshelf

`tools/abs_live_test` (built by the same CMake run when libcurl's dev headers are installed;
it is not a ctest because it needs a server) signs in, lists libraries and ebooks, downloads
an EPUB, pushes a position and reads it back, has a second login ("device B") move the
position and checks the T5 code takes it, reproduces a stale echo (a slow push landing after
a page turn back), runs `rd_sync_all` (merge and reset of a discarded record), marks the book
unread (DELETE) and exercises the refresh-token flow (forced 401 and explicit refresh). Its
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
encrypted zip entry, a truncated file and a book with no container.xml.

    cmake -S test -B build-host && cmake --build build-host -j
    ctest --test-dir build-host -R book --output-on-failure

| Test | What it checks |
|---|---|
| `book_convert` | block kinds, text, runs and CFI element paths; TOC mapping; error messages; cancel and progress callback; cache rebuild |
| `book_positions` | CFI parsing (epub.js forms, ranges, `^` escapes, id assertions) and round trips; progress to position and back |
| `book_layout` | every byte on exactly one page in order, for six settings sets; a settings change keeps the page's block; cached page tables reload identically and a damaged one is rebuilt; timings |
| `book_render` | renders pages for each family and size to PNGs in `build-host/book/render`, checks nothing is drawn outside the panel and no glyph is missing |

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
| sleep screen | `gfx_image4` nibble order; renders the sleep screen (light, dark, square, tall cover, and the text fallback) to PNGs in `build-host/cover/render` and checks bars, the strip and centring |

Look at the PNGs after changing the tone curve or the sleep layout.

### Fonts

`tools/make_fonts.sh` regenerates the reader fonts; see `main/fonts/README.md`.
