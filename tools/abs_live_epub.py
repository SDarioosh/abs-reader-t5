#!/usr/bin/env python3
"""Writes a tiny 3-chapter EPUB (fictional test text) for the live ABS test.

usage: abs_live_epub.py OUT.epub [TITLE] [AUTHOR]
The mimetype entry is stored first and uncompressed, as the EPUB container spec requires.
"""
import sys
import zipfile

out = sys.argv[1]
title = sys.argv[2] if len(sys.argv) > 2 else "Lantern Test Book"
author = sys.argv[3] if len(sys.argv) > 3 else "Test Author"

container = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>"""

chapters = []
for n in range(1, 4):
    paras = "\n".join(
        f"<p>Chapter {n}, paragraph {i}: the lantern keeper counted the boats and wrote the tide "
        f"tables by hand, line {i} of a test text that exists only to be paged through.</p>"
        for i in range(1, 25))
    chapters.append(f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Chapter {n}</title></head>
<body><h1>Chapter {n}</h1>
{paras}
</body></html>""")

opf = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="uid">urn:uuid:5d8a3c2e-0000-4000-8000-abcdefabcdef</dc:identifier>
    <dc:title>{title}</dc:title>
    <dc:creator>{author}</dc:creator>
    <dc:language>en</dc:language>
    <meta property="dcterms:modified">2026-01-01T00:00:00Z</meta>
  </metadata>
  <manifest>
    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
    <item id="c1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
    <item id="c2" href="ch2.xhtml" media-type="application/xhtml+xml"/>
    <item id="c3" href="ch3.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine><itemref idref="c1"/><itemref idref="c2"/><itemref idref="c3"/></spine>
</package>"""

nav = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>Contents</title></head><body>
<nav epub:type="toc"><ol>
<li><a href="ch1.xhtml">Chapter 1</a></li><li><a href="ch2.xhtml">Chapter 2</a></li>
<li><a href="ch3.xhtml">Chapter 3</a></li></ol></nav></body></html>"""

with zipfile.ZipFile(out, "w") as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/epub+zip", compress_type=zipfile.ZIP_STORED)
    z.writestr("META-INF/container.xml", container, compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/content.opf", opf, compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/nav.xhtml", nav, compress_type=zipfile.ZIP_DEFLATED)
    for n, ch in enumerate(chapters, 1):
        z.writestr(f"OEBPS/ch{n}.xhtml", ch, compress_type=zipfile.ZIP_DEFLATED)
