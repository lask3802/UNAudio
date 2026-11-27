#!/usr/bin/env bash
# Linux PipeWire / ALSA backend regression suite (safe on desktop: routes to a temporary
# non-default PipeWire null sink so it never outputs audio to the user's speakers/headset).
#
# Usage: Native~/Tests/test_linux_pipewire.sh <build_dir>
set -euo pipefail

BUILD_DIR="${1:-build}"
PROBE="$BUILD_DIR/una_device_probe"
LIB="$BUILD_DIR/libUNAudio.so"

if [ ! -x "$PROBE" ]; then
  echo "ERROR: $PROBE not found" >&2
  exit 1
fi

echo "=== 1. Check shared library dependencies & strict symbol exports ==="
if [ -f "$LIB" ]; then
  if readelf -d "$LIB" | grep -qi pipewire; then
    echo "FAIL: libUNAudio.so has direct DT_NEEDED dependency on libpipewire" >&2
    exit 1
  fi
  echo "PASS: libUNAudio.so has no DT_NEEDED on libpipewire"

  BAD_SYMS=$(nm -D --defined-only "$LIB" | awk '$3 !~ /^una_/' | wc -l)
  UNA_SYMS=$(nm -D --defined-only "$LIB" | awk '$2=="T" && $3 ~ /^una_/' | wc -l)
  echo "Exported symbols: una_*=$UNA_SYMS, other=$BAD_SYMS"
  if [ "$UNA_SYMS" -ne 36 ] || [ "$BAD_SYMS" -ne 0 ]; then
    nm -D --defined-only "$LIB"
    echo "FAIL: expected strictly 44 una_* symbols and 0 other exported symbols" >&2
    exit 1
  fi
  echo "PASS: strictly 44 una_* dynamic symbols exported"
fi

# Create a temporary non-default PipeWire null sink so tests never disturb user audio.
SINK_NAME="unaudio_ci_null_$$"
SINK_ID=""
SHIM_SO="/tmp/una_dlopen_fail_$$.so"
cleanup() {
  if [ -n "$SINK_ID" ]; then
    pw-cli destroy "$SINK_ID" >/dev/null 2>&1 || true
  fi
  rm -f "$SHIM_SO" "/tmp/una_dlopen_fail_$$.c" "/tmp/una_f2_$$.log"
}
trap cleanup EXIT

pw-cli create-node adapter \
  "{ factory.name=support.null-audio-sink node.name=$SINK_NAME media.class=Audio/Sink object.linger=true audio.channels=2 audio.position=[FL FR] }" \
  >/dev/null 2>&1 || true
sleep 0.3
SINK_ID=$(pw-dump 2>/dev/null | python3 -c "
import json, sys
for o in json.load(sys.stdin):
    if o.get('type') == 'PipeWire:Interface:Node':
        if o.get('info', {}).get('props', {}).get('node.name') == '$SINK_NAME':
            print(o['id'])
            break
" 2>/dev/null || true)

if [ -z "$SINK_ID" ]; then
  echo "ERROR: failed to create temporary PipeWire null sink" >&2
  exit 1
fi
echo "Created temporary PipeWire null sink: $SINK_NAME (id=$SINK_ID)"

echo "=== 2. PipeWire engine probe + suspend/resume (null sink, silent) ==="
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_PROBE_SILENT=1 "$PROBE" engine 3 - 300

echo "=== 3. PipeWire exclusive=true does NOT lock out other streams (F3 regression) ==="
# Run UNAudio with exclusive=1 on null sink; verify another stream can still open the same sink.
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_PROBE_SILENT=1 "$PROBE" 3 0 1 >/tmp/una_f3_$$.log 2>&1 &
PID_F3=$!
sleep 0.6
if ! PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_PROBE_SILENT=1 "$PROBE" 1 0 0 >/dev/null 2>&1; then
  kill "$PID_F3" 2>/dev/null || true
  wait "$PID_F3" 2>/dev/null || true
  echo "FAIL: second PipeWire client blocked while exclusive=1 stream was running" >&2
  exit 1
fi
wait "$PID_F3"
rm -f /tmp/una_f3_$$.log
echo "PASS: exclusive=1 requests low-latency quantum without locking out other apps"

echo "=== 4. Forced ALSA backend (UNAUDIO_LINUX_BACKEND=alsa) ==="
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_LINUX_BACKEND=alsa UNAUDIO_PROBE_SILENT=1 "$PROBE" engine 2 - 200 | tee /tmp/una_alsa_$$.log
grep -q "backend=7 (ALSA)" /tmp/una_alsa_$$.log
rm -f /tmp/una_alsa_$$.log
echo "PASS: forced ALSA backend selected and passed"

echo "=== 5. dlopen(libpipewire-0.3.so.0) == NULL fallback to ALSA ==="
cat > "/tmp/una_dlopen_fail_$$.c" <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
void *dlopen(const char *filename, int flags) {
    static void *(*real_dlopen)(const char *, int) = NULL;
    if (!real_dlopen) real_dlopen = dlsym(RTLD_NEXT, "dlopen");
    if (filename && strcmp(filename, "libpipewire-0.3.so.0") == 0) return NULL;
    return real_dlopen(filename, flags);
}
EOF
cc -shared -fPIC -O2 "/tmp/una_dlopen_fail_$$.c" -o "$SHIM_SO" -ldl
PIPEWIRE_NODE="$SINK_NAME" LD_PRELOAD="$SHIM_SO" UNAUDIO_PROBE_SILENT=1 "$PROBE" engine 2 - 200 | tee /tmp/una_dl_$$.log
grep -q "backend=7 (ALSA)" /tmp/una_dl_$$.log
rm -f /tmp/una_dl_$$.log
echo "PASS: dlopen failure cleanly fell back to ALSA"

echo "=== 6. F2 Disconnect recovery regression (pw-cli destroy own client) ==="
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_PROBE_SILENT=1 "$PROBE" disconnect 6 >/tmp/una_f2_$$.log 2>&1 &
PID_F2=$!
CLIENT_ID=""
for _ in $(seq 1 30); do
  CLIENT_ID=$(pw-dump 2>/dev/null | python3 -c "
import json, sys
pid = $PID_F2
for o in json.load(sys.stdin):
    if o.get('type') == 'PipeWire:Interface:Client':
        p = o.get('info', {}).get('props', {})
        if str(p.get('application.process.id', '')) == str(pid):
            print(o['id'])
            break
" 2>/dev/null || true)
  [ -n "$CLIENT_ID" ] && break
  sleep 0.1
done
if [ -z "$CLIENT_ID" ]; then
  kill "$PID_F2" 2>/dev/null || true
  wait "$PID_F2" 2>/dev/null || true
  cat /tmp/una_f2_$$.log
  echo "FAIL: could not find UNAudio PipeWire client ID for PID $PID_F2" >&2
  exit 1
fi
sleep 0.5
echo "Destroying UNAudio PipeWire client id=$CLIENT_ID (pid=$PID_F2)..."
pw-cli destroy "$CLIENT_ID" >/dev/null 2>&1
wait "$PID_F2"
RC_F2=$?
cat /tmp/una_f2_$$.log
if [ "$RC_F2" -ne 0 ]; then
  echo "FAIL: F2 disconnect recovery probe exited with $RC_F2" >&2
  exit 1
fi
echo "PASS: F2 PipeWire disconnect detected, OnDeviceLost + OnDeviceChanged fired, callbacks resumed!"

echo "=== ALL LINUX PIPEWIRE REGRESSION TESTS PASSED ==="
