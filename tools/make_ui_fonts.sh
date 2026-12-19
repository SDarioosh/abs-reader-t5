#!/usr/bin/env bash
# Generates the UI fonts that come from Fira Sans with epdiy's scripts/fontconvert.py:
#   firasans_sb_12.h, firasans_sb_20.h  SemiBold 12/20: Latin-1, Latin Extended-A, Greek,
#                                        Cyrillic, punctuation and the keyboard's arrows/keys
#   firasans_x_12.h, firasans_x_20.h    Regular 12/20, those scripts only: the fallback of
#                                        epdiy's FiraSans_12/20 (gfx_fallback() in gfx.c)
# firasans_12.h and firasans_20.h are epdiy's demo fonts, kept as they are (they carry the
# symbols: arrows, check marks, stars). firasans_sb_32.h (ASCII, the sleep screen) is unchanged.
# Needs python3 with freetype-py and fontTools, and network access to raw.githubusercontent.com.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$REPO/main/fonts"
CONVERT="$REPO/components/epdiy/scripts/fontconvert.py"
TOOLS="$REPO/tools/font_tools.py"
BASE="https://raw.githubusercontent.com/google/fonts/main/ofl/firasans"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

curl -fsSL --retry 3 -o "$WORK/sb.ttf" "$BASE/FiraSans-SemiBold.ttf"
curl -fsSL --retry 3 -o "$WORK/r.ttf" "$BASE/FiraSans-Regular.ttf"

gen() { # name size ttf set out
    local chars
    chars="$(python3 -I "$TOOLS" chars "$3" "$4")"
    python3 -I "$CONVERT" "$1" "$2" "$3" --compress --string="$chars" > "$OUT/$5" 2> "$WORK/$1.log"
    echo "$5: $(grep -c '^    {' "$OUT/$5") glyph lines"
}

gen FiraSansSB_12 12 "$WORK/sb.ttf" ui firasans_sb_12.h
gen FiraSansSB_20 20 "$WORK/sb.ttf" ui firasans_sb_20.h
gen FiraSansX_12 12 "$WORK/r.ttf" ui-extra firasans_x_12.h
gen FiraSansX_20 20 "$WORK/r.ttf" ui-extra firasans_x_20.h
echo "UI fonts written to $OUT"
