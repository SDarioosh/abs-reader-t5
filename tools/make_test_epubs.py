#!/usr/bin/env python3
"""Writes the small EPUBs the host tests use (test/book) into a directory.

    python3 -I tools/make_test_epubs.py <out-dir>

The text is fictional and written for these tests. The zip files are put together by hand
(not with zipfile) so each entry can be stored or deflated, use a data descriptor, or carry a
wrong checksum - the awkward cases the converter has to handle.
"""
import math
import os
import struct
import sys
import zlib

# ---------------------------------------------------------------------------------------------
# zip writer


def zip_bytes(entries):
    """entries: list of dicts name, data (bytes), method (0/8), descriptor (bool), bad_crc,
    encrypted. Returns the zip file as bytes."""
    out = bytearray()
    central = bytearray()
    for e in entries:
        name = e["name"].encode("utf-8")
        data = e["data"]
        crc = zlib.crc32(data) & 0xFFFFFFFF
        if e.get("bad_crc"):
            crc ^= 0x5A5A5A5A
        method = e.get("method", 8)
        if method == 8:
            co = zlib.compressobj(9, zlib.DEFLATED, -15)
            comp = co.compress(data) + co.flush()
        else:
            comp = data
        flags = 0x800  # UTF-8 names
        if e.get("descriptor"):
            flags |= 0x8
        if e.get("encrypted"):
            flags |= 0x1
        offset = len(out)
        lcrc, lcs, lus = (0, 0, 0) if e.get("descriptor") else (crc, len(comp), len(data))
        out += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, method, 0, 0x21,
                           lcrc, lcs, lus, len(name), 0)
        out += name + comp
        if e.get("descriptor"):
            out += struct.pack("<IIII", 0x08074B50, crc, len(comp), len(data))
        central += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, flags, method, 0, 0x21,
                               crc, len(comp), len(data), len(name), 0, 0, 0, 0, 0, offset)
        central += name
    cd_off = len(out)
    out += central
    out += struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(entries), len(entries), len(central),
                       cd_off, 0)
    return bytes(out)


def entry(name, text, **kw):
    data = text.encode("utf-8") if isinstance(text, str) else text
    d = {"name": name, "data": data}
    d.update(kw)
    return d


CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles>
    <rootfile full-path="{opf}" media-type="application/oebps-package+xml"/>
  </rootfiles>
</container>
"""

# ---------------------------------------------------------------------------------------------
# pictures: tiny PNG and baseline JPEG writers (the standard library has neither), and
# generated test patterns (no photographs)

def png_chunk(kind, data):
    c = struct.pack(">I", len(data)) + kind + data
    return c + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)


ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def png_bytes(w, h, ctype, depth, pixel, palette=None, trns=None, interlace=False, filt=None):
    """pixel(x, y) -> tuple of samples at `depth` bits. Each row gets filter filt(y) (default:
    cycles through all five, so the decoder meets every one)."""
    chans = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]

    def row_bytes(xs, y):
        if depth >= 8:
            out = bytearray()
            for x in xs:
                for s in pixel(x, y):
                    out += s.to_bytes(depth // 8, "big")
            return bytes(out)
        bits, n = 0, 0
        out = bytearray()
        for x in xs:
            bits = (bits << depth) | pixel(x, y)[0]
            n += depth
            if n == 8:
                out.append(bits)
                bits, n = 0, 0
        if n:
            out.append(bits << (8 - n))
        return bytes(out)

    bpp = max(1, chans * depth // 8)

    def filtered(raw, prev, ft):
        out = bytearray([ft])
        for i, v in enumerate(raw):
            a = raw[i - bpp] if i >= bpp else 0
            b = prev[i] if prev else 0
            c = prev[i - bpp] if prev and i >= bpp else 0
            if ft == 0:
                p = 0
            elif ft == 1:
                p = a
            elif ft == 2:
                p = b
            elif ft == 3:
                p = (a + b) >> 1
            else:
                pp = a + b - c
                pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
                p = a if pa <= pb and pa <= pc else b if pb <= pc else c
            out.append((v - p) & 0xFF)
        return bytes(out)

    data = bytearray()
    passes = ADAM7 if interlace else ((0, 0, 1, 1),)
    n = 0
    for x0, y0, dx, dy in passes:
        xs = list(range(x0, w, dx))
        if not xs:
            continue
        prev = None
        for y in range(y0, h, dy):
            raw = row_bytes(xs, y)
            ft = filt(y) if filt else n % 5
            n += 1
            data += filtered(raw, prev, ft)
            prev = raw
    ihdr = struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0, 1 if interlace else 0)
    out = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr)
    if palette:
        out += png_chunk(b"PLTE", b"".join(bytes(c) for c in palette))
    if trns is not None:
        out += png_chunk(b"tRNS", trns)
    comp = zlib.compress(bytes(data), 9)
    # several IDAT chunks, as encoders write them
    for i in range(0, len(comp), 8192):
        out += png_chunk(b"IDAT", comp[i:i + 8192])
    return out + png_chunk(b"IEND", b"")


# JPEG: baseline, 8-bit, Huffman tables from the standard (Annex K), 1 or 3 components 1x1.
ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27,
          20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
          58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63]
QL = [16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56,
      14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113,
      92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99]
QC = [17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99,
      47, 66, 99, 99, 99, 99, 99, 99] + [99] * 32
DC_L = ([0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0], list(range(12)))
DC_C = ([0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0], list(range(12)))
AC_L = ([0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d], bytes.fromhex(
    "01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25"
    "262728292a3435363738393a434445464748494a535455565758595a636465666768696a737475767778797a83"
    "8485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3"
    "d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9fa"))
AC_C = ([0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77], bytes.fromhex(
    "000102031104052131061241510761711322328108144291a1b1c109233352f0156272d10a162434e125f11718"
    "191a262728292a35363738393a434445464748494a535455565758595a636465666768696a737475767778797a"
    "82838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9ca"
    "d2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9eaf2f3f4f5f6f7f8f9fa"))


def huff_codes(table):
    bits, vals = table
    codes, code, k = {}, 0, 0
    for length in range(1, 17):
        for _ in range(bits[length - 1]):
            codes[vals[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    return codes


COS = [[math.cos((2 * x + 1) * u * math.pi / 16) * (math.sqrt(0.5) if u == 0 else 1) / 2
        for x in range(8)] for u in range(8)]


def fdct(block):
    rows = [[sum(COS[u][x] * block[y * 8 + x] for x in range(8)) for u in range(8)] for y in range(8)]
    return [sum(COS[v][y] * rows[y][u] for y in range(8)) for v in range(8) for u in range(8)]


class BitWriter:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, code, length):
        self.acc = (self.acc << length) | code
        self.n += length
        while self.n >= 8:
            b = (self.acc >> (self.n - 8)) & 0xFF
            self.out.append(b)
            if b == 0xFF:
                self.out.append(0)
            self.n -= 8

    def flush(self):
        if self.n:
            self.put((1 << (8 - self.n)) - 1, 8 - self.n)


def jpeg_bytes(w, h, pixel, colour=True, quality=85):
    """pixel(x, y) -> (r, g, b). Baseline, 4:4:4 (or grey), one scan."""
    scale = 5000 / quality if quality < 50 else 200 - 2 * quality
    qt = [[max(1, min(255, (q * scale + 50) // 100)) for q in t] for t in (QL, QC)]
    ncomp = 3 if colour else 1
    planes = [[0.0] * (w * h) for _ in range(ncomp)]
    for y in range(h):
        for x in range(w):
            r, g, b = pixel(x, y)
            yy = 0.299 * r + 0.587 * g + 0.114 * b
            planes[0][y * w + x] = yy
            if colour:
                planes[1][y * w + x] = -0.1687 * r - 0.3313 * g + 0.5 * b + 128
                planes[2][y * w + x] = 0.5 * r - 0.4187 * g - 0.0813 * b + 128
    dc = [huff_codes(DC_L), huff_codes(DC_C)]
    ac = [huff_codes(AC_L), huff_codes(AC_C)]
    bw = BitWriter()
    pred = [0] * ncomp

    def enc_val(v):
        a = abs(v)
        n = a.bit_length()
        return n, (v if v >= 0 else v + (1 << n) - 1)

    for by in range(0, h, 8):
        for bx in range(0, w, 8):
            for c in range(ncomp):
                t = 0 if c == 0 else 1
                blk = [planes[c][min(by + j, h - 1) * w + min(bx + i, w - 1)] - 128
                       for j in range(8) for i in range(8)]
                coef = fdct(blk)
                q = [int(round(coef[ZIGZAG[k]] / qt[t][ZIGZAG[k]])) for k in range(64)]
                n, bits = enc_val(q[0] - pred[c])
                pred[c] = q[0]
                bw.put(*dc[t][n])
                if n:
                    bw.put(bits, n)
                run = 0
                for k in range(1, 64):
                    if q[k] == 0:
                        run += 1
                        continue
                    while run > 15:
                        bw.put(*ac[t][0xF0])
                        run -= 16
                    n, bits = enc_val(q[k])
                    bw.put(*ac[t][(run << 4) | n])
                    bw.put(bits, n)
                    run = 0
                if run:
                    bw.put(*ac[t][0x00])
    bw.flush()

    def seg(marker, data):
        return struct.pack(">BBH", 0xFF, marker, len(data) + 2) + data

    out = b"\xff\xd8" + seg(0xE0, b"JFIF\0\x01\x01\0\0\x01\0\x01\0\0")
    for i in range(2 if colour else 1):
        out += seg(0xDB, bytes([i]) + bytes(qt[i][ZIGZAG[k]] for k in range(64)))
    sof = struct.pack(">BHHB", 8, h, w, ncomp)
    for c in range(ncomp):
        sof += bytes([c + 1, 0x11, 0 if c == 0 else 1])
    out += seg(0xC0, sof)
    tables = [(0x00, DC_L), (0x10, AC_L)] + ([(0x01, DC_C), (0x11, AC_C)] if colour else [])
    for tc, (bits, vals) in tables:
        out += seg(0xC4, bytes([tc]) + bytes(bits) + bytes(vals))
    sos = bytes([ncomp]) + b"".join(bytes([c + 1, 0x00 if c == 0 else 0x11]) for c in range(ncomp))
    out += seg(0xDA, sos + b"\x00\x3f\x00")
    return out + bytes(bw.out) + b"\xff\xd9"


# ---------------------------------------------------------------------------------------------
# text

WORDS = ("the lantern keeper walked along harbour wall while gulls circled above grey water "
         "and fishing boats rocked quietly against their ropes she remembered winter her "
         "grandmother told stories about ships that sailed beyond edge of maps returning with "
         "strange spices letters written in ink made from cuttlefish nobody believed them "
         "except children who gathered every evening near fire listening until candles burned "
         "low morning came slowly over hills village woke bread ovens smoked roofs glittered "
         "with frost").split()


def filler(seed, paragraphs, words_min=40, words_max=120):
    """Deterministic made-up paragraphs (a tiny LCG, so every run writes the same book)."""
    state = seed
    out = []

    def rnd(n):
        nonlocal state
        state = (state * 1103515245 + 12345) & 0x7FFFFFFF
        return state % n

    for _ in range(paragraphs):
        n = words_min + rnd(words_max - words_min)
        words = []
        cap = True
        for i in range(n):
            w = WORDS[rnd(len(WORDS))]
            if cap:
                w = w.capitalize()
                cap = False
            if i == n - 1:
                w += "."
            elif rnd(11) == 0:
                w += "."
                cap = True
            elif rnd(7) == 0:
                w += ","
            words.append(w)
        out.append(" ".join(words))
    return out


def xhtml(title, body, head_extra=""):
    return f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>{title}</title>{head_extra}</head>
<body>
{body}
</body>
</html>
"""


# Element paths in the comments are the epub.js CFI paths the tests check.
CH1_BODY = """<section id="c1">
<h1>Chapter One</h1>
<p>The first paragraph of the first chapter, short and plain.</p>
<p>Second paragraph with <b>bold words</b>, <i>italic words</i> and <em>emphasis <strong>mixed</strong></em>, E = mc<sup>2</sup> and H<sub>2</sub>O.</p>
<div class="center">A centred line</div>
<div>Direct text in a div <div>inner div text</div> tail text after the inner div</div>
<p>Line one<br/>Line two<br/><br/><br/>Line after a gap</p>
<!-- a comment <p>not text</p> -->
<p><![CDATA[Some <raw> CDATA text]]></p>
<script type="text/javascript">var x = "<p>not text</p>";</script>
<h2 id="sec2">Second Section</h2>
<blockquote><p>A quoted paragraph, wise and short.</p></blockquote>
<ul><li>Apple</li><li>Pear</li></ul>
<ol start="3"><li>Third item</li><li><p>Fourth item in a paragraph</p></li></ol>
<hr/>
<p><img src="../img/pic.png" alt="A small picture"/></p>
<pre>  code line one
    code line two</pre>
<p>Entities: caf&eacute; &mdash; it&#8217;s &#x2026; &amp; &lt;tag&gt; a&nbsp;b &unknown; end</p>
<p>Soft: extra&shy;ordinary in&shy;com&shy;pre&shy;hen&shy;si&shy;bil&shy;i&shy;ties and more words to wrap the line around here</p>
<p>Long: Pneumonoultramicroscopicsilicovolcanoconiosispneumonoultramicroscopicsilicovolcanoconiosispneumonoultramicroscopicsilicovolcanoconiosis end.</p>
<p><span>Inline <a id="anchor1" href="#x">link</a> text</span></p>
</section>"""

COVER_BODY = """<div><img src="../img/pic.png" alt="Cover"/></div>"""

NAV = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>Contents</title></head>
<body>
<nav epub:type="landmarks"><ol><li><a href="text/ch1.xhtml">Start</a></li></ol></nav>
<nav epub:type="toc" id="toc"><h1>Contents</h1>
<ol>
  <li><a href="text/ch1.xhtml">Chapter One</a>
    <ol><li><a href="text/ch1.xhtml#sec2">Second <i>Section</i></a></li>
        <li><a href="text/ch1.xhtml#anchor1">An anchor</a></li></ol></li>
  <li><a href="text/ch2.xhtml">A Long Chapter</a></li>
  <li><span>Part without link</span><ol><li><a href="text/ch3.xhtml">Chapter Three &amp; Last</a></li></ol></li>
</ol></nav>
</body></html>
"""


def basic_epub():
    long_pars = filler(7, 230)
    ch2 = "<h1>A Long Chapter</h1>\n" + "\n".join(f"<p>{p}</p>" for p in long_pars)
    ch3 = "<h1>Chapter Three</h1>\n" + "\n".join(f"<p>{p}</p>" for p in filler(11, 6))
    opf = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="uid">test-basic</dc:identifier>
    <dc:title>The Lantern Keeper</dc:title>
    <dc:creator>Ada Testwriter</dc:creator>
    <dc:language>en</dc:language>
  </metadata>
  <manifest>
    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
    <item id="cover" href="text/cover.xhtml" media-type="application/xhtml+xml"/>
    <item id="chap01" href="text/ch1.xhtml" media-type="application/xhtml+xml"/>
    <item id="chap02" href="text/ch2.xhtml" media-type="application/xhtml+xml"/>
    <item id="chap03" href="text/ch3.xhtml" media-type="application/xhtml+xml"/>
    <item id="pic" href="img/pic.png" media-type="image/png"/>
    <item id="css" href="style.css" media-type="text/css"/>
  </manifest>
  <spine>
    <itemref idref="cover" linear="no"/>
    <itemref idref="chap01"/>
    <itemref idref="chap02"/>
    <itemref idref="chap03"/>
  </spine>
</package>
"""
    return zip_bytes([
        entry("mimetype", "application/epub+zip", method=0),
        entry("META-INF/container.xml", CONTAINER.format(opf="OPS/package.opf")),
        entry("OPS/package.opf", opf),
        entry("OPS/nav.xhtml", NAV),
        entry("OPS/text/cover.xhtml", xhtml("Cover", COVER_BODY), method=0),
        entry("OPS/text/ch1.xhtml", xhtml("Chapter One", CH1_BODY, "<style>p { color: red }</style>")),
        entry("OPS/text/ch2.xhtml", xhtml("A Long Chapter", ch2)),
        entry("OPS/text/ch3.xhtml", xhtml("Chapter Three", ch3), descriptor=True),
        entry("OPS/img/pic.png", picture_png(), method=0),
        entry("OPS/style.css", "p { text-indent: 1em }"),
    ])


# EPUB 2: NCX table of contents, OPF in a subfolder, a file name with a space, sloppy HTML.
NCX = """<?xml version="1.0" encoding="UTF-8"?>
<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">
<head><meta name="dtb:uid" content="x"/></head>
<docTitle><text>Old Style</text></docTitle>
<navMap>
  <navPoint id="n1" playOrder="1"><navLabel><text>Opening</text></navLabel><content src="Text/chapter%201.xhtml"/>
    <navPoint id="n2" playOrder="2"><navLabel><text>Inside the Opening</text></navLabel><content src="Text/chapter%201.xhtml#deep"/></navPoint>
  </navPoint>
  <navPoint id="n3" playOrder="3"><navLabel><text>Notes</text></navLabel><content src="Text/notes.html"/></navPoint>
  <navPoint id="n4" playOrder="4"><navLabel><text>Missing file</text></navLabel><content src="Text/nowhere.xhtml"/></navPoint>
</navMap>
</ncx>
"""

SLOPPY = """<html>
<body>
<H1>Opening</H1>
<P>An unclosed paragraph with &eacute;t&eacute; and &ldquo;quotes&rdquo;
<P>Another one &mdash; also unclosed, with a stray </span> end tag
<div><div><div>Deeply nested text</div></div></div>
<p id="deep">Text with   lots of
   white space	and tabs</p>
<p>&#150; a cp1252 dash via a numeric reference, and a raw \x96 byte</p>
</body>
</html>
"""


def ncx_epub():
    opf = """<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:opf="http://www.idpf.org/2007/opf">
    <dc:title>Old Style</dc:title>
    <dc:creator opf:role="aut">First Author</dc:creator>
    <dc:creator opf:role="aut">Second Author</dc:creator>
  </metadata>
  <manifest>
    <item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
    <item id="c1" href="Text/chapter%201.xhtml" media-type="application/xhtml+xml"/>
    <item id="notes" href="Text/notes.html" media-type="text/html"/>
    <item id="gone" href="Text/missing.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine toc="ncx">
    <itemref idref="c1"/>
    <itemref idref="gone"/>
    <itemref idref="notes" linear="no"/>
  </spine>
</package>
"""
    sloppy = SLOPPY.encode("latin-1")
    notes = "<html><body><p>Note one.</p><p>Note two.</p></body></html>"
    return zip_bytes([
        entry("mimetype", "application/epub+zip", method=0),
        entry("META-INF/container.xml", CONTAINER.format(opf="OEBPS/content.opf")),
        entry("OEBPS/content.opf", opf, descriptor=True),
        entry("OEBPS/toc.ncx", NCX),
        entry("OEBPS/Text/chapter 1.xhtml", sloppy),
        entry("OEBPS/Text/notes.html", notes, method=0),
    ])


def simple_parts(extra=None, opf_path="content.opf", container=True):
    opf = """<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="2.0">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Small</dc:title></metadata>
  <manifest><item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>
    <item id="f" href="font.otf" media-type="font/otf"/></manifest>
  <spine><itemref idref="a"/></spine>
</package>
"""
    parts = [entry("mimetype", "application/epub+zip", method=0)]
    if container:
        parts.append(entry("META-INF/container.xml", CONTAINER.format(opf=opf_path)))
    parts += [entry(opf_path, opf),
              entry("a.xhtml", xhtml("A", "<p>Just one paragraph of text.</p>")),
              entry("font.otf", b"\0" * 64, method=0)]
    if extra:
        parts.append(extra)
    return parts


def big_chapter_epub():
    """One chapter with tens of thousands of tags, so converting it takes many steps: a cancel
    has to be able to stop it part way through the chapter, not only between chapters."""
    opf = """<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="2.0">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Big</dc:title></metadata>
  <manifest><item id="a" href="a.xhtml" media-type="application/xhtml+xml"/></manifest>
  <spine><itemref idref="a"/></spine>
</package>
"""
    body = "\n".join(f"<p>Line {i} of a very long chapter.</p>" for i in range(12000))
    return zip_bytes([entry("mimetype", "application/epub+zip", method=0),
                      entry("META-INF/container.xml", CONTAINER.format(opf="content.opf")),
                      entry("content.opf", opf),
                      entry("a.xhtml", xhtml("Big", body))])


def three_chapter_epub(bad=None, huge=None):
    """Three chapters; `bad` gets a wrong checksum, `huge` is over the 4 MB a chapter may be.
    The other chapters must still convert and read."""
    opf = """<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="2.0">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Three</dc:title></metadata>
  <manifest><item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>
    <item id="c2" href="c2.xhtml" media-type="application/xhtml+xml"/>
    <item id="c3" href="c3.xhtml" media-type="application/xhtml+xml"/></manifest>
  <spine><itemref idref="c1"/><itemref idref="c2"/><itemref idref="c3"/></spine>
</package>
"""
    parts = [entry("mimetype", "application/epub+zip", method=0),
             entry("META-INF/container.xml", CONTAINER.format(opf="content.opf")),
             entry("content.opf", opf)]
    for n in (1, 2, 3):
        name = f"c{n}.xhtml"
        body = f"<p>Chapter {n} text.</p>"
        if name == huge:  # about 5.5 MB of paragraphs: more than the 4 MB a chapter may be
            body += "\n".join(f"<p>Paragraph {i} of a whole novel kept in one file, far too big.</p>"
                               for i in range(80000))
        parts.append(entry(name, xhtml(f"C{n}", body), bad_crc=name == bad))
    return zip_bytes(parts)


def toc_epub():
    """TOC entries that land inside chapters: one file with more sections than a small table
    holds, a heading right after text written directly in a div, a fragment written with
    percent escapes, and an HTML chapter whose <head> is never closed."""
    opf = """<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Signposts</dc:title></metadata>
  <manifest><item id="nav" href="nav.xhtml" properties="nav" media-type="application/xhtml+xml"/>
    <item id="many" href="many.xhtml" media-type="application/xhtml+xml"/>
    <item id="div" href="div.xhtml" media-type="application/xhtml+xml"/>
    <item id="loose" href="loose.html" media-type="text/html"/></manifest>
  <spine><itemref idref="many"/><itemref idref="div"/><itemref idref="loose"/></spine>
</package>
"""
    many = "\n".join(f'<h2 id="s{i}">Milestone {i}</h2>\n<p>The road past milestone {i} bends east.</p>'
                     for i in range(90))
    many += '\n<h2 id="caf\u00e9">The Caf\u00e9</h2>\n<p>Tea at the end of the road.</p>'
    div = ('<div>A note written straight into the div.<h2 id="two">The Second Part</h2>'
           '<p>After the heading.</p></div>')
    loose = ("<html><head><title>Loose</title>\n<body><p>Text after a head that is never closed.</p>"
             "</body></html>")
    links = "".join(f'<li><a href="many.xhtml#s{i}">Milestone {i}</a></li>' for i in range(90))
    links += '<li><a href="many.xhtml#caf%C3%A9">The Caf\u00e9</a></li>'
    links += '<li><a href="div.xhtml">Div</a><ol><li><a href="div.xhtml#two">The Second Part</a></li></ol></li>'
    links += '<li><a href="loose.html">Loose</a></li>'
    nav = ('<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><body>'
           f'<nav epub:type="toc"><ol>{links}</ol></nav></body></html>')
    return zip_bytes([entry("mimetype", "application/epub+zip", method=0),
                      entry("META-INF/container.xml", CONTAINER.format(opf="content.opf")),
                      entry("content.opf", opf),
                      entry("nav.xhtml", nav),
                      entry("many.xhtml", xhtml("Many", many)),
                      entry("div.xhtml", xhtml("Div", div)),
                      entry("loose.html", loose)])


def encryption(uri, algo):
    return f"""<?xml version="1.0"?>
<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container"
  xmlns:enc="http://www.w3.org/2001/04/xmlenc#">
  <enc:EncryptedData>
    <enc:EncryptionMethod Algorithm="{algo}"/>
    <enc:CipherData><enc:CipherReference URI="{uri}"/></enc:CipherData>
  </enc:EncryptedData>
</encryption>
"""


def png_raw(w, h, ctype, depth, row, chunk=1 << 16):
    """A big PNG fast: row(y) gives the raw (unfiltered) bytes of row y; filter 0 everywhere."""
    co = zlib.compressobj(6)
    comp = bytearray()
    for y in range(h):
        comp += co.compress(b"\0" + row(y))
    comp += co.flush()
    ihdr = struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0, 0)
    out = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr)
    for i in range(0, len(comp), chunk):
        out += png_chunk(b"IDAT", bytes(comp[i:i + chunk]))
    return out + png_chunk(b"IEND", b"")


def rings(x, y, cx, cy, period):
    """0..255: soft concentric rings, an easy pattern to recognise in the rendered pages."""
    d = math.hypot(x - cx, y - cy)
    return int(127.5 + 127.5 * math.cos(d * 2 * math.pi / period))


def picture_png():
    """The basic book's picture: 160 x 120, RGB, a dark frame around rings."""
    def px(x, y):
        if x < 4 or y < 4 or x >= 156 or y >= 116:
            return (20, 20, 20)
        v = rings(x, y, 80, 60, 24)
        return (v, (v + x) % 256, 255 - v)
    return png_bytes(160, 120, 2, 8, px)


def images_epub():
    """Pictures of every kind the reader meets: JPEG (colour, grey, small, a cover in an SVG
    wrapper), PNG in every colour type (palette with transparency, RGBA, grey + alpha,
    16-bit, 1-bit line art, interlaced), a big one to reduce, one taller than a page, and the
    failures (cut short, too big, missing, GIF, a spacer pixel). Patterns only, no photos."""
    cover = jpeg_bytes(300, 450, lambda x, y: (rings(x, y, 150, 225, 60), 90 + y // 5, 200 - x // 2))
    photo = jpeg_bytes(360, 270, lambda x, y: ((x * 255) // 359, (y * 255) // 269, rings(x, y, 180, 135, 40)))
    sketch = jpeg_bytes(120, 90, lambda x, y: (rings(x, y, 60, 45, 16),) * 3, colour=False)
    pal = [(i * 17, 255 - i * 17, (i * 40) % 256) for i in range(15)] + [(255, 255, 255)]
    palette = png_bytes(200, 150, 3, 8, lambda x, y: ((x // 20 + y // 15) % 16,), palette=pal,
                        trns=bytes([255] * 15 + [0]))
    def rgba(x, y):
        d = math.hypot(x - 80, y - 80)
        a = 255 if d < 60 else max(0, 255 - int((d - 60) * 12))
        return (200 - x, 40 + y, (x * y) % 256, a)
    alpha = png_bytes(160, 160, 6, 8, rgba)
    grey16 = png_bytes(100, 300, 0, 16, lambda x, y: (y * 216 + x * 4,))
    ga = png_bytes(120, 80, 4, 8, lambda x, y: (x * 2, 255 if (x // 10 + y // 10) % 2 else 64))
    rgb16 = png_bytes(90, 60, 2, 16, lambda x, y: (x * 700, y * 1000, 65535 - x * 500))
    lineart = png_bytes(240, 120, 0, 1, lambda x, y: (0 if abs((x - 120) ** 2 / 4 + (y - 60) ** 2 - 2500) < 120
                                                       or x in (0, 239) or y in (0, 119) else 1,))
    pal4 = png_bytes(64, 64, 3, 4, lambda x, y: ((x // 4 + y // 4) % 16,), palette=pal)
    interlaced = png_bytes(130, 97, 2, 8, lambda x, y: (rings(x, y, 65, 48, 20), x * 255 // 129, y * 255 // 96), interlace=True)
    dark, light = bytes([30] * 100), bytes([230] * 100)
    big = png_raw(2400, 3200, 0, 8, lambda y: (light + dark if (y // 100) % 2 else dark + light) * 12)
    tall = png_bytes(60, 1200, 0, 8, lambda x, y: (0 if x < 3 or x > 56 or y < 3 or y > 1196 else (y * 255) // 1199,))
    huge = png_raw(5200, 5200, 0, 8, lambda y: bytes(5200))  # over RD_PNG_MAX_PIXELS
    wide = png_raw(9000, 4, 0, 8, lambda y: bytes(9000))
    plate = png_bytes(240, 360, 0, 8, lambda x, y: (rings(x, y, 120, 180, 30),))
    spacer = png_bytes(1, 1, 6, 8, lambda x, y: (255, 255, 255, 0))
    broken_png = palette[: len(palette) // 2]
    broken_jpg = photo[: len(photo) // 2]
    gif = b"GIF89a" + bytes([2, 0, 2, 0, 0, 0, 0]) + b",\0\0\0\0\2\0\2\0\0\2\2D\1\0;"
    paras = filler(23, 30, 30, 70)
    p = iter(paras)
    ch1 = f"""<h1>Pictures</h1>
<p>{next(p)}</p>
<p><img src="../Images/photo.jpg" alt="Harbour at dusk"/></p>
<p>{next(p)}</p>
<p>A sketch inline <img src="../Images/sketch.jpg" alt="A small sketch"/> in the middle of a sentence.</p>
<p>{next(p)}</p>
<div class="figure"><img src="../Images/palette.png" alt="Palette squares"/><p class="caption">Squares from a palette, the white ones transparent.</p></div>
<p>{next(p)}</p>
<p><img src="../Images/alpha.png" alt="A soft disc"/></p>
<p><img src="../Images/grey16.png" alt="Sixteen-bit grey"/></p>
<p>{next(p)}</p>
<p><img src="../Images/ga.png"/><img src="../Images/rgb16.png" alt="RGB 16"/></p>
<blockquote><p><img src="../Images/lineart.png" alt="An oval"/></p></blockquote>
<p><img src="../Images/pal4.png" alt="Four-bit palette"/><img src="../Images/spacer.png" alt=""/></p>
<p>{next(p)}</p>
"""
    ch2 = f"""<h1>More Pictures</h1>
<p>{next(p)}</p>
<p><img src="../../Images/interlaced.png" alt="Interlaced rings"/></p>
<p><img src="../../Images/big.png" alt="A big chequerboard"/></p>
<p>{next(p)}</p>
<p><img src="../../Images/tall.png" alt="A very tall strip"/></p>
<p><img src="../../Images/broken.png" alt="Cut short"/></p>
<p><img src="../../Images/broken.jpg" alt="Cut short too"/></p>
<p><img src="../../Images/huge.png" alt="Too many pixels"/></p>
<p><img src="../../Images/wide.png" alt="Too wide"/></p>
<p><img src="../../Images/missing.png" alt="Not in the book"/></p>
<p><img src="../../Images/anim.gif" alt="A GIF"/></p>
<p><img src="http://example.com/x.png" alt="On the web"/></p>
<p><svg xmlns="http://www.w3.org/2000/svg" width="10" height="10"><circle r="4"/></svg></p>
<p>{next(p)}</p>
<p><img src="../../Images/photo.jpg" alt="Harbour again"/></p>
<p>{next(p)}</p>
"""
    cover_x = """<div><svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
 version="1.1" width="100%" height="100%" viewBox="0 0 300 450" preserveAspectRatio="xMidYMid meet">
<image width="300" height="450" xlink:href="../Images/cover.jpg"/></svg></div>"""
    plate_x = """<div class="plate"><img src="../Images/plate.png" alt="Plate one"/></div>"""
    opf = """<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="2.0">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Pictures</dc:title></metadata>
  <manifest><item id="cover" href="Text/cover.xhtml" media-type="application/xhtml+xml"/>
    <item id="c1" href="Text/ch1.xhtml" media-type="application/xhtml+xml"/>
    <item id="plate" href="Text/plate.xhtml" media-type="application/xhtml+xml"/>
    <item id="c2" href="Text/part/ch2.xhtml" media-type="application/xhtml+xml"/></manifest>
  <spine><itemref idref="cover"/><itemref idref="c1"/><itemref idref="plate"/><itemref idref="c2"/></spine>
</package>
"""
    files = {"cover.jpg": cover, "photo.jpg": photo, "sketch.jpg": sketch, "palette.png": palette,
             "alpha.png": alpha, "grey16.png": grey16, "ga.png": ga, "rgb16.png": rgb16,
             "lineart.png": lineart, "pal4.png": pal4, "interlaced.png": interlaced, "big.png": big,
             "tall.png": tall, "huge.png": huge, "wide.png": wide, "plate.png": plate,
             "spacer.png": spacer, "broken.png": broken_png, "broken.jpg": broken_jpg, "anim.gif": gif}
    parts = [entry("mimetype", "application/epub+zip", method=0),
             entry("META-INF/container.xml", CONTAINER.format(opf="OEBPS/content.opf")),
             entry("OEBPS/content.opf", opf),
             entry("OEBPS/Text/cover.xhtml", xhtml("Cover", cover_x)),
             entry("OEBPS/Text/ch1.xhtml", xhtml("Pictures", ch1)),
             entry("OEBPS/Text/plate.xhtml", xhtml("Plate", plate_x)),
             entry("OEBPS/Text/part/ch2.xhtml", xhtml("More Pictures", ch2))]
    # pictures stored, as EPUB makers do (the big ones deflated, which a stored zip can't shrink)
    for name, data in files.items():
        parts.append(entry("OEBPS/Images/" + name, data, method=8 if name in ("huge.png", "wide.png") else 0))
    return zip_bytes(parts)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out, exist_ok=True)
    books = {
        "basic.epub": basic_epub(),
        "ncx.epub": ncx_epub(),
        "drm.epub": zip_bytes(simple_parts(entry(
            "META-INF/encryption.xml", encryption("a.xhtml", "http://www.w3.org/2001/04/xmlenc#aes128-cbc")))),
        "fontobf.epub": zip_bytes(simple_parts(entry(
            "META-INF/encryption.xml", encryption("font.otf", "http://www.idpf.org/2008/embedding")))),
        "nocontainer.epub": zip_bytes(simple_parts(container=False, opf_path="x.opf")),
        "badcrc.epub": zip_bytes([dict(e, bad_crc=e["name"] == "a.xhtml") for e in simple_parts()]),
        "encrypted-entry.epub": zip_bytes([dict(e, encrypted=e["name"] == "a.xhtml") for e in simple_parts()]),
        "big-chapter.epub": big_chapter_epub(),
        "one-bad-chapter.epub": three_chapter_epub(bad="c2.xhtml"),
        "one-huge-chapter.epub": three_chapter_epub(huge="c2.xhtml"),
        "bad-then-huge.epub": three_chapter_epub(bad="c1.xhtml", huge="c2.xhtml"),
        "toc.epub": toc_epub(),
        "images.epub": images_epub(),
        "malformed.epub": b"PK\x03\x04 this is not really a zip file" + bytes(range(256)) * 4,
    }
    # a truncated copy of a good book: the central directory is gone
    books["truncated.epub"] = books["basic.epub"][: len(books["basic.epub"]) // 2]
    for name, data in books.items():
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
