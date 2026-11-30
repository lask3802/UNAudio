#!/bin/sh
# What real Vorbis setup headers ask of the vendored stb_vorbis: codebook sizes and the bytes
# the setup header makes it allocate, against the limits it puts on both. Three groups:
#   embedded   every setup header UNAudio carries for FSB5 banks (161), each opened with
#              every channel count from 1 to 8 it accepts
#   bundles    every Vorbis clip of the given bundles, as UNAudio rebuilds it from its bank
#   fixtures   the good .ogg files of the test fixtures (written by ffmpeg's libvorbis)
#   sh vorbis_setup_sizes.sh <repo> <build dir with una_bundle_probe and libunaudio_core.a> <scratch dir> <bundle>...
. "$(dirname "$0")/log_header.sh"
log_header "vorbis_setup_sizes.sh <repo> <build> <scratch> <$(( $# - 3 )) bundles>"
R="$1"; B="$2"; T="$3"; S="$(cd "$(dirname "$0")" && pwd)"; shift 3
mkdir -p "$T/fsb" "$T/ogg" "$T/setups"
cc -O2 -DNDEBUG -w -I"$R/Native~/ThirdParty" "$S/vorbis_setup_sizes.c" -lm -o "$T/sizes" || exit 1
g++ -std=gnu++17 -O2 -I"$R/Native~/Source" -I"$R/Native~/Include" "$S/fsb_to_ogg.cpp" "$B/libunaudio_core.a" -lasound -ldl -lpthread -o "$T/fsb_to_ogg" || exit 1
echo "embedded: $(python3 -I "$S/fsb_setups_to_ogg.py" "$R" "$T/setups")"
i=0
for bundle in "$@"; do
    i=$((i + 1))
    "$B/una_bundle_probe" extract "$bundle" "$T/fsb" "b$i" 2>/dev/null
done
"$T/fsb_to_ogg" "$T/ogg" "$T"/fsb/*.fsb > /dev/null
"$T/sizes" "$T"/setups/*.ogg > "$T/embedded.txt"
"$T/sizes" "$T"/ogg/*.ogg > "$T/bundles.txt"
"$T/sizes" "$R/Native~/Tests/fixtures"/tone_*.ogg "$R/Native~/Tests/fixtures"/sine_*.ogg > "$T/fixtures.txt"
for c in 1 2 3 4 5 6 7 8; do
    echo "embedded channels=$c opened=$(grep -c " channels=$c " "$T/embedded.txt") largest_setup_bytes=$(grep " channels=$c " "$T/embedded.txt" | sed 's/.*setup_bytes=//' | sort -n | tail -1)"
done
echo "embedded setups_that_opened_with_some_channel_count=$(sed -n 's/^file=setup_\([0-9a-f]*\)_.*/\1/p' "$T/embedded.txt" | sort -u | wc -l)"
for g in embedded bundles fixtures; do
    echo "$g $(tail -1 "$T/$g.txt")"
done
echo "limits_in_stb_vorbis: 65536 entries per codebook, 262144 per stream, $(sed -n 's/^#define UNAUDIO_SETUP_BYTES *//p' "$R/Native~/ThirdParty/stb_vorbis.c") bytes of setup allocations per stream"
