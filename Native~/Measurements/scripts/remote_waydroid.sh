#!/bin/sh
# Runs on the Linux host: pushes an Android x86_64 build into a running Waydroid session
# (`waydroid session start`), runs the tests and the benchmark there (with MediaCodec) and
# removes what it pushed.
#   UNA_COMMIT=<commit> sh remote_waydroid.sh <android x86_64 build dir> <repo> <bundles dir> <out dir>
set -u
BUILD="$1"; REPO="$2"; BUNDLES="$3"; OUT="$4"
HOSTDIR="$HOME/.local/share/waydroid/data/local/tmp/una_measure"
DEV=/data/local/tmp/una_measure
mkdir -p "$OUT"
sudo rm -rf "$HOSTDIR"
sudo mkdir -p "$HOSTDIR/bundles" "$HOSTDIR/scripts"
sudo cp "$BUILD/UNAudioTests" "$BUILD/una_bundle_probe" "$HOSTDIR/"
sudo cp -r "$REPO/Native~/Tests/fixtures" "$HOSTDIR/fixtures"
sudo cp "$BUNDLES/bench_linux" "$BUNDLES/bench_android" "$HOSTDIR/bundles/"
sudo cp "$REPO/Native~/Measurements/scripts/log_header.sh" "$REPO/Native~/Measurements/scripts/run_tests.sh" \
        "$REPO/Native~/Measurements/scripts/bench_native.sh" "$HOSTDIR/scripts/"
sudo chmod -R a+rX "$HOSTDIR"
sudo chmod 755 "$HOSTDIR/UNAudioTests" "$HOSTDIR/una_bundle_probe"
sudo waydroid shell -- sh -c "cd $DEV && UNA_COMMIT=${UNA_COMMIT:-unknown} sh scripts/run_tests.sh ./UNAudioTests $DEV/fixtures" > "$OUT/tests_release.log" 2>&1
sudo waydroid shell -- sh -c "cd $DEV && UNA_COMMIT=${UNA_COMMIT:-unknown} sh scripts/bench_native.sh ./una_bundle_probe $DEV/bundles platform" > "$OUT/native_bench.txt" 2>&1
sudo rm -rf "$HOSTDIR"
