# Reader fonts

The book text fonts (`reader_*.h`, looked up by `rd_reader_fonts()` in `reader_fonts.c`).
The UI fonts in this folder (`firasans_*.h`, `ui_fonts.c`) are separate.

| Family | Font | Source | License |
|---|---|---|---|
| Serif (`RD_FONT_SERIF`) | Literata (TypeTogether) | google/fonts `ofl/literata`, variable font | SIL OFL 1.1, `OFL-Literata.txt` |
| Sans (`RD_FONT_SANS`) | Fira Sans (Mozilla / Carrois) | google/fonts `ofl/firasans`, static TTFs | SIL OFL 1.1, `OFL-FiraSans.txt` |

Literata comes only as a variable font, so `tools/font_tools.py` cuts static instances with
fontTools' instancer: weight 400 and 700, optical size 12 (the text cut; the display cuts
have hairlines that break up on e-paper).

## Sizes and styles

Four styles per family (regular, bold, italic, bold italic) in five sizes, which are the
five steps of the Size setting:

| Step | 0 | 1 | 2 (default) | 3 | 4 |
|---|---|---|---|---|---|
| Point size at fontconvert's 150 dpi | 10 | 11 | 12 | 14 | 16 |
| Line height (`advance_y`), serif regular | 31 px | 34 px | 37 px | 43 px | 49 px |

The panel is about 234 ppi, so the steps come out at about 6.4, 7, 7.7, 9 and 10.3 pt on
the glass: with medium margins a line holds roughly 40 characters at step 0 and 25 at step 4.
Headings use the next sizes up (h1 = step + 2, h2 = step + 1, capped at 16 pt),
superscripts and subscripts two steps down, and the footer step 0. The Line spacing
setting scales `advance_y`.

## Coverage

ASCII, Latin-1, Latin Extended-A, Greek (U+0370-03FF), Cyrillic (U+0400-045F and Ґ ґ),
General Punctuation (U+2010-205F) and a few extras (ƒ, ˆ, ˜, €, ™, −), only the characters
each font has (Literata lacks a few archaic Greek letters that Fira Sans has). The soft hyphen, zero-width
and bidi control characters are left out on purpose: the layout handles them without a
glyph. A character a font lacks is drawn as `?`.

## Size

40 headers, about 560 (Literata) to 590 (Fira Sans) glyphs each, compressed with
`--compress`: about 2.4 MB of bitmaps plus glyph tables (it was 1.5 MB before Greek and
Cyrillic), well inside the 7 MB app slot.

## UI fonts

`firasans_12.h` and `firasans_20.h` (Regular) are epdiy's demo fonts, with its symbols. The
SemiBold `firasans_sb_12.h` and `firasans_sb_20.h` and the scripts-only Regular
`firasans_x_12.h` and `firasans_x_20.h` come from `tools/make_ui_fonts.sh`: Latin-1, Latin
Extended-A, Greek, Cyrillic, punctuation and the keyboard's keys in SemiBold, and the same
scripts in Regular for the demo fonts to fall back to (`gfx_fallback()` in `main/board/gfx.c`).
`firasans_sb_32.h` (ASCII, the sleep screen) falls back to Regular 20.

## Regenerating

    tools/make_fonts.sh                 # all sizes
    SIZES="10 12" tools/make_fonts.sh   # some sizes

`tools/make_ui_fonts.sh` does the same for the UI fonts. Both download the fonts into a fresh
temporary directory, need Python 3 with freetype-py and fontTools, and write the headers here with `components/epdiy/scripts/fontconvert.py`. Changing the size
list means updating `reader_fonts.c` too.
