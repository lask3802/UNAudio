#!/bin/sh
# Runs on the Mac (arm64), in a source tree unpacked from `git archive <commit>`:
#   UNA_COMMIT=<commit> sh Native~/Measurements/scripts/remote_macos_asan.sh <stb_vorbis.c from before the setup-header fixes> <out dir> <fuzz seconds>
# 1. tests_asan_ubsan.log    the test suite built by clang with ASan + UBSan
# 2. ogg_headers.txt         the untrusted-header fixtures opened by the stb_vorbis from before
#                            the setup-header fixes and by this one (plain -O2 builds: exit
#                            status, time, peak memory), and what the sanitizers say of the
#                            first one before the fixes
# 3. fuzz_ogg_headers.txt    the header modes of fuzz_mutate.cpp under ASan + UBSan, 4 processes:
#                            two mutating the headers of the fixtures (ogg), two writing
#                            streams field by field (setup)
# float-cast-overflow is named in the flags: converting an out-of-range float to an int is
# where arm64 and x86 differ, and not every compiler has it in -fsanitize=undefined.
set -u
export PATH=/opt/homebrew/bin:$PATH
OLD="$1"; O="$2"; SECS="$3"; S="$(dirname "$0")"; FX=Native~/Tests/fixtures
FL="-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -fno-sanitize-recover=undefined,float-cast-overflow"
HERE="$(pwd)"
mkdir -p "$O" scratch/before scratch/now
. "$S/log_header.sh"
# sanitizer reports print absolute paths: keep them relative to the source tree
strip_paths() { sed -e "s#$HERE/##g" -e "s#$HOME#<home>#g"; }

{
    log_header "remote_macos_asan.sh: cmake RelWithDebInfo with the flags below, then UNAudioTests"
    echo "# build: $(cc --version | head -1); $FL"
    cmake -S Native~ -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUNAUDIO_BUILD_TESTS=ON "-DCMAKE_C_FLAGS=$FL" "-DCMAKE_CXX_FLAGS=$FL" > scratch/configure.log 2>&1 \
        && cmake --build build-asan -j 8 > scratch/build.log 2>&1 || tail -20 scratch/build.log
    UNA_TEST_FIXTURES_DIR="$FX" build-asan/UNAudioTests > scratch/tests.log 2>&1
    rc=$?
    strip_paths < scratch/tests.log
    echo "# exit=$rc"
} > "$O/tests_asan_ubsan.log" 2>&1

{
    log_header "remote_macos_asan.sh: ogg_open_check.c built with cc -O2 -DNDEBUG against the stb_vorbis.c given as 'before' and this one; peak memory from /usr/bin/time -l"
    echo "# before: sha256=$(shasum -a 256 "$OLD" | cut -d' ' -f1) (the file given on the command line)"
    cp "$OLD" scratch/before/stb_vorbis.c
    cp Native~/ThirdParty/stb_vorbis.c scratch/now/stb_vorbis.c
    for which in before now; do
        cc -O2 -DNDEBUG -w -Iscratch/$which "$S/ogg_open_check.c" -o scratch/$which/check || exit 1
    done
    # recoverable, so that the report of the conversion is followed by the one of the write
    cc -O1 -g -w -fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -Iscratch/before "$S/ogg_open_check.c" -o scratch/before/check_asan || exit 1
    for f in damaged_ogg_lookup1_overflow damaged_ogg_lookup1_table damaged_ogg_lookup2_values \
             damaged_ogg_residue_classdata ogg_setup_within_budget ogg_setup_over_budget ogg_sixteen_submaps ogg_residue_partitions \
             damaged_ogg_empty_codebook tone_44k_mono_2s; do
        for which in before now; do
            /usr/bin/time -l scratch/$which/check "$FX/$f.ogg" > scratch/out.txt 2> scratch/time.txt
            scratch/$which/check "$FX/$f.ogg" > scratch/out.txt 2> /dev/null
            rc=$?
            echo "$f.ogg $which: exit=$rc $(tail -1 scratch/out.txt | sed 's/ peak_rss_kb=.*//') peak_rss_bytes=$(awk '/maximum resident set size/ {print $1}' scratch/time.txt)"
        done
    done
    echo "# damaged_ogg_lookup1_overflow.ogg before the fixes, under ASan + UBSan (set to go on after a report):"
    scratch/before/check_asan "$FX/damaged_ogg_lookup1_overflow.ogg" 2>&1 | grep -E "runtime error|ERROR: AddressSanitizer|WRITE of size|is located|#[0-2] " | strip_paths | cut -c1-200 | head -10
} > "$O/ogg_headers.txt" 2> scratch/ogg_headers.err

{
    log_header "remote_macos_asan.sh: fuzz_mutate.cpp, 4 processes of $SECS s (1 and 2: ogg; 3 and 4: setup), built by clang++ -O2 with the flags below against the library of tests_asan_ubsan.log"
    echo "# build: $FL"
    echo "# seeds of the ogg mode: process 1 the four good .ogg fixtures, the two small complete streams (ogg_sixteen_submaps.ogg, ogg_residue_partitions.ogg) and the three damaged comment headers; process 2 every .ogg fixture. The setup mode takes none."
    FW="-framework AudioToolbox -framework CoreAudio -framework CoreFoundation -framework AVFoundation -framework Foundation -framework AudioUnit"
    clang++ -std=c++17 -O2 -g -DNDEBUG $FL -INative~/Include -INative~/Source "$S/fuzz_mutate.cpp" build-asan/libunaudio_core.a $FW -o scratch/fuzz_asan 2> scratch/link.log || { tail -5 scratch/link.log; exit 1; }
    SMALL="$FX/tone_44k_mono_2s.ogg $FX/tone_48k_51_1s.ogg $FX/tone_48k_stereo_3s.ogg $FX/sine_48k_stereo_100ms.ogg $FX/ogg_sixteen_submaps.ogg $FX/ogg_residue_partitions.ogg $FX/damaged_ogg_comment_count.ogg $FX/damaged_ogg_comment_partial.ogg $FX/damaged_ogg_comment_negative.ogg"
    for i in 1 2 3 4; do
        rm -rf scratch/fuzz$i; mkdir -p scratch/fuzz$i
        case $i in 1) mode=ogg; seeds="$SMALL";; 2) mode=ogg; seeds="$FX"/*.ogg;; *) mode=setup; seeds="";; esac
        ( scratch/fuzz_asan $mode "$SECS" scratch/fuzz$i $seeds > scratch/fuzz$i/log.txt 2>&1; echo "exit=$?" >> scratch/fuzz$i/log.txt ) &
    done
    wait
    for i in 1 2 3 4; do
        echo "process=$i $(grep '^mode=' scratch/fuzz$i/log.txt) $(tail -1 scratch/fuzz$i/log.txt) kept_inputs=$(ls scratch/fuzz$i | grep -c -v log.txt)"
        grep -m3 -E "runtime error|ERROR: AddressSanitizer|TIMEOUT|CRASH" scratch/fuzz$i/log.txt | strip_paths | cut -c1-200
    done
} > "$O/fuzz_ogg_headers.txt" 2>&1
