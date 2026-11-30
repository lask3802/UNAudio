#!/bin/sh
# Exported dynamic symbols of libUNAudio.so builds: how many una_*, how many others.
#   sh symbols.sh <nm> <libUNAudio.so>...
. "$(dirname "$0")/log_header.sh"
log_header "symbols.sh"
NM="$1"; shift
for lib in "$@"; do
    all=$("$NM" -D --defined-only "$lib" | wc -l | tr -d ' ')
    una=$("$NM" -D --defined-only "$lib" | grep -c ' T una_')
    echo "library=$lib bytes=$(stat -c %s "$lib") una_symbols=$una other_symbols=$((all - una))"
done
