#!/bin/sh
# Builds switch_stress.cpp against a build of the library made here, and runs it: what changing
# the clip that is played does when it is done quickly, and a seek into what is not decoded yet.
#   sh switch_stress.sh <repo> <scratch dir> <release|asan|tsan> [more of those]
# <repo> is where the library is built from; give a tree of another commit (and its hash in
# UNA_LIBRARY_COMMIT when it is not a git checkout) to run this tool against that library.
# release is -O2; asan is ASan + UBSan (with float-cast-overflow); tsan is ThreadSanitizer.
# The inputs are <scratch>/in/song1.ogg .. song4.ogg: 120 s, 44.1 kHz stereo, Vorbis quality 5.
# They are made with ffmpeg when they are not there (the tones of
# Native~/Tests/gen_bench_fixtures.sh at four pitches, with pink noise so that the decoder has
# work to do); their SHA-256 is printed, and a run on another machine is given the same files
# by copying that directory.
# Exit status 0 only when every run ended with 0: the tool's own verdict (see its header) and
# no sanitizer report. The times it prints are not judged.
set -u
[ $# -ge 3 ] || { echo "usage: switch_stress.sh <repo> <scratch dir> <release|asan|tsan>..." >&2; exit 2; }
. "$(dirname "$0")/log_header.sh"
R="$(cd "$1" && pwd)" || exit 2
S="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$2/in" && T="$(cd "$2" && pwd)" || exit 2
shift 2
log_header "switch_stress.sh <repo> <scratch> $*"
# The library is built from <repo>, the tool is the one next to this script. They differ when a
# change is measured: <repo> is then a tree of the commit before it (UNA_LIBRARY_COMMIT says which).
echo "# library=$(git -C "$R" rev-parse HEAD 2> /dev/null || echo "${UNA_LIBRARY_COMMIT:-unknown}")"
export PATH="/opt/homebrew/bin:$PATH"
sha() { if command -v sha256sum > /dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }
n=1
for f0 in 220 247 262 294; do
    f="$T/in/song$n.ogg"
    if [ ! -f "$f" ]; then
        e="0.28*sin(2*PI*$f0*t)*(0.6+0.4*sin(2*PI*2.5*t))+0.18*sin(2*PI*1.5*$f0*t+0.3*sin(2*PI*5*t))+0.12*sin(2*PI*2*$f0*t)*exp(-4*mod(t\,0.4))+0.08*sin(2*PI*4*$f0*t)*exp(-12*mod(t\,0.2))"
        ffmpeg -hide_banner -loglevel error -y -f lavfi -i "aevalsrc=$e|$e:s=44100:d=120" -f lavfi -i "anoisesrc=d=120:c=pink:r=44100:a=0.2:seed=$n" \
            -filter_complex "[1]pan=stereo|c0=c0|c1=c0[n];[0][n]amix=inputs=2:normalize=0" -c:a libvorbis -q:a 5 "$f" || { echo "ffmpeg could not make $f" >&2; exit 2; }
    fi
    echo "# input song$n.ogg bytes=$(wc -c < "$f" | tr -d ' ') sha256=$(sha "$f")"
    n=$((n + 1))
done
case "$(uname -s)" in
    Darwin) LIBS="-framework AudioToolbox -framework CoreAudio -framework CoreFoundation -framework AVFoundation -framework Foundation -framework AudioUnit";;
    *) LIBS="-lasound -ldl -lpthread";;
esac
echo "# compiler=$(${CXX:-c++} --version | head -1)"
bad=0
for kind in "$@"; do
    case "$kind" in
        release) type=Release; FL=""; OPT="-O2 -DNDEBUG";;
        asan) type=RelWithDebInfo; FL="-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -fno-sanitize-recover=undefined,float-cast-overflow"; OPT="-O2 -g -DNDEBUG";;
        tsan) type=RelWithDebInfo; FL="-fsanitize=thread -fno-omit-frame-pointer"; OPT="-O2 -g -DNDEBUG";;
        *) echo "unknown build '$kind'" >&2; exit 2;;
    esac
    B="$T/build-$kind"
    { cmake -S "$R/Native~" -B "$B" -DCMAKE_BUILD_TYPE=$type "-DCMAKE_C_FLAGS=$FL" "-DCMAKE_CXX_FLAGS=$FL" && cmake --build "$B" --target unaudio_core -j 8; } > "$T/build-$kind.log" 2>&1 \
        || { echo "build=$kind: the library did not build (see $T/build-$kind.log)"; bad=1; continue; }
    ${CXX:-c++} -std=gnu++17 $OPT $FL -DUNAUDIO_BUILDING -I"$R/Native~/Include" -I"$R/Native~/Source" "$S/switch_stress.cpp" "$R/Native~/Source/Engine/Api.cpp" "$B/libunaudio_core.a" $LIBS -o "$T/switch_stress_$kind" > "$T/link-$kind.log" 2>&1 \
        || { echo "build=$kind: switch_stress.cpp did not build"; tail -5 "$T/link-$kind.log"; bad=1; continue; }
    echo "# build=$kind type=$type flags=${FL:-none}"
    { "$T/switch_stress_$kind" "$T/in/song1.ogg" "$T/in/song2.ogg" "$T/in/song3.ogg" "$T/in/song4.ogg" 2>&1; echo $? > "$T/rc"; } | sed -e "s#$R/##g" -e "s#$T/##g" -e "s#$HOME#<home>#g"
    rc=$(cat "$T/rc" 2> /dev/null); rm -f "$T/rc"
    echo "build=$kind exit=${rc:-unknown}"
    [ "${rc:-1}" = 0 ] || bad=1
done
exit $bad
