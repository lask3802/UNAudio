#!/bin/sh
# The vendored stb_vorbis seeking in a file where no page has a usable position, built at
# several optimization levels (the loop this guards against only ended by luck at -O2 and up),
# and the same with the stb_vorbis.c of another commit for comparison.
#   sh vorbis_seek_levels.sh <repo> <scratch dir> [<commit to compare with>]
. "$(dirname "$0")/log_header.sh"
log_header "vorbis_seek_levels.sh"
R="$1"; T="$2"; S="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$T/now" "$T/before"
python3 -I "$S/gen_ogg_no_position.py" "$R/Native~/Tests/fixtures/tone_48k_stereo_3s.ogg" "$T/no_position.ogg"
cp "$R/Native~/ThirdParty/stb_vorbis.c" "$T/now/"
if [ -n "${3:-}" ]; then git -C "$R" show "$3:Native~/ThirdParty/stb_vorbis.c" > "$T/before/stb_vorbis.c"; fi
for level in O0 O1 Os O2 O3; do
    for which in before now; do
        [ -f "$T/$which/stb_vorbis.c" ] || continue
        cc -$level -DNDEBUG -w -I"$T/$which" "$S/vorbis_seek_check.c" -lm -o "$T/$which/check_$level" || continue
        printf '%s -%s: ' "$which" "$level"
        "$T/$which/check_$level" "$T/no_position.ogg" 1000 2>&1 | tr '\n' ' '
        echo
    done
done
