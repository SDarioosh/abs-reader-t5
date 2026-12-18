#!/usr/bin/env python3
"""Writes the small EPUBs the host tests use (test/book) into a directory.

    python3 -I tools/make_test_epubs.py <out-dir>

The text is fictional and written for these tests. The zip files are put together by hand
(not with zipfile) so each entry can be stored or deflated, use a data descriptor, or carry a
wrong checksum - the awkward cases the converter has to handle.
"""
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

# a 1x1 white PNG
PNG = bytes.fromhex(
    "89504e470d0a1a0a0000000d4948445200000001000000010806000000"
    "1f15c4890000000d4944415478da63f8ffff3f0005fe02fea7d5a9cf0000000049454e44ae426082")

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
        entry("OPS/img/pic.png", PNG, method=0),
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
        "malformed.epub": b"PK\x03\x04 this is not really a zip file" + bytes(range(256)) * 4,
    }
    # a truncated copy of a good book: the central directory is gone
    books["truncated.epub"] = books["basic.epub"][: len(books["basic.epub"]) // 2]
    for name, data in books.items():
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
