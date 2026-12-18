#!/usr/bin/env python3
"""Helpers for tools/make_fonts.sh (fontTools + freetype-py only).

  font_tools.py instance <variable.ttf> <out.ttf> wght=700 opsz=12
      Static instance of a variable font (fontTools.varLib.instancer).
  font_tools.py chars <font.ttf>
      Prints the reader's character set, limited to the characters the font has.

Why "chars": epdiy's fontconvert.py writes its interval table from the requested code point
ranges but skips glyphs the font lacks, so a range with a hole makes the table point past the
end of the glyph array. Passing only characters the font has (--string) keeps them in step.
"""
import sys

# ASCII, Latin-1, Latin Extended-A, general punctuation (dashes, quotes, ellipsis, bullets),
# and the Windows-1252 extras books still contain (euro, trademark, florin, modifier circumflex
# and tilde, minus sign).
RANGES = [(0x20, 0x7E), (0xA0, 0xFF), (0x100, 0x17F), (0x2010, 0x205F)]
EXTRA = [0x192, 0x2C6, 0x2DC, 0x20AC, 0x2122, 0x2212]


def wanted():
    cps = []
    for a, b in RANGES:
        cps.extend(range(a, b + 1))
    cps.extend(EXTRA)
    return sorted(set(cps))


def cmd_chars(path):
    import freetype
    face = freetype.Face(path)
    out = []
    for cp in wanted():
        # Leave out controls/format characters (soft hyphen is drawn by the reader as "-",
        # zero-width and direction marks are never drawn) and characters the font lacks.
        if cp in (0xAD, 0x200B, 0x200C, 0x200D, 0x200E, 0x200F) or 0x2028 <= cp <= 0x202E:
            continue
        if 0x2060 <= cp <= 0x206F:
            continue
        if face.get_char_index(cp):
            out.append(chr(cp))
    sys.stdout.write("".join(out))


def cmd_instance(src, dst, axes):
    from fontTools.ttLib import TTFont
    from fontTools.varLib import instancer
    font = TTFont(src)
    limits = {}
    for a in axes:
        k, v = a.split("=")
        limits[k] = float(v)
    static = instancer.instantiateVariableFont(font, limits, updateFontNames=False)
    static.save(dst)


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "chars":
        cmd_chars(sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == "instance":
        cmd_instance(sys.argv[2], sys.argv[3], sys.argv[4:])
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
