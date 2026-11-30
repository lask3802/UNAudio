#!/bin/sh
# Shows what the modes of fuzz_mutate.cpp can find in a setup header, by running them on a
# commit from before the setup-header fixes: the header mutation mode (ogg) and the generator
# (setup), built without a sanitizer against a Release build of that commit.
#   sh fuzz_setup_mode_check.sh <repo> <scratch dir> <commit before the fixes> <seconds per run>
. "$(dirname "$0")/log_header.sh"
log_header "fuzz_setup_mode_check.sh <repo> <scratch> $3 $4"
R="$1"; T="$2"; S="$(cd "$(dirname "$0")" && pwd)"
rm -rf "$T/src" "$T/build"
mkdir -p "$T/src"
git -C "$R" archive "$3" Native~ | tar -x -C "$T/src" || exit 1
cmake -S "$T/src/Native~" -B "$T/build" -DCMAKE_BUILD_TYPE=Release > /dev/null && cmake --build "$T/build" --target unaudio_core -j 8 > /dev/null || exit 1
g++ -std=gnu++17 -O2 -DNDEBUG -I"$T/src/Native~/Source" -I"$T/src/Native~/Include" "$S/fuzz_mutate.cpp" "$T/build/libunaudio_core.a" -lasound -ldl -lpthread -o "$T/fuzz" || exit 1
# a seed for the mutation mode that the old code decodes: one small codebook, one floor, one residue, one submap
python3 -I -B -c "
import sys
sys.path.insert(0, sys.argv[1])
import gen_ogg_setup_fixtures as g
open(sys.argv[2], 'wb').write(g.stream([(2, 1, 0, 1)], 0))
" "$R/Native~/Tools" "$T/plain.ogg" || exit 1
for run in 1 2; do
    for mode in ogg setup; do
        rm -rf "$T/out"; mkdir -p "$T/out"
        if [ $mode = ogg ]; then seeds="$T/plain.ogg $R/Native~/Tests/fixtures/tone_44k_mono_2s.ogg"; else seeds=""; fi
        line=$(timeout $(( $4 + 60 )) "$T/fuzz" $mode "$4" "$T/out" $seeds 2>&1 | tail -1)
        echo "commit=$3 run=$run $line kept=$(ls "$T/out" | tr '\n' ' ')"
    done
done
