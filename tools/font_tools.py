#!/usr/bin/env python3
"""Helpers for tools/make_fonts.sh (fontTools + freetype-py only).

  font_tools.py instance <variable.ttf> <out.ttf> wght=700 opsz=12
      Static instance of a variable font (fontTools.varLib.instancer).
  font_tools.py chars <font.ttf> [reader|ui|ui-extra]
      Prints a character set, limited to the characters the font has:
      reader (default) for the book fonts, ui for the SemiBold UI fonts, ui-extra for the
      small Regular fonts that give the UI's Regular fonts the scripts they lack.

Why "chars": epdiy's fontconvert.py writes its interval table from the requested code point
ranges but skips glyphs the font lacks, so a range with a hole makes the table point past the
end of the glyph array. Passing only characters the font has (--string) keeps them in step.
"""
import sys

# Latin Extended-A, Greek and Coptic (modern Greek), and Cyrillic (Russian, Ukrainian,
# Belarusian, Bulgarian, Serbian, Macedonian: U+0400-045F plus Ukrainian Ghe with upturn).
SCRIPTS = [(0x100, 0x17F), (0x370, 0x3FF), (0x400, 0x45F), (0x490, 0x491)]

# ASCII, Latin-1, the scripts above, general punctuation (dashes, quotes, ellipsis, bullets),
# and the Windows-1252 extras books still contain (euro, trademark, florin, modifier circumflex
# and tilde, minus sign).
SETS = {
    "reader": ([(0x20, 0x7E), (0xA0, 0xFF)] + SCRIPTS + [(0x2010, 0x205F)],
               [0x192, 0x2C6, 0x2DC, 0x20AC, 0x2122, 0x2212]),
    # The SemiBold UI fonts: as before (Latin-1, punctuation, the keyboard's arrows and keys)
    # plus the scripts, so titles keep their weight in any of them.
    "ui": ([(0x20, 0x7E), (0xA0, 0xFF)] + SCRIPTS + [(0x2010, 0x205F)],
           [0x2190, 0x2191, 0x2192, 0x2193, 0x21E6, 0x21E7, 0x21E8, 0x21E9, 0x21EA,
            0x2326, 0x2327, 0x2328, 0x232B, 0x23CE, 0x25AF, 0x25CA]),
    # Only the scripts: the Regular UI fonts (epdiy's FiraSans_12/20) fall back to these.
    "ui-extra": (SCRIPTS, []),
}


def wanted(name="reader"):
    ranges, extra = SETS[name]
    cps = []
    for a, b in ranges:
        cps.extend(range(a, b + 1))
    cps.extend(extra)
    return sorted(set(cps))


def cmd_chars(path, name="reader"):
    import freetype
    face = freetype.Face(path)
    out = []
    for cp in wanted(name):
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
        cmd_chars(sys.argv[2], sys.argv[3] if len(sys.argv) >= 4 else "reader")
    elif len(sys.argv) >= 4 and sys.argv[1] == "instance":
        cmd_instance(sys.argv[2], sys.argv[3], sys.argv[4:])
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
