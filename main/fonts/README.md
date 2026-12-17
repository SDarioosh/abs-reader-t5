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

ASCII, Latin-1, Latin Extended-A, General Punctuation (U+2010-205F) and a few extras
(ƒ, ˆ, ˜, €, ™, −), only the characters each font has. The soft hyphen, zero-width
and bidi control characters are left out on purpose: the layout handles them without a
glyph. A character a font lacks is drawn as `?`.

## Size

40 headers, about 365 glyphs each, compressed with `--compress`: about 1.5 MB of bitmaps
plus glyph tables, 1.73 MB of flash in total (`reader_fonts.c.o` text size for ESP32-S3).
The headers themselves are about 10 MB of C source.

## Regenerating

    tools/make_fonts.sh                 # all sizes
    SIZES="10 12" tools/make_fonts.sh   # some sizes

It downloads the fonts into a fresh temporary directory, needs Python 3 with fontTools, and
writes the headers here with `components/epdiy/scripts/fontconvert.py`. Changing the size
list means updating `reader_fonts.c` too.
