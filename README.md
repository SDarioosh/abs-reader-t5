# abs-reader-t5

An e-reader for the **LilyGO T5 E-Paper Pro** that reads the ebooks of an
[Audiobookshelf](https://www.audiobookshelf.org/) server. It shows the ebooks you are reading,
finds any other with a search, downloads EPUBs to the microSD card, shows them with adjustable text formatting, and keeps
the reading position in sync with the server both ways, so the ABS web reader, the ABS apps
and this device pick up where the others left off. Reading works offline; positions are
pushed when Wi-Fi is there.

**Status: runs on the T5** (release v0.4.3): books download, convert, open and sync on the
real reader. Not done yet: battery life per charge hasn't been measured
([docs/BATTERY-BENCH.md](docs/BATTERY-BENCH.md)). What changed in each release is in [CHANGELOG.md](CHANGELOG.md).

## Quick start (for the person reading)

Once someone has set the reader up (below), this is all there is to it:

- **Wake it:** press **BOOT**, the small button next to the USB socket. It opens on the page
  you left.
- **Turn pages:** tap the right side of the screen for the next page, the left side to go
  back, or press the **side button** (next to BOOT) for the next page and hold it for a
  second to go back. Tap the middle for the menu (contents, text size, light, sync).
- **Footer:** tap the bottom edge of the page to change what it shows (chapter, time left,
  page, a progress bar, or nothing).
- **Back to your books:** press **BOOT** once. Your place is saved and sent to the server.
  The book you are reading is at the top of the list, under *Continue reading*: tap it to go
  back to your page.
- **Light:** in a book, the menu's **Light** row; anywhere else, press the **side button**.
  (In a book's menu, *Screen and sleep > Side button: Light* makes the button switch the
  light in books too.)
- **Sleep:** hold **BOOT** for a second, or just leave it: it sleeps by itself after 10
  minutes and shows the cover of your book with how far you are.
- **Charge:** plug in the USB cable **without** holding BOOT. (Holding BOOT while plugging in
  makes the reader look dead; unplug and plug in again.)
- **A new book:** tap **Search**, type a word from the title, tap the book, then **Download**,
  then **Open**.
- **Giving it away:** Settings > About this reader > **Reset this reader**.

## Hardware

- LilyGO T5 E-Paper Pro: ESP32-S3R8 (16 MB flash, 8 MB PSRAM), 4.7" ED047TC1 960 x 540
  e-paper (driven by [epdiy](https://github.com/vroland/epdiy) 2.1.3, board v7), GT911 touch,
  BQ25896 charger and BQ27220 gauge, PCF8563 RTC, front light, microSD slot (SPI).
- Buttons: **BOOT** (next to USB) and the **side button** next to it (labelled IO48 on the
  board). The power button is hardware only.
- A microSD card, **FAT32** (exFAT is not enabled; most cards up to 32 GB come as FAT32).

The screen is used in portrait (540 x 960). Rotation (90 or 270 degrees) is in Settings.

## Setup

1. Format the card as FAT32 and create a folder `abs-reader` at its root.
2. Put a file **`/abs-reader/config.json`** in it:

```json
{
  "wifi": [
    {"ssid": "<your Wi-Fi name>", "password": "<your Wi-Fi password>"},
    {"ssid": "<another network>", "password": "<its password>"}
  ],
  "server": "https://<your-audiobookshelf-server>",
  "headers": {"<Header-Name>": "<value>"},
  "timezone": "EST5EDT,M3.2.0,M11.1.0"
}
```

| key | |
|---|---|
| `wifi` | optional, 1 to 4 networks; the reader joins the strongest one in range. You can leave it out and add networks on the reader itself: [Wi-Fi](#wi-fi) below. |
| `server` | the ABS address as you open it in a browser (a sub-path like `https://host/audiobookshelf` works) |
| `headers` | optional, up to 4 extra HTTP headers sent with every request (for example a reverse proxy's access token) |
| `timezone` | optional POSIX TZ string for the clock |
| `library` | no longer used: Search looks in every book library. Older cards that have it still work. |
| `update_url` | optional https address of a firmware image (`build/abs_reader_t5.bin`) for **Settings > Update the reader**, in place of the latest GitHub release. See [Updates](#updates). |
| `console` | optional, default `false`: `true` starts the USB serial console (`abs>`), whose commands can drive the whole reader and read the card. Turn it on for testing; leave it off on a reader you give away. The emulator always has it. |

3. Optional: **`/abs-reader/ca.pem`**, a PEM CA certificate, if your server uses a
   certificate that isn't from a public CA (self-signed or a home CA). Without it the
   reader checks the server against the usual public CAs.
4. Insert the card and switch the T5 on. The setup screen says exactly what is missing (no
   card, card not FAT, no `config.json`, a mistake in it, the sign-in failed and why) and
   has a **Retry** button.

### Signing in: the API key

The reader signs in with an **Audiobookshelf API key** (ABS 2.26 or later), not with a
username and password. There is no password on the card or on the reader. An admin makes the
key in ABS under *Settings > API Keys* (pick the user it acts as, and **no expiry**), and
whoever sets the reader up puts it on the reader from a phone, or over the USB cable.

**From a phone (no cable).** On the setup screen, tap **Set up from your phone** (it shows when
there is no key, and after a sign-in that failed because of the key). The reader joins its
Wi-Fi (add a network on the reader first if it has none) and shows a QR code and an address
like `http://192.168.1.40/?c=K7QX3M`. Connect the phone to the same Wi-Fi, scan the code (or
type the address), paste the key and tap **Save**. The reader keeps the key and signs in by
itself. If the card has a `config.json`, its `server` is used and the page asks only for the
key; without one the page asks for the server address too.

The page is open only while that screen is showing, and only for the one-time code in the QR
code: a new code comes with each visit to the screen, and after 10 wrong codes the page closes.
The page is plain HTTP on your own network (the reader has no certificate for it), so use it on
a Wi-Fi you trust, not a public one. The key goes into the reader's flash, as with the console,
and is never shown again or logged.

**Over the USB cable.** In the serial console:

```
abs> apikey https://<your-audiobookshelf-server> <the key>
```

The key is kept in the reader's flash only (never on the card) and is never printed or
logged; the reader restarts and checks it with the server the next time it has Wi-Fi. It does
not expire, there is no refresh, and an update of the reader's software does not touch it, so
the person using the reader is never signed out. The console is switched on automatically on a
reader that isn't signed in (no key yet, a wrong server, a revoked key); a signed-in reader has
none unless `"console": true` is in `config.json`. `apikey` alone says whether
a key is stored, `apikey <key>` uses the `server` from `config.json`, and `apikey clear` erases
it. With the key and the server set this way, the reader needs no `config.json` for the account
(Wi-Fi can be added on the reader itself).

The script **`tools/set-apikey.ps1`** does this for you: plug the reader in, run
`powershell -ExecutionPolicy Bypass -File tools\set-apikey.ps1`, and enter the server address and
the key (hidden as you type). It finds the reader's port itself (or pass `-Port COM5`), sends the
`apikey` command and prints the reader's answer with the key masked. It writes the key nowhere
else.

If an admin revokes the key, the reader says so and shows **Retry**; make a new key and set it
from a phone or the console. Old `username`, `password` and `keep_password` entries in `config.json` are
ignored.

The card holds everything else under `/abs-reader/`:

- `books/<item id>/`: the EPUB, `meta.json`, the converted `cache/`, `progress.json` (the
  local position and sync state) and `sleep.rdc` (the book's cover, ready for the sleep
  screen).
- `covers/`: the cover thumbnails of the lists (`<item id>-t.rdc`) and the larger
  cover of the book screen (`<item id>-d.rdc`). Safe to delete; they are fetched again.

## Build

ESP-IDF 5.4 or newer (CI uses v5.5.2):

```bash
git clone <this repository>
cd abs-reader-t5
git submodule update --init      # components/epdiy
idf.py build
```

No component registry access is needed: epdiy, cJSON and miniz's inflater are in
`components/`.

Host tests (sync, ABS client, config, book conversion and layout, cover art; plain CMake, no
ESP-IDF; needs libpng, zlib, libjpeg and libcurl development packages):

```bash
cmake -S test -B build-host && cmake --build build-host && ctest --test-dir build-host
```

## Flash

If more than one ESP32-S3 board is connected, find the T5 by its MAC before flashing, because
port names can swap between plug-ins:

```bash
python -m esptool --chip esp32s3 -p <PORT> read_mac
```

Flash only if it prints your T5's MAC (`xx:xx:xx:xx:xx:xx`; write yours down once):

```bash
idf.py -p <PORT> flash monitor
```

A board that doesn't show up as a serial port: hold **BOOT**, tap **RST**, release BOOT
(download mode), then flash again.

## Updates

After the first USB flash, the reader updates itself over Wi-Fi from this repository's
latest GitHub release: **Settings > Update the reader** reads the release's version, asks before it
installs, and *Stop update* during the download keeps the running firmware. The new build
goes into the second app slot and the reader restarts into it. The new build is kept only
once it has drawn its first screen with the memory card mounted (or run for a minute when there
is no card, or gone to sleep from a screen); if it crashes or restarts before that, the
bootloader goes back to the previous build by itself. Installing needs 30% battery or the
charger plugged in.

The *Install* question shows a short version of what's new in that release (its first few
points, without links or formatting). After the download, and before the new build may start,
the reader checks the file against the release's SHA-256: a file damaged on the way is refused
and the running firmware stays. Releases made before checksums were published install as
before, on the image's own checks.

The reader also looks for a new release by itself about once a week, but only at the end of a
sync that already has Wi-Fi on (it never turns the radio on for this). When there is one,
Settings shows *Update the reader: Update available*; nothing installs until you press it.

Release notes come from [CHANGELOG.md](CHANGELOG.md): write the new version's section (`## 0.2.2`)
before tagging, and the release workflow uses it (GitHub's generated notes when there is none).

To publish a release: raise `PROJECT_VER` in the top `CMakeLists.txt` (the reader offers a
build whose version differs from its own), commit, and push a tag `v<PROJECT_VER>` (for
example `v0.2.1`). `.github/workflows/release.yml` builds it and attaches
`abs_reader_t5.bin` (what the reader installs), `abs_reader_t5.bin.sha256` (its checksum),
`abs_reader_t5.bin.notes` (the CHANGELOG section, when there is one) and
`abs-reader-t5-usb.zip` (the files for a USB flash). The repository has to be public: the
reader has no GitHub sign-in.

To update from somewhere else, put that build's `abs_reader_t5.bin` on any https server and
add `"update_url": "https://<host>/abs_reader_t5.bin"` to `config.json` (optionally with
`abs_reader_t5.bin.sha256`, from `sha256sum abs_reader_t5.bin`, and `abs_reader_t5.bin.notes`
next to it); a server with a
self-signed or home CA certificate needs that CA in `ca.pem`, as for ABS. The default
address is `RD_UPDATE_URL` in `idf.py menuconfig` (abs-reader), for a fork.

The first flash of this version must be over USB (`idf.py flash`, or `esptool write_flash
@flash_args` from the release's zip), because it changes the partition table to two 7 MB app
slots. Settings, the session and the card are kept.

## Using it

**Home.** Two tabs: *Reading* (the books you are in the middle of) and *On this reader*
(everything on the card, works offline). The whole server library is not listed: *Search*
finds any other book. Swipe up/down or use the arrows to page, swipe left/right to switch
tabs; after a book is closed the home screen comes back on the tab it was opened from. Each
book shows its cover, title and author; covers are fetched in the background while a page is
shown and cached on the card (a plain frame stands in until one arrives, or when the book has
none).

*Reading* lists the books on the card that have a saved position and aren't finished, and the
ebooks you started on another device (up to ten, from any library, after each sync), the last
read first. A book on the card opens at your place; one that isn't here yet opens its page,
with *Download*. A downloaded book you haven't started is under *On this reader*. *Refresh*
syncs the positions of all downloaded books and looks for books started elsewhere.

On *On this reader*, *Sort* cycles *Recent* (the book read last first, from the positions on
the card, so it works offline; the first choice), title, author and newest download, and is
remembered.

**Continue reading.** When a book on the card has a saved position (and isn't finished), the
first page of both tabs starts with a panel for it: the cover, title, author, chapter, "47%
read", the time left in the book at your own reading speed, and a progress bar. Tap it to open
the book at your place. It is the book you read last (the one a wake opens), here or, after a
sync, on another device; a book hidden from "Continue" on the server isn't offered.

If no book on the card is in progress, the book you read last elsewhere is the panel. Tap it for
its page and *Download*; it then opens at the place you reached.

**Grid of covers.** On *On this reader*, the square button left of *Sort* shows the books as
a grid of covers, three by three, with the title and how much is read under each (tap a cover
for its page); the same button goes back to the list. The choice is remembered.

**Search.** *Search* at the top of the home screen (when online) opens the keyboard: type a word
from the title and *Done*. The ebooks that match, from every book library on the server, are
listed with covers and "On card" marks; tap one for its page, *Back* returns to the results,
*New search* types another. Up to 25 matches are listed; type more of the title to narrow
it. Offline, or when the server doesn't answer, it says so in plain words, with *Retry*.

**Book.** Tap a book: its cover, title and author, and *Download* (a progress bar for the download, then for "preparing the
book", a one-time conversion), *Open*, *Delete from card*, *Mark finished* / *Mark unread*
(also for books that aren't downloaded: then only the server is told).

**Reading.**

| | |
|---|---|
| tap the right two thirds | next page |
| tap the left third | previous page |
| tap the bottom edge (the footer strip, 48 px) | the next footer choice; while it says "‹ Back to 34%", back there |
| long press on a word | its definition (see [Dictionary](#dictionary)) |
| tap the top strip or the centre, long press off the text, swipe down | menu |
| swipe left / right | next / previous page |
| BOOT short | back to the home screen (position saved and pushed) |
| BOOT held 1 s | deep sleep (the screen shows the book's cover) |
| side button short | next page (*Side button: Light*: front light on / off) |
| side button held 1 s | previous page (*Side button: Light*: clean refresh) |

On every other screen the side button switches the light, and held for a second does a clean
refresh. In a book with *Turn pages* (the default), the light is the menu's **Light** row and
a clean refresh is the menu's **Clear ghosting** row.

Chapters follow each other without a stop. At the end of the book the reader offers to mark
it as finished.

The footer shows, by your choice: the chapter and the book's percentage; the time left in the
chapter with the chapter's title, and the percentage on the right; the chapter and the page in
it ("Page 3 of 12"); the chapter and the time left in it; the chapter and the time left in the
whole book; a progress bar with the chapters marked; or nothing at all. Tap the bottom edge of
the page to go to the next choice (it is saved, and only the footer is redrawn; with *Nothing*
the edge still takes the tap). The times use your own reading speed, which the reader learns
from how long you spend on each page (it starts at 250 words a minute). Below 20 % battery the
footer also says so.

**Back to where I was.** After *Chapters*, *Jump to a place* or the server's *Jump*, the
footer's left side says "‹ Back to 34%" (the place you were reading) and the menu has a **Back
to where I was** row; a tap on either goes back there. The offer stays for five page turns
after the last jump, then goes; jumping again while it shows keeps the first place. Long words are hyphenated in English books (the book's own
soft hyphens in others), only where a line would otherwise be stretched or cut badly, and a
page never ends with a heading or leaves a paragraph's single first or last line on its own.

**Menu:** *Chapters*, *Jump to a place*, *Text and font* (font Serif/Sans, size, line
spacing, margins, justified or ragged, paragraph indent or space, hyphenation on or off, and
the page footer; a sample paragraph under the rows shows each change at once), *Light*, *Sync
my place*, *Mark as finished*, *Screen and sleep* (how often the screen does a clean refresh,
fast black-and-white page turns, the sleep timeout, and what the side button does on a page:
*Turn pages* or *Light*), *Clear ghosting* (one clean refresh of the page), and after a jump
*Back to where I was*. *Back* (or BOOT) in the menu closes
the book and goes to the home screen; *Back to the book* (or a swipe up) returns to the page.
Changing the text settings re-paginates when you leave the page and keeps the first word of
the page on screen.

**Screen refresh.** Page turns use a fast non-flashing update; every 10 pages (adjustable)
the screen does one clean refresh to clear ghosting. The first page of a new chapter (turning
forward) and a page with a picture also get one, so pictures show all their greys (with
*Faster* page turns, the page after a picture too, to wipe its shadow). On demand: the menu's
*Clear ghosting*, or the side button held on any screen but a book's page (or on a page with
*Side button: Light*).

**Sleep.** After 10 minutes without a touch (adjustable) the reader saves, pushes the
position if Wi-Fi connects within a few seconds and goes into deep sleep. The sleep screen
shows the cover of the last book read, full screen with its aspect kept; the band above it
holds the title and the band under it "47% read · chapter" over "Press BOOT to wake" and the
battery (with a progress bar when the band is tall enough, as under a square cover); this
works from the library too. The image is prepared when the book is downloaded (or at the next
open or sync while online), so no Wi-Fi is needed at sleep time. Without a cover the screen
shows "Asleep", the book's title, how much is read and the chapter, as text. BOOT wakes it on
the same page.

**Charging.** Plug the USB cable in without holding BOOT. BOOT held while the cable goes in
(or while the reader restarts) puts the chip into its flashing mode: the screen keeps
whatever it showed last and nothing responds, so the reader looks dead. Unplug the cable and
plug it in again without touching BOOT and it starts normally.

**Settings** (button at the bottom of the home screen): *Light*, *Wi-Fi*, *Sync my books now*, *Turn
the screen around*, *Clear ghosting*, *Update the reader*, *About this reader* (Wi-Fi, server,
account, battery, card, version, last sync, how it last started and the last problem, and
*Reset this reader*). Every screen above the home screen has a **Back** button at the top left.

**Crash notes and the log.** The reader keeps a small log on the card,
`/abs-reader/log.txt` (at most 128 KB, then it moves to `log.old.txt` and starts again):
warnings and errors, and a line for key events (each start and why, updates). It is written in
batches, every two minutes at most, so the card isn't kept busy. Lines wait in memory that
survives a crash and sleep, so the minutes before a crash are on the card after the restart
(only switching off loses lines not yet written). It never holds the API key, Wi-Fi passwords
or the secret parts of web addresses. After a crash, a freeze (watchdog) or a power dip the
reader says once "The reader restarted after a problem", and *About this reader* shows which
and when. Without a card the log is simply not written.

**Reset this reader** (Settings > About this reader) erases everything the reader keeps in its
flash: the sign-in key, the Wi-Fi networks added on the reader, and all settings. A second
question offers to erase the reader's folder on the card too (`/abs-reader`: downloaded books,
covers, and `config.json` with its Wi-Fi passwords and server). The reader then restarts as a new
one and needs setting up again.

### Wi-Fi

**Settings > Wi-Fi** lists the networks the reader knows and adds new ones without a
computer, for example after moving house or on a trip:

1. **Add a network.** The reader listens for a few seconds and lists the networks it hears,
   strongest first (only 2.4 GHz networks show; a hidden one: **Other…**, then type its exact
   name).
2. Tap yours and type its password on the on-screen keyboard (**Shift** once for a capital,
   hold it for caps lock; **?123** for digits and symbols; **Del**, hold it to clear; the
   password shows as stars until you tap **Show**).
3. The reader tries the network once with that password, so a typo shows up now: *Saved*, or
   *Couldn't join* with the reason and **Save anyway** (a network that is simply out of reach
   right now) or **Try again**.

The reader keeps up to 4 such networks. Each time it needs Wi-Fi it listens first and joins
the strongest of its networks (these and the ones in `config.json`) that it hears; when two
are equally strong, the newest added here goes first. Tap a network in the list to **forget** it.
Networks from `config.json` show with a "config.json" tag. Forgetting one (or a network of the
same name added here) leaves it out on this reader only: the file is never rewritten, and the
network comes back when you add it here again or change its entry in the file. The passwords of networks added on the reader are kept in its flash (like the sign-in),
not on the card.

Away from every saved network, the reader stops looking for a while (5 minutes, then longer,
up to an hour) before its own background syncs try again; reading is not affected, positions
are kept and sent later, and anything you ask for (*Refresh*, *Sync now*) always tries.

**Light** (Settings, or the reader's menu): brightness by tapping a bar, Dimmer/Brighter or
quick levels, and how long the light stays on after the last touch (1, 3, 10 minutes or
always). The T5 Pro's front light is one white LED channel, so there is no colour-temperature
setting; that needs the warm-light hardware of the Lite model.

### Debug build (screenshots)

`idf.py menuconfig` > abs-reader > *Debug build* (or `CONFIG_RD_DEBUG_CONSOLE=y`) starts the USB
console without `"console": true`. `python tools/t5_shot.py COM5 out.png "tap 440 915"` runs
console commands and saves the screen (opening the port resets the board, so set
`T5_BOOT_WAIT=14`).

### How sync works

Every page turn is saved on the card first (`progress.json`, at most every 10 s and on
close/sleep) and marked as not yet sent. The position is pushed to ABS when you close the
book, every 5 minutes while reading if it changed, with *Sync now*, and before deep sleep.
Opening a book asks the server for its position (Wi-Fi gets 5 seconds; reading starts at
once either way); if another device is further on, the reader asks "Jump to ... from another
device?" (*Jump* or *Stay*; Stay makes this page the newest). *Refresh* on the home screen syncs
every downloaded book. Positions are exchanged as EPUB CFIs in ABS's own format, so the ABS
web reader opens at the same place. The device's clock is corrected from the server's
`Date` header so "newer" means the same thing on both sides. *Mark unread* deletes the
server's record, so the book is unread everywhere.

Wi-Fi is only on while something needs the server and goes off 15 s later.

## Dictionary

Hold a word on the page for a moment (about 0.7 s) to see its definition. The word gets a
frame and the definition shows in a panel in the other half of the screen, so the word stays
in sight; *More* pages through a long entry (or swipe left / right), and *Close*, a tap
outside the panel or BOOT goes back to the page. "boats", "counted", "wrote" and "John's" are
looked up as "boat", "count", "write" and "John"; a hyphenated word ("well-known") is tried
whole first, then the part under your finger. Holding the page away from the text (a
margin, a picture) still opens the menu.

The dictionary is a file set on the memory card, so lookups work offline. The reader's
default is **Open English WordNet 2024** (about 152,000 English words, 10 MB on the card,
free under CC BY 4.0; its name shows in the definition panel, as the licence asks), and the
reader **puts it on the card by itself**: every release publishes it next to the firmware
(`abs_reader_t5.bin.dict` lists the files and their SHA-256), and while the card has no
dictionary the reader downloads it after a sync with Wi-Fi up, so after an update or a fresh
flash it is there without a step of yours. Holding a word before then starts the download
and shows the definition once it has arrived (a minute or two). Each file is checked against
its SHA-256 before it is kept; it steps aside whenever the reader needs the
network for something else (opening or downloading a book, a sync) and goes on afterwards
from the byte where it stopped, and after a failed try the reader tries again 12 hours later
(or when you hold a word). It comes
from the same place as updates (`update_url` in config.json, by default the latest GitHub
release), and no ABS account is needed for it.

To use another dictionary, put a
[StarDict](https://github.com/huzheng001/stardict-3/blob/master/dict/doc/StarDictFileFormat)
one (its `.ifo`, `.idx`, `.dict.dz` or `.dict`, and `.syn` if it has one) in the folder
`abs-reader/dict` on the card instead; the first `.ifo` by name is used, and a card that has
one is never downloaded to. To make Open English WordNet on a computer with Python 3 (it is
downloaded from the WordNet project's GitHub release and checked against its SHA-256):

```sh
python3 tools/make_dict.py dict
# then copy everything in dict/ to abs-reader/dict on the card
```

To make it from a WordNet database ("WNDB") zip you already have, give the zip first:
`python3 tools/make_dict.py english-wordnet-2024.zip dict`.

`make_dict.py` also takes Princeton WordNet 3.0's `dict` folder. It writes `wordnet.ifo`,
`.idx`, `.dict.dz`, `.syn` (forms like "geese" and "ran" pointing to "goose" and "run"), a
`.rdx` index for the reader, and the dictionary's licence. Other StarDict dictionaries work
too (plain text, HTML or "XDXF"-style markup is shown as text); unzip a `.idx.gz` first. A
dictionary without a `.rdx` is indexed the first time a word is held, which takes a few
seconds once ("Preparing the dictionary…"); the `.rdx` is then saved next to it.

## Formats

**EPUB only.** Text formatting needs reflowable text: EPUB (XHTML) can be re-laid out for
any font size, but PDF would need a full rendering engine and fixed pages that are too small
on a 4.7" screen, and comics (CBZ/CBR) are images. MOBI/AZW3 are not supported either.
Those books are listed, marked as not supported. EPUBs with DRM cannot be read. Pictures
inside books (JPEG and PNG) are drawn in 16 greys, fitted to the page and centred; GIF, WebP,
progressive JPEG and SVG drawings show as "[image]" with the book's description of the
picture, if it has one.

Each EPUB is converted once after download into a compact cache on the card (this takes
seconds to a minute for a long book), so page turns don't parse XHTML.

## USB console

With `"console": true` in config.json, the USB port also carries a console (`abs>` prompt,
115200 or any baud; `idf.py monitor` works; the log is on the port either way): `help` lists
the commands. `screen <name>`, `tap <x> <y>`, `swipe <dir>` and
`button <boot|side> [long]` drive the UI without touching it; `fb` dumps the framebuffer as
base64; `wifi [on|off]`, `sync`, `ls [path]`, `rm <path>`, `sd`, `settings`, `batt`,
`light <0-100>`, `sleep`, `heap`, `power` (what keeps the chip awake, see
[docs/BATTERY-BENCH.md](docs/BATTERY-BENCH.md)), `reboot`, `apikey <server> <key>` (see [Signing in](#signing-in-the-api-key)).
The API key is never printed or logged.

## Licences

Bundled components: epdiy is LGPL-3.0, cJSON and miniz are MIT. The fonts are
Fira Sans and Literata under the SIL Open Font License (`main/fonts/OFL-*.txt`).
No dictionary is bundled: the one on the card keeps its own licence (`make_dict.py` copies it next to the files).
