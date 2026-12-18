#!/usr/bin/env bash
# Generates the reader fonts in main/fonts/ (reader_<family>_<style>_<size>.h) with epdiy's
# scripts/fontconvert.py. Needs python3 with freetype-py and fontTools, and network access to
# raw.githubusercontent.com (google/fonts). Downloads go to a fresh temporary directory.
#
#   tools/make_fonts.sh              all families and sizes
#   SIZES="10 12" tools/make_fonts.sh
#
# Serif: Literata (variable font -> static wght 400/700 instances at opsz 12).
# Sans:  Fira Sans (static TTFs).
# Both under the SIL Open Font License 1.1 (main/fonts/OFL-*.txt).
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$REPO/main/fonts"
CONVERT="$REPO/components/epdiy/scripts/fontconvert.py"
TOOLS="$REPO/tools/font_tools.py"
SIZES="${SIZES:-10 11 12 14 16}"
BASE="https://raw.githubusercontent.com/google/fonts/main/ofl"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/dl" "$WORK/ttf"

fetch() { # url file
    curl -fsSL --retry 3 -o "$WORK/dl/$2" "$1"
}

fetch "$BASE/literata/Literata%5Bopsz,wght%5D.ttf" Literata-VF.ttf
fetch "$BASE/literata/Literata-Italic%5Bopsz,wght%5D.ttf" Literata-Italic-VF.ttf
fetch "$BASE/literata/OFL.txt" OFL-Literata.txt
for s in Regular Bold Italic BoldItalic; do
    fetch "$BASE/firasans/FiraSans-$s.ttf" "FiraSans-$s.ttf"
done
fetch "$BASE/firasans/OFL.txt" OFL-FiraSans.txt

# Static Literata instances. opsz 12 is the "text" optical size: sturdier strokes than the
# display sizes, which matters at e-paper resolution.
python3 -I "$TOOLS" instance "$WORK/dl/Literata-VF.ttf" "$WORK/ttf/serif_r.ttf" wght=400 opsz=12
python3 -I "$TOOLS" instance "$WORK/dl/Literata-VF.ttf" "$WORK/ttf/serif_b.ttf" wght=700 opsz=12
python3 -I "$TOOLS" instance "$WORK/dl/Literata-Italic-VF.ttf" "$WORK/ttf/serif_i.ttf" wght=400 opsz=12
python3 -I "$TOOLS" instance "$WORK/dl/Literata-Italic-VF.ttf" "$WORK/ttf/serif_bi.ttf" wght=700 opsz=12
cp "$WORK/dl/FiraSans-Regular.ttf" "$WORK/ttf/sans_r.ttf"
cp "$WORK/dl/FiraSans-Bold.ttf" "$WORK/ttf/sans_b.ttf"
cp "$WORK/dl/FiraSans-Italic.ttf" "$WORK/ttf/sans_i.ttf"
cp "$WORK/dl/FiraSans-BoldItalic.ttf" "$WORK/ttf/sans_bi.ttf"

rm -f "$OUT"/reader_serif_*.h "$OUT"/reader_sans_*.h
for fam in serif sans; do
    for st in r b i bi; do
        ttf="$WORK/ttf/${fam}_${st}.ttf"
        chars="$(python3 -I "$TOOLS" chars "$ttf")"
        for size in $SIZES; do
            name="reader_${fam}_${st}_${size}"
            python3 -I "$CONVERT" "$name" "$size" "$ttf" --compress --string="$chars" \
                > "$OUT/$name.h" 2> "$WORK/$name.log"
            echo "$name: $(grep -c '^    {' "$OUT/$name.h") glyph lines"
        done
    done
done

cp "$WORK/dl/OFL-Literata.txt" "$OUT/OFL-Literata.txt"
cp "$WORK/dl/OFL-FiraSans.txt" "$OUT/OFL-FiraSans.txt"
echo "fonts written to $OUT"
