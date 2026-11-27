#!/bin/sh
# Timings of the bundle path, one line per case (the best of 7 runs for `decode`, the median
# of 7 for `engine`; see Native~/Tests/bundle_probe.cpp).
#   sh bench_native.sh <una_bundle_probe> <bundles dir> [platform] > native_bench.txt
# <bundles dir> holds the benchmark bundles built by unity/FixtureBuilder.cs:
#   bench_linux        LZ4, StandaloneLinux64      bench_android  LZ4, Android (has the MP3 clip)
#   bench_linux_lzma   the same clips, LZMA        bench_linux_raw  uncompressed   (both optional)
# With `platform` as third argument the operating system's decoders are measured as well.
. "$(dirname "$0")/log_header.sh"
log_header "bench_native.sh <probe> <bundles> $3"
P="$1"; B="$2"; N=7
run() { "$P" "$@" 2>/dev/null; }
run engine "$B/bench_linux" song_vorbis_cim decode16 software $N
run engine "$B/bench_linux" song_vorbis_cim stream software $N
run engine "$B/bench_linux" sfx_vorbis decode16 software $N
run engine "$B/bench_linux" song_adpcm decode16 software $N
run engine "$B/bench_linux" song_adpcm stream software $N
run engine "$B/bench_linux" song_pcm decode16 software $N
run engine "$B/bench_android" song_mp3 decode16 software $N
run engine "$B/bench_android" song_mp3 stream software $N
run decode "$B/bench_linux" song_vorbis_cim - software $N
run decode "$B/bench_linux" song_adpcm - software $N
run decode "$B/bench_linux" song_pcm - software $N
run decode "$B/bench_linux" sfx_vorbis - software $N
run decode "$B/bench_linux" sfx_adpcm - software $N
run decode "$B/bench_android" song_mp3 - software $N
if [ -f "$B/bench_linux_lzma" ]; then
    run decode "$B/bench_linux_lzma" song_vorbis_cim - software $N | sed 's/^/archive=lzma /'
    run engine "$B/bench_linux_lzma" song_vorbis_cim stream software $N | sed 's/^/archive=lzma /'
fi
if [ -f "$B/bench_linux_raw" ]; then
    run decode "$B/bench_linux_raw" song_vorbis_cim - software $N | sed 's/^/archive=raw /'
fi
if [ "$3" = platform ]; then
    run engine "$B/bench_android" song_mp3 decode16 platform $N
    run engine "$B/bench_linux" song_vorbis_cim decode16 platform $N
    run engine "$B/bench_linux" sfx_vorbis decode16 platform $N
    run decode "$B/bench_android" song_mp3 - platform $N
    run decode "$B/bench_linux" song_vorbis_cim - platform $N
    run decode "$B/bench_linux" sfx_vorbis - platform $N
fi
# The first Vorbis bank of a process also unpacks the embedded setup table: one run, so that
# cost is in convert_ms (compare with the best-of-7 line above).
run decode "$B/bench_linux" song_vorbis_cim - software 1 | sed 's/^/first_use=1 /'
