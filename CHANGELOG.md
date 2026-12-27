# Changelog

What changed in each release of the reader. `.github/workflows/release.yml` uses the section
of a tag's version (`## 0.2.1`) as that GitHub release's notes, so write it before tagging.
New work goes under **Unreleased** and moves to a version heading when `PROJECT_VER` is raised.

## Unreleased

## 0.4.3 (2026-12-27)

- Pages read while a sync was slow are no longer lost. When the server took more than 3 seconds
  to answer and the book was closed (or the reader slept) meanwhile, the position on the card
  and on the server stayed at the older page. The reader also no longer freezes on a tap while
  a sync waits for the server. A position the card refused to save is tried again.
- Playing the audiobook of a book on another device no longer undoes pages read on the reader
  while it was offline, and a progress record that can't be read no longer resets the book.
- Opening a book checks for a newer position from your other devices even when Wi-Fi was off:
  it gave Wi-Fi 5 seconds, which joining a network often exceeds. Waking into a book no longer
  offers the page you just left as "further on elsewhere".
- Faster: a sync uses one secure connection instead of one per request, pages draw and books
  prepare quicker, the next chapter is made ready while you finish this one, and starting no
  longer tests the memory.
- Steadier: 60 KB more internal memory is free (a sync came within 2 KB of running out), a
  dictionary lookup and a download need less stack, a screen that stops answering restarts the
  reader instead of freezing it, repeated crashes in the first minute end in sleep instead of
  a restart loop, and touch is tried three times at start-up.
- A memory card error while a book is prepared says so and offers Retry; it used to leave a
  chapter out for good. Books whose contents list is damaged no longer say that part of them
  couldn't be read.
- A failed screen update is repaired by the next one. Holding the side button no longer turns
  two pages after a bus error. Switching the light from a settings page stays after Done.
  Refresh says that it is refreshing, and a second tap no longer queues a second sync.
  Cancelling a stalled download takes seconds, not up to a minute.

## 0.4.2 (2026-12-27)

- Settings > Wi-Fi saves and forgets networks for good. A network you had just added and
  tested was dropped again by the very next sync or download, which moved back to an older
  saved network (or, away from them, found none), so the new one seemed not to have saved; it
  is now saved as soon as the reader joins it, before anything else runs. A network you
  forgot while a download was using it was joined again when the link dropped. The Wi-Fi
  screen no longer freezes for up to 20 seconds after Save or Forget while the reader is busy
  on the network, and says so if the reader's memory refused the change.
- Networks from config.json can be forgotten on the reader (tap one in Settings > Wi-Fi). The
  file isn't changed: the network comes back when you add it on the reader again or change
  its entry in the file. Forgetting a network the reader saved also leaves out config.json's
  network of the same name, which used to come back right away.

## 0.4.1 (2026-12-26)

- Wi-Fi joins the saved network that is in range. The reader used to try its saved networks
  in order, and when the first one was out of reach or too faint it spent most of the wait on
  it and then could not start the next one, so a dictionary download (or a sync) failed while
  another saved network was right there. It now looks first and joins the strongest saved
  network it hears.
- When the link drops in the middle of a download, the reader joins again by itself, and the
  book or the dictionary goes on from where it stopped. A dictionary download that failed for
  want of Wi-Fi is tried again at the next sync instead of 12 hours later, and going to sleep
  no longer starts it over on waking.
- Fixes around Wi-Fi: a network you forget or replace is left at once, a new list of networks
  is tried at once instead of after the wait for earlier failures, testing a network in
  Settings > Wi-Fi works while the reader is joined to another, and the radio goes off after a
  failed test. The power-saving mode no longer slows downloads. Error messages say more
  ("signal too weak", "the router gave the reader no address", "its security isn't supported").
- config.json: a network whose password differs from the one saved on the reader is tried
  too (the router's new password may be in either), and `"wifi": null` counts as no networks
  instead of making the whole file invalid. Forgetting a network that config.json also names
  now says that the reader still joins it from the file.
- Less battery used while asleep, again. Two lines to the memory card were left floating in
  sleep (the card stays powered), and one e-paper control line stayed high into the switched-off
  panel. Both are now held low, and the GPS serial line no longer pulls up into the GPS's
  switched-off supply.
- Reading position: a page turned while offline no longer sends the phone back when the phone
  read further in the meantime; the reader checks the server first and takes the newer place.
  A position taken from the server counts as when the book was last read. A reader that
  started with no clock set no longer stamps page turns decades ahead, which made it ignore
  other devices' positions for that book.
- Books convert and open in the right place more often: contents entries past the 64th in one
  file, a heading right after loose text, a large chapter after a damaged one, a chapter with
  no `</head>`, and contents links with accented anchors.
- Non-breaking hyphens and the fi, fl and ff ligatures draw as letters instead of "?". Books
  are laid out again the first time they open. A damaged saved page table no longer crashes
  the reader, and the footer percent matches the home screen.
- The reading footer, Chapters and the "further on elsewhere" offer name the section you are
  in when one chapter file holds several.
- The dictionary finds words with æ or œ, words with non-breaking hyphens, open compounds
  such as "ice cream", and capitals outside Latin-1 in other StarDict dictionaries.
- Home and book pages: removing the last book on a page no longer leaves a blank page, a
  removed book stops showing as downloaded, the book page no longer says 100% at 99.7%, and
  Continue reading shows the big cover once it is fetched.
- Covers: some JPEGs no longer come out squashed or with black blocks, and a cut-short JPEG
  is refused at once instead of stalling the conversion.
- Updates: test versions (0.5.0-rc10 against rc9) compare correctly, and long release notes
  still show in the Install dialog.

## 0.4.0 (2026-12-25)

- The home screen no longer loads the whole library. Its first tab, **Reading**, lists the
  books you are in the middle of, here and on other devices (up to ten), the last read first.
  **Search** finds any other book, and now looks in every book library on the server. The
  library list could hold up to 2,000 books in memory (about 400 bytes each); the Reading list
  needs about 8 KB. Sorting the server's list and picking a library are gone with it; Sort
  still works on **On this reader**.
- Hold a word while reading to see its definition, offline, from a dictionary on the memory
  card (`abs-reader/dict`, see the README's **Dictionary**). Forms like "boats", "ran" and
  "John's" find "boat", "run" and "John". The dictionary, Open English WordNet 2024,
  comes with each release, and the reader puts it on the card by itself over Wi-Fi (10 MB,
  checked before it is kept) when the card has none. Holding the page away from the text still opens
  the menu.
- Pages and menus draw faster and with less work for the processor: each letter's shape is
  unpacked once and kept, instead of being unpacked again for every letter of every page. What
  is drawn is pixel for pixel the same.
- The reader wakes less often while a page sits on screen. The UI's tick, which used to
  wake the chip every second, runs every 5 s on the reader and the library (Status, setup
  and a message on screen keep the 1 s tick). Once the touch interrupt has proved itself,
  its safety-net check runs every 3 s instead of every second, and that trust now lasts
  through sleep instead of being earned again (with 250 ms checks) after every wake.

## 0.3.0 (2026-12-23)

- Ebooks you started on another device show at the top of **All books**, up to three, even
  when they aren't on the reader: tap one to download it. A downloaded book opens at the place
  you reached elsewhere, without asking.
- The phone setup page is no longer cut off when no server is set yet, a wrong server address
  can be set again from the phone, and the reader closes the page before it signs in.
- Books with many chapters open again: opening one could run out of internal memory, which
  showed "This book's prepared pages can't be read" or restarted the reader.
- After a crash the reader starts again by itself. A button or touch interrupt left on from
  before the crash froze every start-up until the reader gave up and slept.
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
- **Search** at the top of *All books*: type a word from the title and the library's ebooks
  that match are listed with their covers and "On card" marks; tap one for its page. Offline,
  no matches and server errors are said in plain words, with *Retry*.
- *On this reader* has a **Recent** order (the book read last first, from the card, works
  offline). It is the first choice there, and the order chosen is remembered. Sorting that tab
  no longer asks the server.
- The library list comes back on the tab a book was opened from, switching tabs no longer
  reads the whole card again, and each book's details are read from the card once (later
  only its reading position is checked).
- Covers: a row that already shows its cover asks for nothing, and covers that failed for a
  network error are tried again a minute later, or as soon as the server answers again.
- The *Install* question shows what's new in the release, in a few short lines.
- An update is checked against the release's SHA-256 before the new build may start: a file
  damaged on the way is refused and the running firmware stays. Releases now publish
  `abs_reader_t5.bin.sha256` and `abs_reader_t5.bin.notes` next to the image.
- About once a week, at the end of a sync that already has Wi-Fi on, the reader looks for a
  new release; Settings then shows *Update available*. It never turns Wi-Fi on for this.
- A small log on the card (`/abs-reader/log.txt`, at most 128 KB, then rotated): warnings,
  errors and key events, written in batches, never with keys, passwords or secret parts of
  addresses. After a crash, freeze or power dip the reader says once that it restarted after
  a problem; *About this reader* shows how it last started and the last problem.
- Longer battery life while reading: the side button and BOOT now wake the reader by
  interrupt instead of being checked ten times a second, the network task no longer wakes
  every second with Wi-Fi off, and the chip can sleep between wakes with the front light on
  (the light no longer keeps it awake).
- Quicker screens: pages, the library and menus are now drawn at full CPU speed (they ran
  at the lowest clock), the panel temperature is read once every 5 minutes instead of before
  every refresh, and a message box updates only its own part of the screen.
- Away from every saved Wi-Fi, the reader's background syncs stop looking for the network
  for a while (5 minutes, growing to an hour) and a failed try switches the radio off at
  once; anything you ask for still tries straight away.
- The battery percentage no longer flickers up and down, and an almost empty battery is also
  noticed by its voltage, so the reader saves and sleeps before it runs out.
- Large server lists use the big PSRAM instead of the internal memory the SD card and Wi-Fi
  need; starting from sleep skips a battery-gauge check that only matters after power-on.
- Console: `power` shows what keeps the chip awake, the button and touch interrupts, and the
  last refresh times.
- In a book, the **side button turns pages**: press for the next page, hold for a second for
  the page before (as on Kobo readers). Screen and sleep > **Side button** sets it back to
  *Light*. The light stays in the book's menu, which also gets **Clear ghosting**; on every
  other screen the button works as before.
- **Tap the bottom edge** of a page to change what the footer shows, without opening a menu.
  Two new footers: the time left in the chapter with the chapter's title and the book's
  percentage, and the time left in the whole book.
- **Back to where I was**: after Chapters, Jump to a place or the server's Jump, the footer
  says "‹ Back to 34%" for five page turns, and the menu has a row for it; a tap goes back.
- A new chapter and pages with pictures get one clean refresh, so pictures show all their
  greys and the next page starts clean.
- **Continue reading** at the top of the library (both tabs, first page): the book you are
  reading with its cover, title, author, chapter, "47% read", the time left in the book at
  your own reading speed and a progress bar. One tap opens it at your place. It replaces the
  Continue button at the bottom.
- The sleep screen shows the book's title above the cover and "47% read · chapter" with the
  battery under it (and a progress bar when there is room); the text sleep screen shows the
  same.
- *On this reader* can show your books as a **grid of covers**, nine to a page, with the title
  and how much is read under each: the button left of Sort switches between grid and list,
  and the reader remembers which.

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
