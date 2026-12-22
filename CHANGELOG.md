# Changelog

What changed in each release of the reader. `.github/workflows/release.yml` uses the section
of a tag's version (`## 0.2.1`) as that GitHub release's notes, so write it before tagging.
New work goes under **Unreleased** and moves to a version heading when `PROJECT_VER` is raised.

## Unreleased

- Much less battery used while asleep. The touch controller was left running in sleep (about
  8 mA, a full battery in a week); it is now put to sleep and held in reset. The memory card's
  select line is held, the switched-off LoRa/GPS rail is no longer fed through two pins, and
  leftover interrupt flags on the clock and the I/O expander are cleared before sleeping.
- In the book's menu, **Back** (or BOOT) now closes the book and goes to the library, and
  **Back to the book** returns to the page. The separate Close book row is gone.
- Updates are kept only once the new build has drawn its first screen with the memory card
  mounted (or run for a minute without a card), so a build that fails on its first real
  screen goes back to the previous one by itself.
- Installing an update needs 30% battery or the charger.
- **Settings > About this reader > Reset this reader** erases the sign-in key, saved Wi-Fi
  networks and settings, and on a second question the reader's folder on the card, before
  the reader is given to someone else.
- Greek, Cyrillic and more Latin letters (Latin Extended-A) in the book text and on every
  screen, in place of "?".
- **Set up from your phone**: the setup screen shows a QR code; scan it on the same Wi-Fi,
  paste the API key on the page that opens, and the reader signs in. No USB cable needed. The
  console and `tools/set-apikey.ps1` still work.
- This changelog, and the README's status and quick start brought up to date.
- Pictures inside books are shown: JPEG and PNG pictures (including transparent and
  interlaced PNGs, and SVG-wrapped cover pages) are decoded once when the book is converted,
  fitted to the page in 16 greys and centred, and a picture alone in a chapter is centred on
  its page. Other formats and damaged files still show "[image]" with their description.
  Books are converted again once after this update.
- Hyphenation for English books (TeX's patterns), used only where a line would otherwise be
  badly stretched or overflow; at most two hyphenated lines in a row. **Hyphenate words** in
  Text and font turns it off. Other languages keep the book's own soft hyphens.
- Better page breaks: a heading stays with the text after it, no single first line of a
  paragraph at the bottom of a page or last line at the top, and no blank gap at a page's top.
  Books are paginated again once after this update.
- **Page footer** choice: chapter and percentage, page in the chapter, time left in the
  chapter (learnt from your own reading speed), a progress bar, or nothing. The battery shows
  in the footer below 20 %.
- Text and font shows a sample paragraph that changes as you tap, instead of "Applied when you
  go back". Clear screen, page turns and auto sleep moved to their own menu row, **Screen and
  sleep**.

## 0.2.1 (2026-12-18)

- Signs in with an Audiobookshelf API key instead of a password; the key is set over USB
  (`apikey` or `tools/set-apikey.ps1`) and kept in the reader's flash only.
- The USB console starts by itself on a reader that isn't signed in.
- A redesigned UI for non-technical users, Light settings, and on-device Wi-Fi setup with an
  on-screen keyboard.
- The setup screen writes `config.json` to the card.
- Fixed a frozen first screen (the UI task couldn't get its stack).
- The panel runs at 20 MHz (64-byte data cache lines).
- Battery: slower button polling, a shorter Wi-Fi linger, no Wi-Fi held during conversion,
  modem sleep while connected and idle, and a 15 dBm transmit power cap.
- SD card writes in 4 KB pieces, and the converter's tables in PSRAM.

## 0.2.0 (2026-12-18)

The first release: library and downloads from Audiobookshelf, EPUB conversion and reading
with text settings, two-way position sync in ABS's own format, cover art and a cover sleep
screen, plain error messages with Retry, a start-up crash guard, and updates over Wi-Fi from
GitHub releases with rollback.
