#!/bin/sh
# How large the codebooks of real Vorbis streams are: the figures behind the limits the
# vendored stb_vorbis puts on a setup header. Streams: every Vorbis clip of the given bundles
# (as UNAudio rebuilds them from their FSB5 banks) and the good .ogg fixtures.
#   sh codebook_sizes.sh <repo> <build dir with una_bundle_probe and libunaudio_core.a> <scratch dir> <bundle>...
. "$(dirname "$0")/log_header.sh"
log_header "codebook_sizes.sh <repo> <build> <scratch> <$(( $# - 3 )) bundles>"
R="$1"; B="$2"; T="$3"; S="$(cd "$(dirname "$0")" && pwd)"; shift 3
mkdir -p "$T/src" "$T/fsb" "$T/ogg"
# stb_vorbis with one line added: print every codebook's entry count as it is read
sed 's|c->entries = (get_bits(f, 8)<<16) + (y<<8) + x;|& fprintf(stderr, "CB %d\\n", c->entries);|' "$R/Native~/ThirdParty/stb_vorbis.c" > "$T/src/stb_vorbis.c"
grep -q 'fprintf(stderr, "CB' "$T/src/stb_vorbis.c" || { echo "could not instrument stb_vorbis.c" >&2; exit 1; }
cc -O1 -w -I"$T/src" "$S/ogg_open_check.c" -lm -o "$T/open" || exit 1
g++ -std=gnu++17 -O2 -I"$R/Native~/Source" -I"$R/Native~/Include" "$S/fsb_to_ogg.cpp" "$B/libunaudio_core.a" -lasound -ldl -lpthread -o "$T/fsb_to_ogg" || exit 1
i=0
for bundle in "$@"; do
    i=$((i + 1))
    "$B/una_bundle_probe" extract "$bundle" "$T/fsb" "b$i" 2>/dev/null
done
"$T/fsb_to_ogg" "$T/ogg" "$T"/fsb/*.fsb > /dev/null
streams=0; books=0; maxbook=0; maxtotal=0; maxbooks=0
for f in "$T"/ogg/*.ogg "$R/Native~/Tests/fixtures"/tone_*.ogg "$R/Native~/Tests/fixtures"/sine_*.ogg; do
    e=$("$T/open" "$f" 2>&1 >/dev/null | sed -n 's/^CB //p')
    [ -n "$e" ] || continue
    streams=$((streams + 1))
    n=0; total=0
    for x in $e; do
        n=$((n + 1)); total=$((total + x))
        [ "$x" -gt "$maxbook" ] && maxbook=$x
    done
    books=$((books + n))
    [ "$total" -gt "$maxtotal" ] && maxtotal=$total
    [ "$n" -gt "$maxbooks" ] && maxbooks=$n
done
echo "streams=$streams codebooks=$books largest_codebook_entries=$maxbook most_entries_in_one_stream=$maxtotal most_codebooks_in_one_stream=$maxbooks"
echo "limits_in_stb_vorbis: 65536 entries per codebook, 262144 per stream"
