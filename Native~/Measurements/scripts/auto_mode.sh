#!/bin/sh
# What UNA_LOAD_AUTO chooses for every clip of a bundle, next to the two modes it chooses from.
#   sh auto_mode.sh <una_bundle_probe> <bundle> [runs] > auto_mode.txt
# One line per clip and mode, from `una_bundle_probe engine` (medians of the runs; Null device,
# 48 kHz, 16-bit PCM): `became` is the mode the clip ended up in, clip_bytes what it holds
# once loaded, peak_clip_bytes the most the engine's clips held on the way.
. "$(dirname "$0")/log_header.sh"
PROBE="$1"; BUNDLE="$2"; N="${3:-5}"
log_header "auto_mode.sh <probe> <bundle> $N"
echo "# bundle=$(basename "$BUNDLE") auto_stream_bytes=0 (the default, 4 MiB)"
"$PROBE" list "$BUNDLE" 2>/dev/null | awk -F'\t' 'NF > 3 { print $2 }' | while read -r clip; do
    for mode in decode16 stream auto; do
        "$PROBE" engine "$BUNDLE" "$clip" "$mode" software "$N" 2>&1
    done
done
