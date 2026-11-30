#!/bin/sh
# Opens every file under the given directories as a bundle, reads and decodes every clip.
#   sh sweep_bundles.sh <una_bundle_probe> <scratch dir> <dir>... ; python3 -I summarize_sweep.py <scratch dir>/sweep.tsv
# The per-file lines (with the files' paths) stay in the scratch directory; only the summary
# is meant to be kept.
P="$1"; T="$2"; shift 2
rm -rf "$T/parts" && mkdir -p "$T/parts"
# One output file per worker, so lines of parallel workers never interleave.
find "$@" -type f -print0 | xargs -0 -n 64 -P "$(getconf _NPROCESSORS_ONLN)" sh -c 'out="$1"; probe="$2"; shift 2; "$probe" sweep "$@" >> "$out/part.$$.tsv" 2>/dev/null' sh "$T/parts" "$P"
cat "$T"/parts/part.*.tsv > "$T/sweep.tsv"
