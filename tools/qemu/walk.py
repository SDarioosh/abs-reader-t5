#!/usr/bin/env python3
"""The whole app in the emulator, end to end (docs/TESTING.md "Emulator run").

Starts a throwaway Audiobookshelf container with three generated books (tools/abs_live_*),
builds and flashes the QEMU variant (tools/qemu/run.sh), boots it and walks one session:
start-up, sign-in, the home screen (a book started elsewhere under Reading, with its cover),
Search to find a book, a download, reading and turning pages, text settings, Sync now (push, checked on the server), progress moved on the server with
PATCH /api/me/progress and pulled by the device, sleep with the book's cover, and the wake.
Every screen is saved as a PNG from the firmware's own framebuffer dump, numbered in order.

usage: tools/qemu/walk.py [--out DIR] [--work DIR] [--port N] [--no-build] [--keep]
  --out DIR    where the PNGs go (default: build-qemu/walk)
  --work DIR   scratch: the SD folder and the console log (default: /tmp/abs-reader-walk)
  --no-build   reuse build-qemu/ as it is
  --keep       leave QEMU and the ABS container running (tear down with run.sh / down)
Needs docker, python3 with Pillow. Exits non-zero when a step fails.
"""
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
from emu import Emu  # noqa: E402

ABS_PORT = int(os.environ.get("ABS_PORT", "13378"))
ABS = f"http://localhost:{ABS_PORT}"
ABS_DATA = os.environ.get("ABS_DATA", "/tmp/abs-live-data")
# Made up for the local test container only (tools/abs_live_server.sh's default).
ABS_USER = os.environ.get("ABS_USER", "root")
ABS_PASSWORD = os.environ.get("ABS_PASSWORD", "t5-live-test-pw")

# (author, title, abs_live_epub.py options). The first has a PNG cover: the JPEGs that
# Audiobookshelf makes from it are not 4:2:0, which the ROM decoder rejects, so it takes the
# firmware's built-in fallback decoder; the other two have JPEG covers (the ROM decoder).
BOOKS = [
    ("Test Author", "Lantern Test Book", []),
    ("Second Test Author", "Harbour Ledger", ["--jpeg", "--style=1"]),
    ("Third Test Author", "Quiet Orchard", ["--jpeg", "--style=2"]),
]

# Portrait UI coordinates (540 x 960) of the screens the walk touches.
SEARCH = (464, 32)           # home: the header's Search button
KB_DONE = (467, 904)         # keyboard: Done
ROW1 = (270, 151)            # search results: the first row (rows 88 px from y 107)
BOTTOM = (270, 913)          # detail: Download; settings and Go to: Done
OPEN = (139, 913)            # detail of a downloaded book
NEXT, MENU = (450, 500), (270, 480)
MENU_TEXT, MENU_SYNC = (270, 320), (270, 486)   # rows 84 px from y 108; Light sits between
JUMP = (155, 552)            # "Jump" in the "further on elsewhere" dialog
PANEL = (270, 254)           # library: the Continue reading panel (two rows from y 166)
# Text and font: rows 60 px from y 108; toggles at x 480, "-" at 420, "+" at 492
TEXT_TAPS = [(480, 138), (492, 198), (420, 258), (492, 318), (480, 378), (470, 438), (480, 498), (440, 558)]


def key_xy(c):
    """A lower-case letter or space on the keyboard (main/ui/ui_keyboard.c's layout)."""
    if c == " ":
        return (270, 904)
    kw, gap, y0 = 47, 6, 484
    for row, keys in ((1, "qwertyuiop"), (2, "asdfghjkl"), (3, "zxcvbnm")):
        if c in keys:
            x0 = 8 + (10 - len(keys)) * (kw + gap) // 2 if row < 3 else 8 + (3 * kw + gap) // 2 + gap
            return (x0 + keys.index(c) * (kw + gap) + kw // 2, y0 + row * (88 + gap) + 44)
    raise ValueError(c)


def search_row(i):
    """Search results: the middle of row i of a page."""
    return (ROW1[0], ROW1[1] + 88 * i)


def sh(*args, **kw):
    print("+", " ".join(args), flush=True)
    return subprocess.run(args, check=True, **kw)


def api(method, path, token=None, body=None):
    req = urllib.request.Request(ABS + path, method=method,
                                 data=None if body is None else json.dumps(body).encode())
    req.add_header("Content-Type", "application/json")
    req.add_header("x-return-tokens", "true")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=20) as r:
        data = r.read()
    return json.loads(data) if data.strip().startswith(b"{") else data


def make_api_key(token):
    """An API key with no expiry for the admin user (ABS 2.26+: POST /api/api-keys). The reader
    signs in with it: no password on the card, no refresh. The response nests the key under
    "apiKey"; the first string found there is taken."""
    me = api("GET", "/api/me", token)
    res = api("POST", "/api/api-keys", token, {"name": "abs-reader-qemu", "userId": me["id"],
                                                "isActive": True})

    def find(o):
        if isinstance(o, dict):
            if isinstance(o.get("apiKey"), str):
                return o["apiKey"]
            for v in o.values():
                k = find(v)
                if k:
                    return k
        return None

    key = find(res)
    if not key:
        raise RuntimeError(f"no API key in the server's answer: {str(res)[:200]}")
    return key


class Walk:
    def __init__(self, out, work, port):
        self.out, self.work, self.port = out, work, port
        self.results = []    # (step, ok, note)
        self.e = None
        self.qemu = None

    # ---- set-up ----

    def server_up(self):
        for author, title, opts in BOOKS[1:]:
            d = os.path.join(ABS_DATA, "books", author, title)
            os.makedirs(d, exist_ok=True)
            sh(sys.executable, "-I", os.path.join(ROOT, "tools/abs_live_epub.py"),
               os.path.join(d, "book.epub"), title, author, *opts)
        sh("sh", os.path.join(ROOT, "tools/abs_live_server.sh"), "up")
        self.token = api("POST", "/login", body={"username": ABS_USER,
                                                 "password": ABS_PASSWORD})["user"]["accessToken"]
        self.api_key = make_api_key(self.token)
        lib = next(l for l in api("GET", "/api/libraries", self.token)["libraries"]
                   if l["name"] == "Books")
        for _ in range(30):  # the scan runs in the background
            items = api("GET", f"/api/libraries/{lib['id']}/items", self.token)["results"]
            if len(items) >= len(BOOKS):
                break
            time.sleep(1)
        self.ids = {i["media"]["metadata"]["title"]: i["id"] for i in items}
        print("books:", self.ids, flush=True)
        # Started on another device: the home screen's Reading tab lists it before anything
        # is downloaded.
        api("PATCH", f"/api/me/progress/{self.ids['Harbour Ledger']}", self.token,
            {"ebookLocation": "epubcfi(/6/4[c1]!/4/2)", "ebookProgress": 0.31})

    def sd_folder(self):
        sd = os.path.join(self.work, "sd")
        shutil.rmtree(sd, ignore_errors=True)
        os.makedirs(os.path.join(sd, "abs-reader"))
        # QEMU's user network reaches the host (the ABS container's published port) as
        # 10.0.2.2; "qemu-eth" stands for the emulator's Ethernet in place of Wi-Fi.
        # No account here: the reader signs in with an API key that boot() sets over the console.
        self.server_url = f"http://10.0.2.2:{ABS_PORT}"
        cfg = {"wifi": [{"ssid": "qemu-eth", "password": "unused"}],
               "server": self.server_url, "library": "Books"}
        with open(os.path.join(sd, "abs-reader", "config.json"), "w") as f:
            json.dump(cfg, f, indent=1)
        return sd

    def boot(self, build):
        run = os.path.join(HERE, "run.sh")
        if build:
            sh("sh", run, "build")
        sh("sh", run, "flash", self.sd_folder())
        subprocess.run(["sh", "-c", "docker rm -f abs-reader-qemu || sudo -n docker rm -f "
                        "abs-reader-qemu"], capture_output=True)
        self.qemu = subprocess.Popen(["sh", run, "qemu", str(self.port)],
                                     stdout=open(os.path.join(self.work, "qemu.out"), "w"),
                                     stderr=subprocess.STDOUT)
        log = os.path.join(self.work, "console.log")
        if os.path.exists(log):
            os.remove(log)
        self.e = Emu(self.port, log, connect_s=120)
        self.provision_key()

    def provision_key(self):
        """First start has no key (setup screen); the key goes in over the console, as it
        would at the person's desk, and the reader restarts into a signed-in start."""
        e = self.e
        e.wait_frame(0, 120)
        e.settle(3)
        m, self.boot_n = e.mark(), e.frame_count()
        e.cmd(f"apikey {self.server_url} {self.api_key}")
        e.wait_for(r"key saved for", 60, since=m)

    # ---- steps ----

    def shot(self, name, frame=None):
        path = os.path.join(self.out, name + ".png")
        self.e.save(path, frame)
        print(f"  saved {path}", flush=True)

    def act(self, cmd, wait=None, timeout=90, quiet=2.5, frame=True):
        """Sends a console command, waits for the log line `wait` (a regex) and a new
        screen, then for the console to go quiet. Returns the first new frame."""
        m, n = self.e.mark(), self.e.frame_count()
        self.e.cmd(cmd)
        if wait:
            self.e.wait_for(wait, timeout, since=m)
        fr = self.e.wait_frame(n, timeout) if frame else None
        self.e.settle(quiet, timeout)
        return fr

    def tap(self, xy, **kw):
        return self.act(f"tap {xy[0]} {xy[1]}", **kw)

    def type_text(self, text):
        """The keyboard is up: clear the field (it opens with the last search), type, Done."""
        e = self.e
        # The app's event queue holds 24 events and each key redraws its field: taps faster
        # than the emulator draws them overflow it ("event queue full"), so pace them.
        for _ in range(16):                     # longer than any search the scripts type
            e.cmd("tap 495 810")                # Del
            time.sleep(0.4)
        for c in text:
            xy = key_xy(c)
            e.cmd(f"tap {xy[0]} {xy[1]}")
            time.sleep(0.6)
        time.sleep(1)                           # let the last keys drain before Done
        e.cmd(f"tap {KB_DONE[0]} {KB_DONE[1]}")

    def step(self, name, fn):
        print(f"[{name}]", flush=True)
        try:
            note = fn() or ""
            self.results.append((name, True, note))
        except Exception as ex:  # noqa: BLE001 - reported, then the walk stops
            self.results.append((name, False, f"{type(ex).__name__}: {ex}"))
            raise

    def progress(self, item):
        return api("GET", f"/api/me/progress/{item}", self.token)

    def run(self):
        lantern = self.ids["Lantern Test Book"]
        e = self.e

        def s01():
            self.shot("01-boot", e.wait_frame(self.boot_n, 120))  # the restart after "apikey"

        def s02():
            e.wait_for(r"net: signed in to ABS", 120)
            e.wait_for(r"library: home: synced", 120)
            e.wait_for(r"net: covers : ok", 120)
            e.settle(3)
            self.shot("02-home")
            got = [l for l in e.lines if "library: started elsewhere: " in l]
            n = got[-1].rstrip().rsplit(" ", 1)[1] if got else "?"
            if n != "1":
                raise AssertionError(f"Reading lists {n} started elsewhere, not Harbour Ledger")
            dec = [l for l in e.lines if "JPEG:" in l]
            return "; ".join([f"{n} started elsewhere"] + [l.split(": ", 1)[1] for l in dec])

        def s03():
            m = e.mark()
            self.tap(SEARCH, quiet=2)
            self.type_text("lantern")
            line = e.wait_for(r"library: search: (\d+) ebook", 90, since=m)
            e.settle(3, 60)
            self.shot("02b-search-results")
            if line.group(1) != "1":
                raise AssertionError(f"search for lantern: {line.string}")
            self.tap(ROW1, wait=rf"net: cover {lantern}: ok")
            self.shot("03-book-detail")

        def s04():
            m, n = e.mark(), e.frame_count()
            e.cmd(f"tap {BOTTOM[0]} {BOTTOM[1]}")
            fr = e.wait_frame(n + 1, 60, tag="partial")  # past the button's own flash
            self.shot("04-downloading", fr)
            e.wait_for(rf"net: download {lantern}: ok", 180, since=m)
            e.settle(3)
            self.shot("05-downloaded")

        def s06():
            self.tap(OPEN, wait=rf"net: pull {lantern}: ok")
            self.shot("06-reader-first-page")

        def s07():
            for _ in range(3):
                self.tap(NEXT)
            self.shot("07-pages-turned")

        def s08():
            self.tap(MENU)
            self.shot("08-reader-menu")

        def s09():
            self.tap(MENU_TEXT)
            for xy in TEXT_TAPS:   # font, size, spacing, margins, alignment, paragraphs, hyphens, footer
                self.tap(xy)
            self.shot("09-text-settings")
            self.tap(BOTTOM, quiet=4)
            self.shot("10-reformatted-page")

        def s11():
            before = self.progress(lantern) if self._has_progress(lantern) else {}
            self.tap(MENU)
            m = e.mark()
            self.tap(MENU_SYNC, wait=rf"net: sync book {lantern}: ok")
            e.wait_for(r"ui: toast: In sync", 30, since=m)
            self.shot("11-synced")
            p = self.progress(lantern)
            if not p.get("ebookLocation") or p.get("ebookProgress", 0) <= 0:
                raise AssertionError(f"server progress after the push: {p}")
            if before and before.get("lastUpdate") == p.get("lastUpdate"):
                raise AssertionError("the push didn't reach the server")
            return f"server has {p['ebookLocation']} at {p['ebookProgress']:.3f}"

        def s12():
            api("PATCH", f"/api/me/progress/{lantern}", self.token,
                {"ebookLocation": "epubcfi(/6/6[c3]!/4/20)", "ebookProgress": 0.74})
            self.tap(MENU)
            m = e.mark()
            self.tap(MENU_SYNC, wait=rf"net: sync book {lantern}: ok")
            if any("toast: In sync" in l for l in e.lines[m:]):
                raise AssertionError("the device didn't see the server's newer position")
            self.shot("12-jump-offer")
            self.tap(JUMP, quiet=3)
            self.shot("13-jumped-to-server-position")
            return "server moved to chapter 3, 74%"

        def s14():
            self.tap(NEXT)   # read on a page, so there is progress to push before sleeping
            m = e.mark()
            e.cmd("button boot long")
            e.wait_for(r"QEMU-DEEP-SLEEP", 90, since=m)
            fr = next(f for f in reversed(e.frames) if f["tag"] == "sleep")
            self.shot("14-asleep-cover", fr)
            # The page was just synced: there may be nothing left to push before sleeping.
            push = [l for l in e.lines[m:] if "before sleep: push" in l]
            return push[0].split("ui: ", 1)[1] if push else "nothing to push before sleep"

        def s15():
            self.act("reboot", wait=r"reader: opened .* at", timeout=120, quiet=4)
            e.wait_for(r"woke from deep sleep", 1, since=0)
            self.shot("15-woken-same-page")

        def s16():
            m = e.mark()
            self.act("button boot", quiet=4)   # back home: Continue reading on top
            e.wait_for(rf"library: continue reading: {lantern}", 30, since=m)
            self.shot("16-home-continue")
            self.tap(PANEL, wait=rf"reader: opened {lantern} at", timeout=120, quiet=4)
            self.shot("17-continued-same-page")

        for name, fn in [("start-up", s01), ("sign-in, home with a cover", s02),
                         ("search, book detail", s03), ("download to the card", s04),
                         ("open", s06), ("turn pages", s07), ("reader menu", s08),
                         ("text settings", s09), ("Sync now: push", s11),
                         ("server PATCH, pull, jump", s12), ("sleep cover", s14),
                         ("wake", s15), ("Continue reading panel", s16)]:
            self.step(name, fn)

    def _has_progress(self, item):
        try:
            self.progress(item)
            return True
        except Exception:  # noqa: BLE001 - 404 before the first push
            return False

    # ---- tear-down ----

    def teardown(self, keep):
        if self.e:
            self.e.close()
        if keep:
            return
        subprocess.run(["sh", "-c", "docker rm -f abs-reader-qemu || sudo -n docker rm -f "
                        "abs-reader-qemu"], capture_output=True)
        if self.qemu:
            self.qemu.wait(timeout=30)
        subprocess.run(["sh", os.path.join(ROOT, "tools/abs_live_server.sh"), "down"])


def main():
    a = sys.argv[1:]
    opt = lambda k, d: a[a.index(k) + 1] if k in a else d  # noqa: E731
    out = os.path.abspath(opt("--out", os.path.join(ROOT, "build-qemu", "walk")))
    work = os.path.abspath(opt("--work", "/tmp/abs-reader-walk"))
    os.makedirs(out, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    w = Walk(out, work, int(opt("--port", "5555")))
    ok = False
    try:
        w.server_up()
        w.boot(build="--no-build" not in a)
        w.run()
        ok = True
    except Exception as ex:  # noqa: BLE001
        print(f"walk stopped: {type(ex).__name__}: {ex}", file=sys.stderr)
    finally:
        w.teardown("--keep" in a)
    print("\nresults:")
    for name, passed, note in w.results:
        print(f"  {'PASS' if passed else 'FAIL'}  {name}{'  - ' + note if note else ''}")
    print(f"screens in {out}, console log in {work}/console.log")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
