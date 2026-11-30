#!/bin/sh
# Runs on the Mac, in a source tree unpacked from `git archive <commit>`:
#   UNA_COMMIT=<commit> sh Native~/Measurements/scripts/remote_macos.sh <bundles dir> <out dir>
# Builds Release with the tests, runs them and the benchmark (with AudioToolbox), then builds
# the iOS static library and counts its exported una_ symbols.
set -u
export PATH=/opt/homebrew/bin:$PATH
B="$1"; O="$2"; S="$(dirname "$0")"
mkdir -p "$O"
. "$S/log_header.sh"
{ log_header "cmake Release build, macOS"; cmake -S Native~ -B build -DCMAKE_BUILD_TYPE=Release -DUNAUDIO_BUILD_TESTS=ON && cmake --build build -j 8; echo "# exit=$?"; } > "$O/build.log" 2>&1
sh "$S/run_tests.sh" build/UNAudioTests Native~/Tests/fixtures > "$O/tests_release.log" 2>&1
sh "$S/bench_native.sh" build/una_bundle_probe "$B" platform > "$O/native_bench.txt" 2>&1
{ log_header "cmake -G Xcode -DCMAKE_SYSTEM_NAME=iOS, Release, iphoneos, unsigned"
  cmake -S Native~ -B build-ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 > "$O/ios_configure.log" 2>&1
  cmake --build build-ios --config Release -- -sdk iphoneos CODE_SIGNING_ALLOWED=NO 2>&1 | grep -E "BUILD SUCCEEDED|BUILD FAILED|error:|warning: unused" | head -20
  for lib in $(find build-ios -name 'libUNAudio.a'); do
      echo "library=$lib bytes=$(stat -f %z "$lib") arch=$(lipo -archs "$lib")"
      echo "exported_una_symbols=$(nm -gU "$lib" 2>/dev/null | grep -c ' T _una_')"
  done
} > "$O/ios_build.log" 2>&1
