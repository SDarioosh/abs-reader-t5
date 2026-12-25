#!/usr/bin/env python3
"""Edge cases and faults in the emulator (docs/TESTING.md "Emulator scenarios").

Like walk.py (whose set-up it reuses) but the device talks to the server through
tools/qemu/faultproxy.py, which can drop, delay, cut short or garble answers. The library has
62 items: walk.py's three books, one with no cover and awkward chapters (an empty one, one
huge paragraph with a very long word and URL, a table, nested lists, accents, CJK, Arabic,
emoji) under a non-ASCII title, one with a very long title and author, a DRM-marked EPUB, a
PDF, and 55 small fillers. Books are opened the way the reader offers them: Search, or the
Reading tab.

usage: tools/qemu/scenarios.py [--out DIR] [--work DIR] [--no-build] [--keep] [--only a,b]
Scenarios run in order in one emulator session (later ones use books the earlier ones
downloaded); --only runs a subset by name, which may then skip what it depends on.
Exits non-zero when a scenario fails. Screens go to --out as <scenario>-<what>.png.
"""
import functools
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import urllib.request
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import walk  # noqa: E402
from faultproxy import FaultProxy  # noqa: E402

PROXY_PORT = int(os.environ.get("PROXY_PORT", "13379"))
UPDATE_PORT = int(os.environ.get("UPDATE_PORT", "13380"))
EDGE = "Caf\u00e9 \u00dcnicode & \u65e5\u672c\u8a9e \u2014 Edge Book \U0001F600"
LONG = ("The Extraordinarily Long and Winding Title of a Book Whose Name Does Not Fit on Any "
        "Line of This Small Screen, Volume Two")
LONG_AUTHOR = "An Author With a Remarkably Long Pen Name That Also Overflows the Row"
FILLERS = [f"Zz Filler {i:02d}" for i in range(1, 56)]
EXTRA = [("Edge Author", EDGE, ["--no-cover", "--chapters=4", "--edge"]),
         (LONG_AUTHOR, LONG, ["--jpeg", "--style=2"]),
         ("Locked Author", "Locked Test Book", ["--drm", "--no-cover"])]

# sc_dictionary: the dictionary's words (n noun, v verb) and what a held word of the test books'
# text ("the lantern keeper counted the boats and wrote the tide tables by hand, ...") is
# looked up as; any other word isn't in it.
DICT_WORDS = [("n", "lantern"), ("n", "keeper"), ("n", "boat"), ("v", "count"), ("n", "tide"),
              ("n", "table"), ("n", "hand"), ("n", "line"), ("n", "test"), ("n", "text"),
              ("n", "page"), ("n", "chapter"), ("v", "write")]
DICT_HEADS = {"lantern": "lantern", "keeper": "keeper", "boats": "boat", "counted": "count",
              "tide": "tide", "tables": "table", "hand": "hand", "line": "line", "test": "test",
              "text": "text", "paged": "page", "chapter": "chapter", "wrote": "write"}

# Portrait UI coordinates (540 x 960).
SORT = (464, 132)  # On this reader: Recent, title, author, newest
READING_TAB, CARD_TAB = (70, 132), (250, 132)  # "Reading", "On this reader"
VIEW = (391, 132)  # On this reader: the Grid / List button left of Sort (Recent, title or newest)
SEARCH = walk.SEARCH                       # the header's Search button (both tabs)
NEW_SEARCH = (106, 914)
# A word that finds each book the scenarios open (the keyboard types letters and spaces).
WORDS = {"Lantern Test Book": "lantern", "Harbour Ledger": "harbour", "Quiet Orchard": "orchard",
         EDGE: "edge", "Locked Test Book": "locked", LONG: "winding"}
REFRESH = (468, 914)
RETRY = (97, 914)
STAY = (385, 560)
MENU_GOTO, MENU_CLOSE = (270, 244), (270, 564)
GOTO_BAR_Y, GO = 455, (270, 913)
DELETE = (401, 913)
UPDATE = (270, 570)  # Settings: the "Update the reader" row (sixth, rows 84 px from y 108)
DIALOG_FIRST_X = 155  # a two-button dialog's first button ("Install"); its y is in the log


def row_xy(i):
    return (270, 210 + 88 * i)


ROWS = 8         # library rows a page
PANEL_SLOTS = 2  # the Continue reading panel takes two rows at the top of a tab's first page


def text_xy(row, plus):
    y = 138 + 60 * row  # Text and font rows (ui_reader_menu.c SET_ROW)
    return (492 if plus else 420, y)


class Scenarios(walk.Walk):
    def __init__(self, out, work, port):
        super().__init__(out, work, port)
        self.proxy = None
        self.failed = []
        self.updates = None  # the update server's folder (update_url's file)
        self.update_srv = None
        self.update_slow = 0
        self.update_piece = 32768
        self.update_ranges = []                          # (path, first byte) of each Range asked

    # ---- set-up ----

    def server_up(self):
        data = walk.ABS_DATA
        gen = os.path.join(walk.ROOT, "tools/abs_live_epub.py")
        for author, title, opts in walk.BOOKS[1:] + EXTRA:
            d = os.path.join(data, "books", author, title)
            os.makedirs(d, exist_ok=True)
            walk.sh(sys.executable, "-I", gen, os.path.join(d, "book.epub"), title, author, *opts)
        for t in FILLERS:
            d = os.path.join(data, "books", "Filler Author", t)
            os.makedirs(d, exist_ok=True)
            subprocess.run([sys.executable, "-I", gen, os.path.join(d, "book.epub"), t, "Filler Author",
                            "--no-cover", "--chapters=1"], check=True)
        d = os.path.join(data, "books", "Pdf Author", "Plain PDF Item")
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "book.pdf"), "wb") as f:  # a minimal one-page PDF
            f.write(b"%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj 2 0 obj<</Type/Pages/Kids"
                    b"[3 0 R]/Count 1>>endobj 3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]"
                    b">>endobj\ntrailer<</Root 1 0 R>>\n%%EOF\n")
        walk.sh("sh", os.path.join(walk.ROOT, "tools/abs_live_server.sh"), "up")
        self.token = walk.api("POST", "/login", body={"username": walk.ABS_USER,
                                                      "password": walk.ABS_PASSWORD})["user"]["accessToken"]
        self.api_key = walk.make_api_key(self.token)  # used by sc_setup's re-sign-in
        lib = next(x for x in walk.api("GET", "/api/libraries", self.token)["libraries"]
                   if x["name"] == "Books")
        self.lib = lib["id"]
        # An empty "Audio" library ahead of "Books": the account's default library is then
        # not the one config.json names ("library": "Books"), which must still open first.
        os.makedirs(os.path.join(data, "metadata", "audio-empty"), exist_ok=True)
        audio = walk.api("POST", "/api/libraries", self.token,
                         {"name": "Audio", "mediaType": "book",
                          "folders": [{"fullPath": "/metadata/audio-empty"}]})["id"]
        walk.api("POST", "/api/libraries/order", self.token,
                 [{"id": audio, "newOrder": 1}, {"id": self.lib, "newOrder": 2}])
        default = walk.api("POST", "/login", body={"username": walk.ABS_USER,
                                                    "password": walk.ABS_PASSWORD})["userDefaultLibraryId"]
        print(f"default library: {'Audio' if default == audio else default}", flush=True)
        want = len(walk.BOOKS) + len(EXTRA) + len(FILLERS) + 1
        for _ in range(90):
            res = walk.api("GET", f"/api/libraries/{self.lib}/items?limit=200", self.token)["results"]
            if len(res) >= want:
                break
            time.sleep(1)
        self.ids = {i["media"]["metadata"]["title"]: i["id"] for i in res}
        print(f"{len(self.ids)} items on the server", flush=True)
        self.proxy = FaultProxy(PROXY_PORT, f"http://127.0.0.1:{walk.ABS_PORT}").start()

    def sd_folder(self):
        sd = super().sd_folder()
        cfg_path = os.path.join(sd, "abs-reader", "config.json")
        with open(cfg_path) as f:
            cfg = json.load(f)
        cfg["server"] = self.server_url = f"http://10.0.2.2:{PROXY_PORT}"
        cfg["update_url"] = f"http://10.0.2.2:{UPDATE_PORT}/latest/download/abs-reader.bin"  # sc_update: redirects, as GitHub does
        cfg["an_unknown_field"] = {"ignored": [1, 2, 3]}  # extra fields must not matter
        with open(cfg_path, "w") as f:
            json.dump(cfg, f, indent=1)
        self.put_dictionary(os.path.join(sd, "abs-reader", "dict"))
        return sd

    def put_dictionary(self, dest):
        """sc_dictionary's dictionary: the test books' words (made-up definitions), built by
        tools/make_dict.py from a small WordNet-style folder (test/book/make_test_dicts.py)."""
        sys.path.insert(0, os.path.join(walk.ROOT, "test", "book"))
        import make_test_dicts as mtd  # noqa: E402
        # each with many senses: the entries take more than one panel (More)
        mtd.WORDS = [("noun" if pos == "n" else "verb", w,
                      [(f"made-up meaning number {k} of the word {w}, long enough to wrap", f"a {w} here")
                       for k in range(1, 15)], [])
                     for pos, w in DICT_WORDS]
        mtd.EXC = {"verb": [("wrote", "write")], "noun": [], "adj": []}
        src = os.path.join(self.work, "dict-wndb")
        shutil.rmtree(src, ignore_errors=True)
        mtd.wndb(src)
        shutil.rmtree(dest, ignore_errors=True)
        walk.sh(sys.executable, "-I", os.path.join(walk.ROOT, "tools", "make_dict.py"), src, dest,
                "--name", "scenario", "--title", "Scenario Dictionary")

    # ---- helpers ----

    def lead(self):
        """Rows the Continue reading panel takes at the top of On this reader's first page
        (the library logs the panel at every rescan of the card: "continue reading: <id>")."""
        got = self.log_since(0, r"library: continue reading: ")
        return PANEL_SLOTS if got and not got[-1].rstrip().endswith(": none") else 0

    def search_order(self, since):
        """Item ids in the order the device lists its last search: the search requests it
        made since the proxy mark, replayed (ebooks only, as abs_search keeps them)."""
        ids = []
        for _, _, path, _ in self.proxy.requests(since, path=r"/api/libraries/[^/]+/search"):
            for b in walk.api("GET", path, self.token).get("book", []):
                media = b["libraryItem"].get("media") or {}
                if (media.get("ebookFile") or {}).get("ebookFormat") or media.get("ebookFormat"):
                    ids.append(b["libraryItem"]["id"])
        return ids

    def open_detail(self, title):
        """From home: Search for a word of the title, then open the book's result row."""
        e = self.e
        self.home()
        p, m = self.proxy.mark(), e.mark()
        self.tap(SEARCH, quiet=2)
        self.type_text(WORDS[title])
        e.wait_for(r"library: search: (\d+) ebook", 90, since=m)
        e.settle(2, 60)
        page, row = divmod(self.search_order(p).index(self.ids[title]), ROWS)
        for _ in range(page):
            self.act("swipe up", quiet=2)
        m = e.mark()
        self.tap(walk.search_row(row), wait=r"detail: ")
        line = e.wait_for(rf"detail: {self.ids[title]}: ", 10, since=m)
        return line.string.split(": ")[-1]

    def reader(self):
        """The reader on the last opened book (as the scenario before left it, or after a
        failure there): the console's "screen reader" opens it or pops back to it."""
        # no frame to wait for when the reader is already showing: an unchanged screen is
        # not refreshed (rd_epd.c skips it)
        self.act("screen reader", quiet=3, frame=False)
        time.sleep(1)
        self.e.settle(3, 60)

    def close_reader(self):
        """BOOT short: the reader closes (position saved, pushed) and the list shows."""
        self.e.cmd("button boot")
        time.sleep(3)
        self.e.settle(2, 60)

    def home(self):
        """The home screen, Reading tab, first page, whatever screen the last scenario left
        (a book left open in the reader stays open until another one is opened)."""
        self.act("screen library", quiet=2, frame=False)  # no frame if already showing
        # the home screen keeps the tab it was left on: back to "Reading"
        self.e.cmd(f"tap {READING_TAB[0]} {READING_TAB[1]}")
        time.sleep(1)
        for _ in range(8):
            self.e.cmd("swipe down")
            time.sleep(0.3)
        self.e.settle(3, 60)

    def poke(self, xy, wait_s=3.0):
        """A tap that may change nothing on screen (no redraw to wait for)."""
        self.e.cmd(f"tap {xy[0]} {xy[1]}")
        time.sleep(wait_s)
        self.e.settle(1.5, 30)

    def heap(self):
        m = self.e.mark()
        self.e.cmd("heap")
        line = self.e.wait_for(r"heap: internal free", 10, since=m).string
        stk = self.e.wait_for(r"stack left:", 10, since=m).string
        v = dict(re.findall(r"(internal free|psram free) (\d+)", line))
        return int(v["internal free"]), int(v["psram free"]), line.split("heap: ")[1], stk.strip()

    def log_since(self, m, pattern):
        return [x for x in self.e.lines[m:] if re.search(pattern, x)]

    def server_progress(self, item):
        try:
            return walk.api("GET", f"/api/me/progress/{item}", self.token)
        except Exception:  # noqa: BLE001 - 404: none
            return {}

    def check(self, cond, what):
        if not cond:
            raise AssertionError(what)

    def shot(self, name, frame=None):
        super().shot(f"{self.cur}-{name}", frame)

    # ---- scenarios ----

    def sc_down_at_boot(self):
        """Server unreachable at the first boot: the setup screen says so; Retry signs in."""
        e = self.e
        e.wait_for(r"net: sign-in : ", 180)
        e.settle(3)
        self.shot("setup-error")
        self.check(any("Sign-in failed" in x or "network" in x.lower() for x in e.lines),
                   "no sign-in error")
        self.proxy.down = False
        m = e.mark()
        self.tap(RETRY, wait=r"net: sign-in : ok", timeout=120)
        e.wait_for(r"library: home: synced", 120, since=m)
        e.settle(4)
        self.shot("home")
        self.check(not self.proxy.requests(path=r"/api/libraries/[^/]+/items"),
                   "the home screen asked for a library's item list")
        return "home after Retry, no item list asked for"

    def sc_reading(self):
        """Books started on the server and not on the card: the panel shows the last read,
        Reading lists the rest last read first, and each opens its book's screen."""
        e = self.e
        books = ["Zz Filler 10", "Zz Filler 11", "Zz Filler 12"]
        for t in books:                          # read in this order: 12 last
            walk.api("PATCH", f"/api/me/progress/{self.ids[t]}", self.token,
                     {"ebookLocation": "epubcfi(/6/2!/4/2)", "ebookProgress": 0.2})
            time.sleep(1.2)
        self.home()
        m = e.mark()
        self.tap(REFRESH, wait=r"library: home: synced", timeout=90)
        e.settle(3)
        self.shot("reading")
        got = self.log_since(m, r"library: started elsewhere: ")
        n = int(got[-1].rstrip().rsplit(" ", 1)[1]) if got else -1
        self.check(n == 3, f"{n} started elsewhere, not 3")
        m = e.mark()
        self.tap(walk.PANEL, wait=r"detail: ", timeout=30)
        self.check(self.log_since(m, rf"detail: {self.ids['Zz Filler 12']}: on the server"),
                   "the panel isn't the book read last")
        self.act("button boot", quiet=2)
        m = e.mark()
        self.tap(row_xy(PANEL_SLOTS), wait=r"detail: ", timeout=30)
        self.check(self.log_since(m, rf"detail: {self.ids['Zz Filler 11']}: "),
                   "the first row under the panel isn't the book read next to last")
        self.act("button boot", quiet=2)
        for t in books:                          # back as it was for the scenarios after
            p = self.server_progress(self.ids[t])  # deleted by the progress entry's own id
            if p.get("id"):
                walk.api("DELETE", f"/api/me/progress/{p['id']}", self.token)
        self.tap(REFRESH, wait=r"library: home: synced", timeout=90)
        return "panel: Zz Filler 12, then Zz Filler 11 (last read first)"

    def sc_search(self):
        """Search from home: many matches (paged) in every book library, one opened and
        Back, none, and the server down (a plain message, Retry finds them once it is back)."""
        e = self.e
        notes = []
        self.home()
        m, p = e.mark(), self.proxy.mark()
        self.tap(SEARCH, quiet=2)
        self.type_text("filler")
        line = e.wait_for(r"library: search: (\d+) ebook", 90, since=m)
        e.settle(3, 60)
        self.shot("filler")
        self.check(int(line.group(1)) >= 8, f"too few filler matches: {line.string}")
        libs = {re.search(r"/api/libraries/([^/]+)/search", x[2]).group(1)
                for x in self.proxy.requests(p, path=r"/api/libraries/[^/]+/search")}
        self.check(len(libs) == 2 and self.lib in libs,
                   f"searched {len(libs)} libraries, not the empty default one and Books")
        notes.append(f"filler: {line.group(1)} from {len(libs)} libraries")
        self.act("swipe up", quiet=2)               # second page of results
        m = e.mark()
        self.tap(walk.search_row(0), wait=r"detail: ")
        self.act("button boot", quiet=2)            # back to the results
        self.shot("back-to-results")

        m = e.mark()
        self.tap(NEW_SEARCH, quiet=2)
        self.type_text("qqqzz")
        line = e.wait_for(r"library: search: (\d+) ebook", 90, since=m)
        e.settle(3, 60)
        self.shot("none")
        self.check(line.group(1) == "0", f"nonsense matched: {line.string}")

        self.proxy.down = True
        m = e.mark()
        self.tap(NEW_SEARCH, quiet=2)
        self.type_text("edge")
        e.wait_for(r"net: search .*: ", 90, since=m)
        e.settle(3, 60)
        self.shot("server-down")
        self.proxy.down = False
        m = e.mark()
        self.tap(REFRESH, quiet=2)                  # Retry sits where Refresh does
        line = e.wait_for(r"library: search: (\d+) ebook", 90, since=m)
        e.settle(3, 60)
        self.check(int(line.group(1)) >= 1, f"Retry found nothing: {line.string}")
        notes.append(f"down then Retry: {line.group(1)}")
        self.act("button boot", quiet=2)            # back to the library
        return "; ".join(notes)

    def sc_card_sort(self):
        """On this reader: Sort goes round Recent, title, author, newest from the card alone
        (no server request) and is kept across a restart of the list."""
        e = self.e
        self.tap(CARD_TAB, quiet=2)
        n0 = len(self.proxy.requests(path=r"/api/libraries"))
        m = e.mark()
        labels = []
        for _ in range(4):
            self.tap(SORT, quiet=2)
            labels.append(e.wait_for(r"on this reader: sort (\d)", 20, since=m).group(1))
            m = e.mark()
        self.shot("card-sort")
        self.check(len(self.proxy.requests(path=r"/api/libraries")) == n0, "a card sort asked the server")
        self.check(labels[-1] == "0", f"four presses didn't come back to Recent: {labels}")
        self.tap(READING_TAB, quiet=2)
        return f"sorts {labels}"

    def sc_card_grid(self):
        """On this reader as a grid of covers: Grid shows nine cells a page (the panel takes
        the first row), a cell opens its book's screen, List goes back."""
        e = self.e
        self.home()
        self.tap(CARD_TAB, quiet=2)
        m = e.mark()
        self.tap(VIEW, quiet=3)
        self.check(e.wait_for(r"on this reader: grid", 20, since=m), "Grid didn't switch")
        self.shot("grid")
        cell = (100, 460) if self.lead() else (100, 284)  # the first book's cell
        self.tap(cell, wait=r"detail: ", timeout=30)
        self.shot("grid-detail")
        self.act("button boot", quiet=3)
        self.shot("grid-back")
        m = e.mark()
        self.tap(VIEW, quiet=3)
        self.check(e.wait_for(r"on this reader: list", 20, since=m), "List didn't switch back")
        self.tap(READING_TAB, quiet=2)
        return "grid, a cell's book screen, list"

    def sc_server_errors(self):
        """500, garbage JSON and a dropped connection on Refresh; then a clean Refresh."""
        e = self.e
        notes = []
        self.home()
        for action, arg, name in (("status", (500, "Internal Server Error"), "http500"),
                                  ("garbage", None, "garbage"), ("down", None, "down")):
            if action == "down":
                self.proxy.down = True
            else:
                self.proxy.add("GET", r"/api/me(\?|$)", action, arg=arg, count=1)
            m = e.mark()
            self.tap(REFRESH, wait=r"library: home: sync failed", timeout=90)
            e.settle(3)
            self.proxy.down = False
            self.shot(name)
            err = self.log_since(m, r"net: sync all ")
            notes.append(err[-1].split("net: ", 1)[1] if err else "?")
        m = e.mark()
        self.tap(REFRESH, wait=r"library: home: synced", timeout=90)
        e.settle(3)
        self.shot("recovered")
        return "; ".join(notes)

    def sc_detail_edge(self):
        """The no-cover book with a non-ASCII title: detail, then a download cut short on
        every try (no book on the card), then Download again carries on from the cut."""
        e = self.e
        item = self.ids[EDGE]
        state = self.open_detail(EDGE)
        e.settle(3)
        self.shot("detail")
        self.check(state == "on the server", f"detail says {state}")
        # the first try and both automatic retries are cut, 1000 bytes each
        self.proxy.add("GET", r"/api/items/.*/ebook", "truncate", arg=1000, count=3)
        m = e.mark()
        self.tap(walk.BOTTOM, wait=rf"net: download {item}: ", timeout=180)
        e.settle(3)
        self.shot("download-cut")
        res = self.log_since(m, rf"net: download {item}: ")[-1]
        self.check(": ok" not in res, "a cut download counted as complete")
        self.check(len(self.log_since(m, r"net: download dropped: trying again")) == 2,
                   "a cut download wasn't tried again twice")
        m = e.mark()
        e.cmd(f"ls /sdcard/abs-reader/books/{item}")
        time.sleep(2)
        listing = " ".join(self.e.lines[m:])
        self.check(not re.search(r"book\.epub(?!\.part)", listing), "a partial book.epub is on the card")
        m = e.mark()
        self.tap(walk.BOTTOM, wait=rf"net: download {item}: ok", timeout=180)
        e.settle(3)
        self.shot("downloaded")
        self.check(self.log_since(m, r"http: download: continuing at 3000 bytes"),
                   "Download again started over instead of carrying on from the cut")
        return f"cut download: {res.split(': ', 2)[-1]}; retry carried on from 3000 bytes: ok"

    def sc_chunked(self):
        """Chunked answers (as reverse proxies send): a sync and a whole download work, a
        download cut before its last chunk (on every try) doesn't count as a book though
        its retries carry on from the cut, and the next download finishes it."""
        e = self.e
        item = self.ids["Lantern Test Book"]
        self.home()
        self.proxy.add("GET", r"/api/me(\?|$)", "chunked", count=1)
        m = e.mark()
        self.tap(REFRESH, wait=r"library: home: synced", timeout=90)
        e.settle(3)
        self.open_detail("Lantern Test Book")
        self.proxy.add("GET", r"/api/items/.*/ebook", "chunked", arg=4096, count=3)
        m = e.mark()
        self.tap(walk.BOTTOM, wait=rf"net: download {item}: ", timeout=120)
        e.settle(3)
        cut = self.log_since(m, rf"net: download {item}: ")[-1]
        self.shot("chunked-cut")
        self.check(": ok" not in cut, "a download cut before its last chunk counted as complete")
        self.check(self.log_since(m, r"http: download: continuing at 4096 bytes"),
                   "the retry after a chunked cut started over instead of carrying on")
        # the .part may already hold every byte (only the last chunk's end was missing): the
        # server may then refuse the Range, and the download starts over, chunked again
        self.proxy.add("GET", r"/api/items/.*/ebook", "chunked", count=2)
        m = e.mark()
        self.tap(walk.BOTTOM, wait=rf"net: download {item}: ", timeout=180)
        whole = self.log_since(m, rf"net: download {item}: ")[-1]
        self.check(": ok" in whole, f"a whole chunked download failed: {whole}")
        e.settle(3)
        how = self.log_since(m, r"http: download: (continuing|can't continue) at")
        return (f"cut: {cut.split(': ', 2)[-1]} (retries carried on); whole: ok"
                f"{' (' + how[-1].split('download: ')[1] + ')' if how else ''}")

    def sc_drm_book(self):
        """A DRM-marked EPUB: downloaded, refused with a message about the book (not the card)."""
        e = self.e
        item = self.ids["Locked Test Book"]
        self.home()
        self.open_detail("Locked Test Book")
        m = e.mark()
        self.tap(walk.BOTTOM, wait=rf"net: download {item}: ", timeout=180)
        e.settle(3)
        self.shot("downloaded")
        res = self.log_since(m, rf"net: download {item}: ")[-1].split(": ", 2)[-1]
        self.tap(walk.OPEN, quiet=4)
        self.shot("open")
        msg = self.log_since(m, r"detail: .*result: ")
        self.check(msg and "SD card" not in msg[-1], f"the book screen blames the card: {msg}")
        return f"job: {res}; screen: {msg[-1].split('result: ')[1] if msg else '?'}"

    def sc_leave_during_download(self):
        """Back out of the book screen mid-download and come back to it."""
        e = self.e
        item = self.ids["Harbour Ledger"]
        self.home()
        self.open_detail("Harbour Ledger")
        # long enough that the download is still running when the book screen is back, also
        # when the emulator is slow to draw it
        rule = self.proxy.add("GET", rf"/api/items/{item}/ebook", "delay", arg=40, count=1)
        m = e.mark()
        self.tap(walk.BOTTOM, quiet=1)
        time.sleep(2)
        self.act("button boot", quiet=2)               # back to the search results
        m2 = e.mark()
        self.tap(walk.search_row(0), wait=r"detail: ")  # the same book again
        state = e.wait_for(rf"detail: {item}: ", 10, since=m2).string.split(": ")[-1]
        e.settle(2)
        self.shot("reopened-mid-download")
        self.tap(walk.BOTTOM, quiet=2)                   # Download again (or Cancel)
        e.wait_for(rf"net: download {item}: ", 120, since=m)
        time.sleep(8)
        e.settle(4, 120)
        rule.count = 0
        runs = self.log_since(m, rf"net: download {item}: ")
        self.check(state == "downloading", f"the book screen showed '{state}' during its download")
        self.check(len(runs) == 1, f"{len(runs)} download jobs ran for one book")
        self.shot("after")
        return f"reopened screen: {state}; jobs: {[r.split(': ', 2)[-1] for r in runs]}"

    def sc_reader_edges(self):
        """Edge book: the huge paragraph, the empty chapter skipped both ways, the end
        dialog, before the first page, Go to 0 % and 100 %."""
        e = self.e
        item = self.ids[EDGE]
        self.home()
        self.open_detail(EDGE)
        self.tap(walk.OPEN, wait=rf"reader: opened {item}", timeout=120)
        e.settle(3)
        self.shot("first-page")
        m = e.mark()
        self.poke((60, 500))                             # before the first page: stays
        self.check(not self.log_since(m, r"reader: page "), "turned back before the first page")
        pages, end = [], False
        for _ in range(80):
            m = e.mark()
            self.poke(walk.NEXT, 1.0)
            if not self.log_since(m, r"reader: page "):
                end = True
                break
            pages.append(self.log_since(m, r"reader: page ")[-1].split("page ")[1])
            if len(pages) > 1 and pages[-2].startswith("0:") and not pages[-1].startswith("0:"):
                self.shot("after-chapter-1")             # the page after the first chapter
        self.shot("end-dialog")
        self.check(end, "no end of book after 80 turns")
        spines = sorted({p.split(":")[0] for p in pages})
        self.check("1" not in spines, "the empty chapter got a page")
        self.tap(STAY, quiet=2)                          # Not now
        m = e.mark()
        self.poke(walk.NEXT)                             # the end again: no second dialog
        self.check(not self.log_since(m, r"reader: page "), "turned past the last page")
        self.tap(walk.MENU)
        self.tap(MENU_GOTO)
        self.tap((16, GOTO_BAR_Y))                       # 0 %
        self.tap(GO, quiet=3)
        self.shot("goto-0")
        self.tap(walk.MENU)
        self.tap(MENU_GOTO)
        self.tap((523, GOTO_BAR_Y))                      # 100 %
        self.tap(GO, quiet=3)
        self.shot("goto-100")
        back = []
        for _ in range(80):                              # back across the empty chapter
            m = e.mark()
            self.poke((60, 500), 1.0)
            got = self.log_since(m, r"reader: page ")
            if not got:
                break
            back.append(got[-1].split("page ")[1])
            if back[-1].startswith("0:"):
                break
        bs = [b.split(":")[0] for b in back]
        self.check(bs and bs[-1] == "0" and "1" not in bs,
                   f"going back from the end: chapters {sorted(set(bs))}")
        # mid-book again for the next scenarios
        self.tap(walk.MENU)
        self.tap(MENU_GOTO)
        self.tap((270, GOTO_BAR_Y))
        self.tap(GO, quiet=3)
        return f"{len(pages)} pages, chapters {spines}; back from the end through chapters {sorted(set(bs))}"

    def sc_text_extremes(self):
        """Every text setting at both ends and back: the page keeps its first word."""
        self.reader()
        e = self.e
        for _ in range(3):
            self.poke((60, 500), 1.0)                  # somewhere mid-book
        rel = []
        plan = [[(1, True)] * 4 + [(2, True)] * 4 + [(3, True)] * 2,      # biggest
                [(1, False)] * 4 + [(2, False)] * 4 + [(3, False)] * 2,   # smallest
                [(0, None), (4, None), (5, None), (6, None)],              # toggles
                [(0, None), (4, None), (5, None), (6, None)]]              # and back
        for i, taps in enumerate(plan):
            self.tap(walk.MENU)
            self.tap(walk.MENU_TEXT)
            for row, plus in taps:
                xy = (480, 138 + 60 * row) if plus is None else text_xy(row, plus)
                self.tap(xy, quiet=1.5)
            m = e.mark()
            self.tap(walk.BOTTOM, quiet=4)
            self.shot(f"settings-{i}")
            r = self.log_since(m, r"reader: relayout: ")
            rel += [x.split("relayout: ")[1] for x in r]
        for line in rel:
            want, got = line.split(" now on the page from ")
            ws, wb, wo = map(int, want.split(":"))
            gs, gb, go = map(int, got.split(":"))
            self.check((gs, gb, go) <= (ws, wb, wo) and gs == ws,
                       f"relayout moved past the first word: {line}")
        self.check(len(rel) == 4, f"{len(rel)} relayouts for 4 changes")
        return "; ".join(rel)

    def long_press(self, xy, **kw):
        return self.act(f"tap {xy[0]} {xy[1]} long", **kw)

    def define_at(self, xy):
        """Holds a word: returns (word, what it was looked up as) from the "define:" line, or
        None when no definition opened (the menu, a margin)."""
        m = self.e.mark()
        self.long_press(xy, quiet=2.5)
        got = self.log_since(m, r"define: \S+ -> ")
        if not got:
            return None
        line = re.sub(r"\x1b\[[0-9;]*m", "", got[-1]).rstrip()
        w, head = re.search(r"define: (\S+) -> (.*?)(?: \(\d+ bytes.*)?$", line).groups()
        return w, head

    def define_fetch(self, xy):
        """Holds a word while the card has no dictionary: waits for the download the panel
        starts to end, and returns (word, the panel's last verdict)."""
        e = self.e
        m = e.mark()
        self.long_press(xy, quiet=1)
        e.wait_for(r"define: \S+ -> ", 30, since=m)
        if self.log_since(m, r"define: \S+ -> getting the dictionary"):
            e.wait_for(r"dictionary download ended", 240, since=m)
            e.wait_for(r"define: \S+ -> (?!getting)", 30, since=m)
        e.settle(2, 30)
        line = re.sub(r"\x1b\[[0-9;]*m", "", self.log_since(m, r"define: \S+ -> ")[-1]).rstrip()
        return re.search(r"define: (\S+) -> (.*?)(?: \(\d+ bytes.*)?$", line).groups()

    def close_definition(self):
        m = self.e.mark()
        line = self.log_since(0, r"define: panel at y ")[-1]
        x, y = map(int, re.search(r"close at (\d+),(\d+)", line).groups())
        self.tap((x, y), quiet=2)
        return m

    def wake(self):
        """Deep sleep and the wake into the open book (as sc_sleep_cycles)."""
        m = self.e.mark()
        self.e.cmd("button boot long")
        self.e.wait_for(r"QEMU-DEEP-SLEEP", 90, since=m)
        self.act("reboot", wait=r"reader: opened .* at", timeout=120, quiet=4)

    def sc_dictionary(self):
        """Hold a word on the page: its definition over the page (inflections found, words not
        in the dictionary said so), Close and a tap outside; held in the margin: the menu. Then
        without the dictionary's index cache (built again on the card), and with no dictionary
        (the panel gets it from the update server)."""
        try:
            return self.dictionary()
        finally:
            # the scenarios after this one take up the reader where the one before left it
            # (self.reader()): on the edge book, not the plain one held here
            edge = self.ids[EDGE]
            self.e.cmd("button boot")                    # a panel left open (a failure) closes
            time.sleep(2)
            if self.open_detail(EDGE) != "on the card":    # run alone (--only): not there yet
                self.tap(walk.BOTTOM, wait=rf"net: download {edge}: ok", timeout=180)
                self.e.settle(3)
            self.tap(walk.OPEN, wait=rf"reader: opened {edge}", timeout=180)
            self.e.settle(3)

    def dictionary(self):
        e = self.e
        title = "Lantern Test Book"
        item = self.ids[title]
        self.home()
        if self.open_detail(title) != "on the card":
            self.tap(walk.BOTTOM, wait=rf"net: download {item}: ok", timeout=180)
            e.settle(3)
        self.tap(walk.OPEN, wait=rf"reader: opened {item} at", timeout=180)
        e.settle(3)
        for _ in range(2):
            self.poke(walk.NEXT, 1.0)                    # a page of plain paragraphs
        seen, found, missing, shots = [], 0, 0, set()
        for i, xy in enumerate([(80, 300), (200, 300), (330, 420), (150, 560), (420, 640),
                                (260, 760), (100, 200), (380, 250)]):
            got = self.define_at(xy)
            if not got:                                  # between words (a number, a gap): the menu
                seen.append(f"{xy}: menu")
                self.tap(walk.BOTTOM, quiet=2)           # Back to the book (BOOT would close it)
                continue
            word, head = got
            want = DICT_HEADS.get(word.lower(), "not found")
            self.check(head == want, f"{word} looked up as {head}, not {want}")
            seen.append(f"{word}->{head}")
            found += head != "not found"
            missing += head == "not found"
            kind = "not-found" if head == "not found" else "definition"
            if kind not in shots:
                shots.add(kind)
                self.shot(kind)
                more = re.search(r"more at (\d+),(\d+)", self.log_since(0, r"define: panel at y ")[-1])
                if kind == "definition":
                    self.check(more, "a long entry has no More")
                    m = e.mark()
                    self.tap(tuple(map(int, more.groups())), quiet=2)
                    self.check(self.log_since(m, r"define: page 2 of \d+"), "More didn't show the next lines")
                    self.shot("definition-more")
            if i % 2:
                self.close_definition()
            else:
                self.tap((270, 100) if xy[1] < 480 else (270, 880), quiet=2)   # outside the panel
            m = e.mark()
            self.poke(walk.NEXT, 1.0)                    # the reader has the taps again
            self.check(self.log_since(m, r"reader: page "), "the page didn't turn after the definition closed")
            self.poke((60, 500), 1.0)                    # and back
        self.check(found >= 3 and missing, f"wanted both kinds of word: {seen}")
        # a word whose definition takes more than one panel isn't in this dictionary; the
        # margin: the menu, as before
        m = e.mark()
        self.long_press((3, 500), quiet=2.5)
        self.check(not self.log_since(m, r"define: "), "the margin opened a definition")
        self.shot("margin-menu")
        self.tap(walk.BOTTOM, quiet=2)                   # Back to the book
        # after a wake without the .rdx: the panel says it is preparing, the index is read
        # from the .idx and the .rdx written again
        dict_dir = "/sdcard/abs-reader/dict"
        self.act(f"rm {dict_dir}/scenario.rdx", frame=False, quiet=1)
        self.wake()
        m = e.mark()
        self.long_press((200, 300), quiet=1)
        e.wait_for(r"define: \S+ -> preparing the dictionary", 20, since=m)
        e.wait_for(r"define: \S+ -> (?!preparing)", 60, since=m)
        e.settle(2, 30)
        self.check(self.log_since(m, r"dictionary \".*\", \d+ words \(index built\)"),
                   "the index wasn't built again")
        self.tap((270, 100), quiet=2)                    # outside the panel (at the bottom)
        # after a wake with no dictionary on the card, the panel gets the release's from the
        # update server (update_url's folder: abs-reader.bin.dict and the files it lists)
        self.act(f"rm {dict_dir}/scenario.ifo", frame=False, quiet=1)
        self.update_server()
        for f in os.listdir(self.updates):
            os.remove(os.path.join(self.updates, f))
        self.wake()
        # none published: the panel says how to add one
        got = self.define_fetch((200, 300))
        self.check(got and got[1] == "no dictionary", f"with none published: {got}")
        self.shot("no-dictionary")
        self.close_definition()
        # published, one file damaged on the way: refused, nothing half-installed
        pub = os.path.join(self.work, "dict-published")
        self.put_dictionary(pub)
        lines = []
        for name in sorted(os.listdir(pub)):
            shutil.copyfile(os.path.join(pub, name), os.path.join(self.updates, name))
            with open(os.path.join(pub, name), "rb") as f:
                lines.append((hashlib.sha256(f.read()).hexdigest(), name))
        manifest = os.path.join(self.updates, "abs-reader.bin.dict")
        with open(manifest, "w") as f:
            f.writelines(f"{'0' * 64 if n.endswith('.dict.dz') else h}  {n}\n" for h, n in lines)
        got = self.define_fetch((200, 300))
        self.check(got and got[1].startswith("no dictionary (download failed: scenario.dict.dz doesn't match"),
                   f"damaged download: {got}")
        self.shot("download-failed")
        self.close_definition()
        # published as release.yml does: the definition shows once it is on the card (slowly,
        # to see the panel while it downloads); files already there aren't fetched again
        with open(manifest, "w") as f:
            f.writelines(f"{h}  {n}\n" for h, n in lines)
        # as after an update: nothing of it on the card but the .syn (kept: not fetched again)
        for _, n in lines:
            if not n.endswith(".syn"):
                self.act(f"rm {dict_dir}/{n}", frame=False, quiet=0.5)
        self.update_slow, self.update_piece = 1, 512     # the .idx (9 KB) takes some 18 s
        self.update_ranges.clear()
        m = e.mark()
        self.long_press((200, 300), quiet=1)
        e.wait_for(r"define: \S+ -> getting the dictionary", 30, since=m)
        e.wait_for(r"dictionary: getting scenario\.idx", 90, since=m)
        e.settle(1.5, 20)
        self.shot("downloading")
        # another job meanwhile (a sync): the download steps aside for it, then goes on from
        # the bytes it has with a Range request
        time.sleep(4)
        m2 = e.mark()
        e.cmd("sync")
        e.wait_for(r"dictionary: after the next job", 60, since=m2)
        e.wait_for(r"sync (all|book) \S*: ", 90, since=m2)  # its job ran (whatever came of it)
        e.wait_for(r"dictionary: going on after \d+ bytes", 90, since=m2)
        self.update_slow, self.update_piece = 0, 32768
        self.check(any(p.endswith("scenario.idx") and b > 0 for p, b in self.update_ranges),
                   f"the .idx wasn't continued with a Range request: {self.update_ranges}")
        e.wait_for(r"dictionary download ended \(on the card\)", 240, since=m)
        e.wait_for(r"define: \S+ -> (?!getting)", 30, since=m)
        e.settle(2, 30)
        line = re.sub(r"\x1b\[[0-9;]*m", "", self.log_since(m, r"define: \S+ -> ")[-1]).rstrip()
        word, head = re.search(r"define: (\S+) -> (.*?)(?: \(\d+ bytes.*)?$", line).groups()
        # the word is looked up in the dictionary that arrived (found, or not in it)
        self.check(self.log_since(m, r'dictionary "Scenario Dictionary", 600 words') and
                   head == DICT_HEADS.get(word.lower(), "not found"),
                   f"after the download: {word} -> {head}")
        self.check(self.log_since(m, r"dictionary installed: "), "no install logged")
        got_files = {re.sub(r"\x1b\[[0-9;]*m", "", g).rstrip().rsplit(" ", 1)[1] for g in self.log_since(m, r"dictionary: getting \S+")}
        want = {n for _, n in lines if not n.endswith(".syn")}
        self.check(want <= got_files and not any(n.endswith(".syn") for n in got_files),
                   f"not every missing file fetched, or the .syn fetched again: {sorted(got_files)}")
        self.shot("downloaded")
        self.close_definition()
        return (f"{found} defined, {missing} not in the dictionary: {', '.join(seen)}; downloaded, "
                f"then {word} -> {head}")

    def sc_offline_then_sync(self):
        """Read offline (server gone), then reconnect: the queued position lands."""
        self.reader()
        e = self.e
        item = self.ids[EDGE]
        self.proxy.down = True
        for _ in range(3):
            self.poke((60, 500), 1.0)
        m = e.mark()
        self.tap(walk.MENU)
        self.tap(walk.MENU_SYNC, wait=r"net: sync book .*: ", timeout=120)
        e.settle(3)
        self.shot("sync-offline")
        failed = self.log_since(m, r"toast: Sync failed")
        self.proxy.down = False
        m = e.mark()
        self.tap(walk.MENU)
        self.tap(walk.MENU_SYNC, wait=r"net: sync book .*: ok", timeout=120)
        e.settle(3)
        p = self.server_progress(item)
        dev = self.log_since(0, r"reader: page ")[-1].split("page ")[1]
        self.check(failed, "no 'Sync failed' toast offline")
        self.check(p.get("ebookLocation"), f"server has no position: {p}")
        return f"offline toast: {bool(failed)}; server now {p.get('ebookLocation')} at " \
               f"{p.get('ebookProgress', 0):.3f} (device page {dev})"

    def sc_server_conflicts(self):
        """Server marked finished; server progress deleted; server older than the device."""
        self.reader()
        e = self.e
        item = self.ids[EDGE]
        notes = []
        walk.api("PATCH", f"/api/me/progress/{item}", self.token,
                 {"isFinished": True, "ebookProgress": 1.0})
        m = e.mark()
        self.tap(walk.MENU)
        self.tap(walk.MENU_SYNC, wait=r"net: sync book .*: ", timeout=90)
        e.settle(3)
        self.shot("server-finished")
        asked = not self.log_since(m, r"toast: In sync")
        notes.append(f"finished elsewhere: {'asked' if asked else 'not asked'}")
        if asked:
            self.tap(STAY, quiet=3)
            time.sleep(4)
            e.settle(3)
        p = self.server_progress(item)
        notes.append(f"after Stay server finished={p.get('isFinished')}")
        # progress removed on the server (another app's "discard")
        walk.api("DELETE", f"/api/me/progress/{p['id']}", self.token) if p.get("id") else None
        self.poke((60, 500), 1.0)
        m = e.mark()
        self.tap(walk.MENU)
        self.tap(walk.MENU_SYNC, wait=r"net: sync book .*: ", timeout=90)
        e.settle(3)
        p2 = self.server_progress(item)
        notes.append(f"after a server delete: {'re-pushed' if p2.get('ebookLocation') else 'gone'}")
        self.check(asked, "the device didn't ask about the finished mark")
        self.check(p.get("isFinished") is False, "Stay didn't clear the server's finished mark")
        return "; ".join(notes)

    def sc_heap(self):
        """Free heap across many page turns, syncs and a chapter jump: no steady loss."""
        self.reader()
        e = self.e
        self.act("redraw clean", quiet=2)
        i0, p0, line0, stk0 = self.heap()
        for k in range(3):
            for t in range(12):
                self.poke(walk.NEXT if t < 6 else (60, 500), 0.8)
            self.tap(walk.MENU)
            self.tap(walk.MENU_SYNC, wait=r"net: sync book .*: ", timeout=90)
            e.settle(2)
        self.act("redraw clean", quiet=2)
        i1, p1, line1, stk1 = self.heap()
        # one more round: the second difference shows a leak, the first one warm-up
        for t in range(12):
            self.poke(walk.NEXT if t < 6 else (60, 500), 0.8)
        self.tap(walk.MENU)
        self.tap(walk.MENU_SYNC, wait=r"net: sync book .*: ", timeout=90)
        e.settle(2)
        self.act("redraw clean", quiet=2)
        i2, p2, line2, stk2 = self.heap()
        self.check(i1 - i2 < 2048 and p1 - p2 < 16384,
                   f"heap keeps dropping: internal {i0}->{i1}->{i2}, psram {p0}->{p1}->{p2}")
        return f"internal {i0}->{i1}->{i2}, psram {p0}->{p1}->{p2}; {stk2}"

    def sc_sleep_cycles(self):
        """Three sleep/wake cycles in the reader: the same page each time."""
        self.reader()
        e = self.e
        seen = []
        for k in range(3):
            m = e.mark()
            e.cmd("button boot long")
            e.wait_for(r"QEMU-DEEP-SLEEP", 90, since=m)
            if k == 0:
                fr = next(f for f in reversed(e.frames) if f["tag"] == "sleep")
                self.shot("asleep-no-cover", fr)
            m = e.mark()
            self.act("reboot", wait=r"reader: opened .* at", timeout=120, quiet=4)
            seen.append(self.log_since(m, r"reader: opened ")[-1].split(" at ")[1])
        self.shot("woken")
        self.check(len(set(seen)) == 1, f"the page moved across wakes: {seen}")
        return f"opened at {seen}"

    def sc_sleep_during_download(self):
        """Sleep while a download runs: no half book on the card after the wake."""
        e = self.e
        item = self.ids["Quiet Orchard"]
        self.close_reader()
        self.home()
        self.open_detail("Quiet Orchard")
        rule = self.proxy.add("GET", rf"/api/items/{item}/ebook", "delay", arg=6, count=1)
        self.tap(walk.BOTTOM, quiet=1)
        time.sleep(1)
        m = e.mark()
        e.cmd("button boot long")
        e.wait_for(r"QEMU-DEEP-SLEEP", 120, since=m)
        rule.count = 0
        m = e.mark()
        self.act("reboot", wait=r"(library: home: synced|reader: opened)", timeout=180, quiet=5)
        if self.log_since(m, r"reader: opened"):
            self.close_reader()
        e.cmd(f"ls /sdcard/abs-reader/books/{item}")
        time.sleep(2)
        listing = " ".join(e.lines[m:])
        partial = ".part" in listing
        self.check(not partial, "a .part file was left on the card")
        return "book.epub on card" if "book.epub" in listing else "nothing kept (download cut by sleep)"

    def sc_delete_last_then_sleep(self):
        """Delete the last read book, then sleep: the text screen, not a stale cover."""
        e = self.e
        self.home()
        self.open_detail(EDGE)
        self.tap(DELETE, quiet=2)
        self.tap((155, 560), quiet=3)                     # Delete
        self.shot("deleted")
        m = e.mark()
        e.cmd("button boot long")
        e.wait_for(r"QEMU-DEEP-SLEEP", 90, since=m)
        fr = next(f for f in reversed(e.frames) if f["tag"] == "sleep")
        self.shot("asleep", fr)
        txt = self.log_since(m, r"Asleep screen: ")
        self.act("reboot", wait=r"library: home: synced|app: config", timeout=120, quiet=5)
        return txt[-1].split("Asleep screen: ")[1] if txt else "no cover read (no last book)"

    def sc_key_revoked(self):
        """The API key is revoked (every /api/ call answers 401): the reader says so, tries no
        refresh, and checks the key again. The key stays in flash, so once the server accepts
        it again a restart signs in with no one typing anything."""
        e = self.e
        # The scenario before may leave a book open under the home screen, and Refresh syncs
        # only with the reader closed (as BOOT closes it on the T5): open it and close it.
        self.reader()
        self.close_reader()
        self.home()
        self.proxy.add(".*", r"/api/", "unauth")
        m0 = self.proxy.mark()
        m = e.mark()
        self.tap(REFRESH, wait=r"toast: The server turned this reader's key down", timeout=90)
        e.settle(3)
        self.shot("key-rejected")
        reqs = [f"{x[1]} {x[2].split('?')[0]} {x[3]}" for x in self.proxy.requests(m0)]
        self.check(not any("/auth/refresh" in r for r in reqs), f"a refresh was tried: {reqs}")
        msg = self.log_since(m, r"toast: The server turned this reader's key down")[-1].split("toast: ")[1]
        self.proxy.clear()
        self.act("reboot", wait=r"net: signed in to ABS", timeout=180, quiet=5)
        return msg

    def sc_battery(self):
        """Low battery: "Charge" in the header and one toast; empty: the reader sleeps."""
        e = self.e
        self.home()
        m = e.mark()
        e.cmd("batt 12")
        e.wait_for(r"toast: Battery low \(12%\)", 90, since=m)
        e.settle(2)
        self.shot("low")
        time.sleep(65)  # the next check: no second toast
        self.check(len(self.log_since(m, r"toast: Battery low")) == 1, "the low-battery toast came twice")
        e.cmd("batt 4")
        e.wait_for(r"QEMU-DEEP-SLEEP", 200, since=m)
        fr = next(f for f in reversed(e.frames) if f["tag"] == "sleep")
        self.shot("empty", fr)
        e.cmd("batt 80")
        time.sleep(1)
        self.act("reboot", wait=r"library: home: synced|reader: opened", timeout=180, quiet=5)
        return "low toast once, slept at 4%"

    def sc_sleep_with_download_queued(self):
        """BOOT held in the library with a download running: it stops before Wi-Fi goes."""
        e = self.e
        item = self.ids[LONG]
        self.home()
        self.open_detail(LONG)
        rule = self.proxy.add("GET", rf"/api/items/{item}/ebook", "delay", arg=8, count=1)
        self.tap(walk.BOTTOM, quiet=1)
        self.e.cmd("button boot")  # back to the results, the download still running
        time.sleep(2)
        m = e.mark()
        e.cmd("button boot long")
        e.wait_for(r"QEMU-DEEP-SLEEP", 120, since=m)
        rule.count = 0
        lines = " ".join(e.lines[m:])
        self.check("cancel" in lines.lower(), "no cancel before sleep")
        wifi_off = [i for i, x in enumerate(e.lines[m:]) if re.search(r"wifi.*: off|eth.*off", x)]
        m2 = e.mark()
        self.act("reboot", wait=r"(library: home: synced|reader: opened)", timeout=180, quiet=5)
        e.cmd(f"ls /sdcard/abs-reader/books/{item}")
        time.sleep(2)
        listing = " ".join(e.lines[m2:])
        self.check(".part" not in listing, "a .part file was left on the card")
        return f"cancelled before sleep; {'Wi-Fi off logged' if wifi_off else 'no Wi-Fi line'}"

    def sc_damaged_chapter(self):
        """A chapter file lost from the cache: said once, and the next open repairs it."""
        e = self.e
        title = "Lantern Test Book"
        item = self.ids[title]
        self.home()
        if self.open_detail(title) != "on the card":
            self.tap(walk.BOTTOM, wait=rf"net: download {item}: ok", timeout=180)
            e.settle(3)
        m = e.mark()
        self.tap(walk.OPEN, wait=rf"reader: opened {item} at", timeout=180)
        e.settle(3)
        spine = int(re.search(r"opened \S+ at (\d+):", self.log_since(m, r"reader: opened ")[-1]).group(1))
        self.close_reader()
        cache = f"/sdcard/abs-reader/books/{item}/cache"
        m = e.mark()
        e.cmd(f"ls {cache}")
        time.sleep(2)
        names = sorted({f.group(1) for x in e.lines[m:]
                        for f in [re.search(rf"(ch{spine:04d}\.blk|\S+-{spine:04d}\.pg)\b", x)] if f})
        self.check(names, f"no cache file for chapter {spine} to remove")
        for n in names:
            self.act(f"rm {cache}/{n}", frame=False, quiet=1)
        m = e.mark()
        self.reader()
        e.settle(3)
        self.shot("damaged")
        told = self.log_since(m, r"toast: Part of this book|didn't load: cache marked")
        self.check(told, "nothing said about the missing chapter")
        self.close_reader()
        m = e.mark()
        self.act("screen reader", wait=r"reader: opened", timeout=240, quiet=4)
        self.check(self.log_since(m, r"convert .*: ok"), "the book wasn't converted again")
        self.shot("repaired")
        return f"removed {len(names)} file(s) of chapter {spine}; told, then converted again"

    def sc_config_tmp(self):
        """Only config.json.tmp on the card (a rewrite cut off): it is put back and used."""
        e = self.e
        cfg = "/sdcard/abs-reader/config.json"
        self.act(f"mv {cfg} {cfg}.tmp", frame=False, quiet=1)
        m = e.mark()
        self.act("reboot", wait=r"library: home: synced|reader: opened", timeout=180, quiet=5)
        self.check(self.log_since(m, r"using config.json.tmp"), "config.json.tmp not used")
        e.cmd("ls /sdcard/abs-reader")
        time.sleep(2)
        listing = " ".join(e.lines[m:])
        self.check("config.json.tmp" not in listing.split("using config.json.tmp")[-1],
                   "config.json.tmp still there")
        return "config.json restored from config.json.tmp"

    def sc_config_missing(self):
        """No config.json: the setup screen still offers the books already on the card."""
        e = self.e
        cfg = "/sdcard/abs-reader/config.json"
        self.act(f"mv {cfg} {cfg}.bak", frame=False, quiet=1)
        m = e.mark()
        # the key carries its own copy of the server, so erase it too: neither is left, and
        # the reader restarts (apikey clear) into the welcome screen
        self.act("apikey clear", wait=r"key erased", timeout=60, frame=False, quiet=8)
        e.settle(3)
        self.shot("setup")
        self.tap((270, 914), wait=r"book\(s\) on the card", timeout=60)
        self.shot("downloaded")
        n = self.log_since(m, r"book\(s\) on the card")[-1]
        self.act(f"mv {cfg}.bak {cfg}", frame=False, quiet=1)
        self.act(f"apikey {self.server_url} {self.api_key}", wait=r"library: home: synced|reader: opened",
                 timeout=180, quiet=5)
        return n.split("library: ")[-1]

    def sc_boot_fault(self):
        """The board chips don't answer at start-up: an error screen and sleep, no reboot
        loop; BOOT (reboot) starts normally."""
        e = self.e
        self.act("bootfault board", frame=False, quiet=1)
        m = e.mark()
        e.cmd("reboot")
        e.wait_for(r"QEMU-DEEP-SLEEP", 120, since=m)
        e.settle(2)
        fr = next(f for f in reversed(e.frames) if f["tag"] == "sleep")
        self.shot("board", fr)
        self.check(self.log_since(m, r"can't start: Board chips"), "no start-up error")
        self.act("reboot", wait=r"library: home: synced|reader: opened", timeout=180, quiet=5)
        # a crash on every start-up: stopped after three, asleep instead of looping
        self.act("bootfault crash", frame=False, quiet=1)
        m = e.mark()
        e.cmd("reboot")
        e.wait_for(r"QEMU-DEEP-SLEEP", 240, since=m)
        crashes = len(self.log_since(m, r"emulator fault: crash"))
        self.check(crashes == 3, f"{crashes} crashes before it stopped")
        self.check(self.log_since(m, r"can't start: It stopped 3 times"), "no crash-loop stop")
        self.act("bootfault off", frame=False, quiet=1)
        self.act("reboot", wait=r"library: home: synced|reader: opened", timeout=180, quiet=5)
        return "error screen for the board; crash loop stopped after 3"

    def update_server(self):
        """A plain http server for update_url: serves whatever is in self.updates."""
        if self.update_srv:
            return
        self.updates = os.path.join(self.work, "updates")
        shutil.rmtree(self.updates, ignore_errors=True)
        os.makedirs(self.updates)

        srv = self

        class Quiet(SimpleHTTPRequestHandler):
            # HTTP/1.1, as GitHub answers: on HTTP/1.0 the server closes the connection after
            # the 302 and the firmware's HTTP client sends the redirected request on it anyway
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def do_GET(self):
                # /latest/download/X answers 302 to /X, as GitHub's latest-release links do
                if self.path.startswith("/latest/download/"):
                    self.send_response(302)
                    self.send_header("Location", f"http://{self.headers['Host']}/" + self.path.rsplit("/", 1)[1])
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                # "Range: bytes=N-", as GitHub's release files take it (a dictionary download
                # going on where it stopped): 206 with the rest, 416 past the end
                rng = re.fullmatch(r"bytes=(\d+)-", self.headers.get("Range", ""))
                path = self.translate_path(self.path)
                if rng and os.path.isfile(path):
                    start, size = int(rng.group(1)), os.path.getsize(path)
                    srv.update_ranges.append((self.path, start))
                    if start >= size:
                        self.send_response(416)
                        self.send_header("Content-Range", f"bytes */{size}")
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    self.send_response(206)
                    self.send_header("Content-Range", f"bytes {start}-{size - 1}/{size}")
                    self.send_header("Content-Length", str(size - start))
                    self.end_headers()
                    with open(path, "rb") as f:
                        f.seek(start)
                        self.copyfile(f, self.wfile)
                    return
                super().do_GET()

            def copyfile(self, src, dst):
                # self.update_slow: seconds before each self.update_piece bytes (time to press
                # Stop, or to see a small file's download on the screen)
                while True:
                    if srv.update_slow:
                        time.sleep(srv.update_slow)
                    buf = src.read(srv.update_piece)
                    if not buf:
                        break
                    dst.write(buf)

        handler = functools.partial(Quiet, directory=self.updates)
        self.update_srv = ThreadingHTTPServer(("0.0.0.0", UPDATE_PORT), handler)
        threading.Thread(target=self.update_srv.serve_forever, daemon=True).start()

    def serve_image(self, version=None, damage=False):
        """update_url's file: this build as it is (version None), or a copy that says it is
        `version` (tools/qemu/ota_image.py), damaged if asked."""
        dst = os.path.join(self.updates, "abs-reader.bin")
        src = os.path.join(walk.ROOT, "build-qemu", "abs_reader_t5.bin")
        if version is None:
            shutil.copyfile(src, dst)
            return
        args = [sys.executable, "-I", os.path.join(HERE, "ota_image.py"), src, dst, version]
        walk.sh(*args, *(["--damage"] if damage else []))

    def write_sha_and_notes(self):
        """What release.yml publishes next to the image: its SHA-256 and what's new."""
        img = os.path.join(self.updates, "abs-reader.bin")
        with open(img, "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()
        with open(img + ".sha256", "w") as f:
            f.write(f"{digest}  abs_reader_t5.bin\n")
        with open(img + ".notes", "w") as f:
            f.write("- **Search** the library from the All books tab.\n"
                    "- A *Recent* order for the books on the reader. It works offline.\n"
                    "- See [the README](https://example.com/readme) for more.\n")

    def press_update(self, wait):
        """Status > Update; waits for the check's result (a regex on the log)."""
        e = self.e
        self.act("screen status", quiet=2, frame=False)
        m = e.mark()
        e.cmd(f"tap {UPDATE[0]} {UPDATE[1]}")
        e.wait_for(wait, 120, since=m)
        e.settle(2, 60)
        return m

    def install(self, m):
        """The "Install update?" dialog is up (since mark m): press Install."""
        y = int(self.e.wait_for(r'dialog "Install update\?": buttons at y (\d+)', 30, since=m).group(1))
        self.poke((DIALOG_FIRST_X, y), wait_s=1)

    def sc_update(self):
        """Updates over Wi-Fi: a missing file, the same build, a damaged image (refused, no
        restart), one stopped halfway (the running firmware stays) and a good one (installed,
        restarts into it). The rollback of a bad first start needs the T5 (sdkconfig.qemu)."""
        e = self.e
        self.update_server()
        running = re.findall(r"App version:\s+(\S+)", " ".join(e.lines))[-1]

        # no file at update_url
        m = self.press_update(r"toast: Update check failed")
        msg = self.log_since(m, r"toast: Update check failed")[-1].split("toast: ")[1]
        self.check("HTTP 404" in msg, f"404 not reported: {msg}")

        # the very build that runs
        self.serve_image()
        self.press_update(r"toast: Up to date")
        self.shot("up-to-date")

        # damaged: the header reads, the check at the end fails, nothing restarts
        self.serve_image("0.9.1-damaged", damage=True)
        m = self.press_update(r"the update has 0\.9\.1-damaged")
        self.shot("ask")
        self.install(m)
        e.wait_for(r"toast: Update failed", 400, since=m)
        msg = self.log_since(m, r"toast: Update failed")[-1].split("toast: ")[1]
        self.check("damaged" in msg, f"damaged image not reported: {msg}")
        self.check(not self.log_since(m, r"restarting into"), "restarted after a damaged image")
        self.shot("damaged")

        # a checksum that isn't the image's: refused before the image may start
        self.serve_image("0.9.2-test")
        with open(os.path.join(self.updates, "abs-reader.bin.sha256"), "w") as f:
            f.write("0" * 64 + "  abs_reader_t5.bin\n")
        m = self.press_update(r"the update has 0\.9\.2-test")
        self.install(m)
        e.wait_for(r"toast: Update failed", 400, since=m)
        msg = self.log_since(m, r"toast: Update failed")[-1].split("toast: ")[1]
        self.check("doesn't match" in msg, f"checksum mismatch not reported: {msg}")
        self.check(not self.log_since(m, r"restarting into"), "restarted after a checksum mismatch")
        self.shot("checksum")
        self.write_sha_and_notes()

        # stopped halfway: Stop update, the running firmware stays
        m = self.press_update(r"the update has 0\.9\.2-test")
        self.update_slow = 1.0                            # about two minutes for the image
        self.install(m)
        e.wait_for(r"ota: installing 0\.9\.2-test", 60, since=m)
        time.sleep(5)
        self.poke(UPDATE, wait_s=1)                       # now "Stop update"
        e.wait_for(r"update 0\.9\.2-test: stop asked", 120, since=m)
        e.wait_for(r"toast: Update stopped", 120, since=m)
        self.update_slow = 0
        self.check(not self.log_since(m, r"restarting into"), "restarted after a stop")
        e.settle(3, 60)
        self.shot("stopped")

        # good: installed, restarts into it
        m = self.press_update(r"the update has 0\.9\.2-test")
        self.check(self.log_since(m, r"release notes: found"), "the release notes weren't read")
        self.shot("ask-with-notes")
        self.install(m)
        e.wait_for(r"checksum matches the release", 400, since=m)
        e.wait_for(r"restarting into 0\.9\.2-test", 400, since=m)
        e.wait_for(r"App version:\s+0\.9\.2-test", 180, since=m)
        e.wait_for(r"Loaded app from partition at offset 0x520000", 10, since=m)
        e.wait_for(r"library: home: synced|reader: opened", 180, since=m)
        e.settle(3, 60)
        self.act("screen status", quiet=2)
        self.shot("updated")
        return f"{running} -> 0.9.2-test (slot ota_1); 404 and same build told; damaged refused; stop kept {running}"

    # ---- running ----

    def run(self, only=None):
        names = [
            "down_at_boot",
            "reading",
            "search",
            "card_sort",
            "server_errors",
            "detail_edge",
            "chunked",
            "drm_book",
            "leave_during_download",
            "reader_edges",
            "text_extremes",
            "dictionary",
            "offline_then_sync",
            "server_conflicts",
            "heap",
            "card_grid",
            "sleep_cycles",
            "sleep_during_download",
            "delete_last_then_sleep",
            "damaged_chapter",
            "battery",
            "sleep_with_download_queued",
            "config_tmp",
            "config_missing",
            "boot_fault",
            "key_revoked",
            "update",
        ]
        for n in names:
            if only and n not in only and n != "down_at_boot":
                continue
            self.cur = n
            fn = getattr(self, "sc_" + n)
            print(f"[{n}] {fn.__doc__.splitlines()[0]}", flush=True)
            try:
                note = fn() or ""
                self.results.append((n, True, note))
            except Exception as ex:  # noqa: BLE001 - reported; the next scenario goes on
                self.results.append((n, False, f"{type(ex).__name__}: {ex}"))
                self.failed.append(n)
                print(f"  FAIL {type(ex).__name__}: {ex}", flush=True)
                try:
                    self.e.settle(2, 20)
                    self.shot("FAIL")
                    if n not in ("down_at_boot",):
                        self.home()
                except Exception:  # noqa: BLE001
                    pass
            if self.e.closed:
                break

    def teardown(self, keep):
        if self.proxy:
            self.proxy.stop()
        if self.update_srv:
            self.update_srv.shutdown()
        super().teardown(keep)


def main():
    a = sys.argv[1:]
    opt = lambda k, d: a[a.index(k) + 1] if k in a else d  # noqa: E731
    out = os.path.abspath(opt("--out", os.path.join(walk.ROOT, "build-qemu", "scenarios")))
    work = os.path.abspath(opt("--work", "/tmp/abs-reader-scenarios"))
    only = set(opt("--only", "").split(",")) - {""}
    os.makedirs(out, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    s = Scenarios(out, work, int(opt("--port", "5556")))
    try:
        s.server_up()
        s.proxy.down = True           # the first scenario: the server is down at boot
        s.boot(build="--no-build" not in a)
        s.run(only)
    except Exception as ex:  # noqa: BLE001
        print(f"scenarios stopped: {type(ex).__name__}: {ex}", file=sys.stderr)
        s.failed.append("setup")
    finally:
        s.teardown("--keep" in a)
    print("\nresults:")
    for name, passed, note in s.results:
        print(f"  {'PASS' if passed else 'FAIL'}  {name}{'  - ' + note if note else ''}")
    print(f"{sum(1 for r in s.results if r[1])}/{len(s.results)} passed; screens in {out}, "
          f"console log in {work}/console.log")
    return 1 if s.failed else 0


if __name__ == "__main__":
    sys.exit(main())
