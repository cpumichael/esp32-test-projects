#!/usr/bin/env bash
# Regenerate the subpixel and 1-bit mono test fonts in components/font/subpixel/ (see tools/fontgen.py).
#   tools/fontgen_subpixel.sh <dir with AtkinsonHyperlegible-Regular.ttf and -Bold.ttf> [python]
# The python needs Pillow and freetype-py (a throwaway venv, not the IDF one). The grayscale
# fonts these are compared with are the committed components/font/font_atkinson*.c files.
set -euo pipefail
ttf_dir=${1:?usage: $0 <ttf dir> [python]}
python=${2:-python3}
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/components/font/subpixel
mkdir -p "$out"
license="Atkinson Hyperlegible: SIL Open Font License, see licenses/Atkinson-OFL.txt."
for spec in "Regular 12 atkinson12" "Regular 14 atkinson14" "Regular 16 atkinson16" \
            "Regular 24 atkinson24" "Bold 16 atkinson_bold16"; do
    set -- $spec
    for render in mono lcd-rgb lcd-bgr lcdv-rgb lcdv-bgr; do
        name=font_$3_${render//-/_}
        "$python" -I "$root/tools/fontgen.py" "$ttf_dir/AtkinsonHyperlegible-$1.ttf" "$2" "$name" \
            "$out/$name.c" --render "$render" --license "$license"
    done
done
