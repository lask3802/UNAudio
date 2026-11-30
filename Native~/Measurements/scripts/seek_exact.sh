#!/bin/sh
# Builds seek_exact.cpp against a build of the library and runs it: does a pipeline that
# seeks decode the same samples as one that reads in order, and what does a seek cost.
#   sh seek_exact.sh <repo> <build dir with libunaudio_core.a> <bundle or audio file>...
# The bundles used for the logs are the benchmark bundles of scripts/unity/README.md
# (bench_android, bench_linux: 120 s clips as Vorbis, MP3, ADPCM and PCM) and three of the
# test fixtures. Times are of one call each, on whatever machine runs it.
set -u
[ $# -ge 3 ] || { echo "usage: seek_exact.sh <repo> <build dir> <file>..." >&2; exit 2; }
. "$(dirname "$0")/log_header.sh"
R="$(cd "$1" && pwd)" || exit 2
B="$(cd "$2" && pwd)" || exit 2
S="$(cd "$(dirname "$0")" && pwd)"
shift 2
log_header "seek_exact.sh <repo> <build> $(for f in "$@"; do printf '%s ' "$(basename "$f")"; done)"
export PATH="/opt/homebrew/bin:$PATH"
case "$(uname -s)" in
    Darwin) LIBS="-framework AudioToolbox -framework CoreAudio -framework CoreFoundation -framework AVFoundation -framework Foundation -framework AudioUnit";;
    *) LIBS="-lasound -ldl -lpthread";;
esac
echo "# compiler=$(${CXX:-c++} --version | head -1)"
${CXX:-c++} -std=gnu++17 -O2 -DNDEBUG -DUNAUDIO_BUILDING -I"$R/Native~/Include" -I"$R/Native~/Source" "$S/seek_exact.cpp" "$B/libunaudio_core.a" $LIBS -o "$B/seek_exact" > "$B/seek_exact.build.log" 2>&1 \
    || { echo "seek_exact.cpp did not build"; tail -5 "$B/seek_exact.build.log"; exit 1; }
"$B/seek_exact" "$@"
rc=$?
echo "# exit=$rc"
exit $rc
