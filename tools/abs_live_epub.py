#!/usr/bin/env python3
"""Writes a tiny 3-chapter EPUB (fictional test text) for the live ABS test.

usage: abs_live_epub.py OUT.epub [TITLE] [AUTHOR] [--grey] [--jpeg] [--style=N] [--no-cover]
                       [--chapters=N] [--edge] [--drm]
The mimetype entry is stored first and uncompressed, as the EPUB container spec requires.
The book has a generated 600 x 900 PNG cover (a gradient, stripes and a disc; drawn here,
no image library needed), marked both the EPUB 3 way (properties="cover-image") and the
EPUB 2 way (<meta name="cover">), so Audiobookshelf extracts it when it scans the book.
--grey makes the cover a one-channel greyscale PNG. --jpeg stores the cover as a baseline
JPEG instead (needs Pillow): Audiobookshelf then serves 4:2:0 covers, which the T5 decodes
with the ROM decoder, while a PNG source takes its fallback decoder. --style=1 or 2 draws
the cover in other colours with the disc moved, so several test books look different.
--no-cover leaves the cover out; --chapters=N writes N chapters (default 3); --edge adds the
emulator scenarios' awkward chapters (tools/qemu/scenarios.py): an empty one, one long
paragraph with a very long word, a table and nested lists, and non-Latin text. --drm adds
a META-INF/encryption.xml that marks chapter 1 as AES-encrypted (the text stays plain): the
reader must refuse the book as DRM-protected.
"""
import html
import struct
import sys
import uuid
import zipfile
import zlib

args = [a for a in sys.argv[1:] if not a.startswith("--")]
grey = "--grey" in sys.argv[1:]
jpeg = "--jpeg" in sys.argv[1:]
style = next((int(a.split("=", 1)[1]) for a in sys.argv[1:] if a.startswith("--style=")), 0)
no_cover = "--no-cover" in sys.argv[1:]
nchap = next((int(a.split("=", 1)[1]) for a in sys.argv[1:] if a.startswith("--chapters=")), 3)
edge = "--edge" in sys.argv[1:]
drm = "--drm" in sys.argv[1:]
out = args[0]
title = args[1] if len(args) > 1 else "Lantern Test Book"
author = args[2] if len(args) > 2 else "Test Author"


def cover_rows(w=600, h=900, grey=False, style=0):
    """A test cover: a dark-to-light gradient, diagonal stripes at the top and a lit disc."""
    rows = []
    disc_x = (w // 2, w // 3, 2 * w // 3)[style % 3]
    disc_y = (int(h * 0.55), int(h * 0.4), int(h * 0.7))[style % 3]
    for y in range(h):
        row = bytearray()
        for x in range(w):
            t = y / (h - 1)
            r, g, b = int(20 + 200 * t), int(40 + 120 * t), int(90 + 60 * (1 - t))
            if style % 3 == 1:
                r, g, b = b, r, g
            elif style % 3 == 2:
                r, g, b = g, b // 2, r
            if y < 160 and ((x + (y if style % 2 == 0 else -y)) // 24) % 2 == 0:
                r, g, b = 240, 200, 60
            dx, dy = x - disc_x, y - disc_y
            if dx * dx + dy * dy < 150 * 150:
                r, g, b = 250, 235, 180
            if grey:
                row.append((r * 77 + g * 150 + b * 29) >> 8)
            else:
                row += bytes((r, g, b))
        rows.append(bytes(row))
    return rows


def cover_jpeg(w=600, h=900, grey=False, style=0):
    import io

    from PIL import Image  # only for --jpeg

    img = Image.frombytes("L" if grey else "RGB", (w, h), b"".join(cover_rows(w, h, grey, style)))
    buf = io.BytesIO()
    img.save(buf, "JPEG", quality=90)  # baseline, 4:2:0
    return buf.getvalue()


def cover_png(w=600, h=900, grey=False, style=0):
    rows = [b"\0" + r for r in cover_rows(w, h, grey, style)]  # filter type None

    def chunk(kind, data):
        c = kind + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 0 if grey else 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
            + chunk(b"IEND", b""))

container = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>"""

chapters = []
for n in range(1, nchap + 1):
    paras = "\n".join(
        f"<p>Chapter {n}, paragraph {i}: the lantern keeper counted the boats and wrote the tide "
        f"tables by hand, line {i} of a test text that exists only to be paged through.</p>"
        for i in range(1, 25))
    if edge and n == 2:
        paras = ""  # an empty chapter: no pages, skipped both ways
    elif edge and n == 3:
        long_word = "Lantern" * 60
        paras = ("<p>" + " ".join(f"word{i}" for i in range(1500)) + " " + long_word
                 + " https://example.invalid/" + "a/" * 80 + "</p>"
                 "<table><tr><td>cell one</td><td>cell two</td></tr><tr><td>three</td><td>four"
                 "</td></tr></table><ul><li>outer<ul><li>inner one</li><li>inner two<ol><li>"
                 "deepest</li></ol></li></ul></li></ul>"
                 "<p>Caf\u00e9 cr\u00e8me, na\u00efve fa\u00e7ade, \u00dcber, "
                 "\u65e5\u672c\u8a9e, \u0627\u0644\u0639\u0631\u0628\u064a\u0629, "
                 "\U0001F600 emoji.</p>")
    heading = "" if edge and n == 2 else f"<h1>Chapter {n}</h1>"  # the empty one: nothing at all
    chapters.append(f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Chapter {n}</title></head>
<body>{heading}
{paras}
</body></html>""")

cover_name, cover_type = ("cover.jpg", "image/jpeg") if jpeg else ("cover.png", "image/png")
cover_item = "" if no_cover else (f'    <item id="cover-img" href="{cover_name}" media-type="{cover_type}" '
                                  'properties="cover-image"/>\n')
items = "\n".join(f'    <item id="c{n}" href="ch{n}.xhtml" media-type="application/xhtml+xml"/>'
                  for n in range(1, nchap + 1))
refs = "".join(f'<itemref idref="c{n}"/>' for n in range(1, nchap + 1))
opf = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="uid">urn:uuid:{uuid.uuid5(uuid.NAMESPACE_URL, "abs-reader-test/" + title)}</dc:identifier>
    <dc:title>{html.escape(title)}</dc:title>
    <dc:creator>{html.escape(author)}</dc:creator>
    <dc:language>en</dc:language>
    <meta property="dcterms:modified">2026-01-01T00:00:00Z</meta>
{'' if no_cover else '    <meta name="cover" content="cover-img"/>' + chr(10)}  </metadata>
  <manifest>
{cover_item}    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
{items}
  </manifest>
  <spine>{refs}</spine>
</package>"""

nav = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>Contents</title></head><body>
<nav epub:type="toc"><ol>
""" + "".join(f'<li><a href="ch{n}.xhtml">Chapter {n}</a></li>' for n in range(1, nchap + 1)) + """
</ol></nav></body></html>"""

with zipfile.ZipFile(out, "w") as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/epub+zip", compress_type=zipfile.ZIP_STORED)
    z.writestr("META-INF/container.xml", container, compress_type=zipfile.ZIP_DEFLATED)
    if drm:
        z.writestr("META-INF/encryption.xml", """<?xml version="1.0" encoding="UTF-8"?>
<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container"
  xmlns:enc="http://www.w3.org/2001/04/xmlenc#"><enc:EncryptedData>
<enc:EncryptionMethod Algorithm="http://www.w3.org/2001/04/xmlenc#aes128-cbc"/>
<enc:CipherData><enc:CipherReference URI="OEBPS/ch1.xhtml"/></enc:CipherData>
</enc:EncryptedData></encryption>""", compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/content.opf", opf, compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/nav.xhtml", nav, compress_type=zipfile.ZIP_DEFLATED)
    for n, ch in enumerate(chapters, 1):
        z.writestr(f"OEBPS/ch{n}.xhtml", ch, compress_type=zipfile.ZIP_DEFLATED)
    if not no_cover:
        cover = cover_jpeg(grey=grey, style=style) if jpeg else cover_png(grey=grey, style=style)
        z.writestr("OEBPS/" + cover_name, cover, compress_type=zipfile.ZIP_STORED)
