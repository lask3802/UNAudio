#!/bin/sh
# What the compiler options that are on give, and what the ones that are not on would give.
#   sh build_variants.sh <repo> <scratch> <bundles dir> [rounds] > build_variants.txt
# Builds una_bundle_probe several ways and runs the same loads with each build in turn,
# <rounds> times over (default 3), so that a drift of the machine shows as a difference between
# rounds and not between builds:
#   release       as shipped: CMAKE_BUILD_TYPE=Release (-O3 -DNDEBUG), UNAUDIO_SIMD=ON
#   lto           release + CMAKE_INTERPROCEDURAL_OPTIMIZATION=ON (link-time optimization)
#   o2            CMAKE_BUILD_TYPE=RelWithDebInfo: -O2 -g -DNDEBUG (CMakeLists.txt adds -O3 for Release only)
#   no_simd       release with UNAUDIO_SIMD=OFF: the scalar mixer and resampler kernels
#   mp3_no_simd   release with -DDR_MP3_NO_SIMD: dr_mp3 without its SSE / NEON code
#   x86_64_v3     x86-64 only: release with -march=x86-64-v3 (AVX2, FMA); will not start on a processor without them
# Each line is the probe's own line with the build and the round in front:
#   engine  a load through the whole engine on the Null device, resampled to 48 kHz, median of 7: loaded_ms
#   decode  the decoder alone on the calling thread, best of 7: decode_ms
# <bundles dir> is the one bench_native.sh takes (bench_linux, bench_android).
. "$(dirname "$0")/log_header.sh"
REPO="$1"; W="$2"; B="$3"; ROUNDS="${4:-3}"
export PATH=/opt/homebrew/bin:$PATH
log_header "build_variants.sh <repo> <scratch> <bundles> $ROUNDS"
echo "# compiler=$(c++ --version | head -1)"
mkdir -p "$W"
VARIANTS="release lto o2 no_simd mp3_no_simd"
case "$(uname -m)" in x86_64) VARIANTS="$VARIANTS x86_64_v3";; esac
for v in $VARIANTS; do
    type=Release; extra=""; flags=""
    case $v in
        lto) extra="-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON";;
        o2) type=RelWithDebInfo;;
        no_simd) extra="-DUNAUDIO_SIMD=OFF";;
        mp3_no_simd) flags="-DDR_MP3_NO_SIMD";;
        x86_64_v3) flags="-march=x86-64-v3";;
    esac
    if cmake -S "$REPO/Native~" -B "$W/$v" -DCMAKE_BUILD_TYPE=$type -DUNAUDIO_BUILD_TESTS=ON $extra "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags" > "$W/$v.configure.log" 2>&1 \
        && cmake --build "$W/$v" --target una_bundle_probe -j 8 > "$W/$v.build.log" 2>&1; then
        echo "# build=$v type=$type cmake_options=${extra:-none} extra_flags=${flags:-none} probe_bytes=$(wc -c < "$W/$v/una_bundle_probe" | tr -d ' ')"
    else
        echo "# build=$v did not build: $(tail -1 "$W/$v.build.log" 2>/dev/null | cut -c1-200)"
        VARIANTS=$(echo " $VARIANTS " | sed "s/ $v / /")
    fi
done
round=1
while [ "$round" -le "$ROUNDS" ]; do
    for v in $VARIANTS; do
        P="$W/$v/una_bundle_probe"
        for c in "bench_linux song_vorbis_cim" "bench_linux song_pcm" "bench_android song_mp3"; do
            set -- $c
            echo "build=$v round=$round what=engine $("$P" engine "$B/$1" "$2" decode16 software 7 2>/dev/null)"
            echo "build=$v round=$round what=decode $("$P" decode "$B/$1" "$2" - software 7 2>/dev/null)"
        done
    done
    round=$((round + 1))
done
