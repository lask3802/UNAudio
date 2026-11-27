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

# When running a TSan-instrumented build, suppress known races strictly inside
# uninstrumented third-party system ALSA/PipeWire-ALSA shared libraries so that
# UNAudio's own code is still checked with zero suppressions across all steps.
TSAN_SUPP=""
LSAN_SUPP=""
if ldd "$PROBE" 2>/dev/null | grep -q "libtsan"; then
  TSAN_SUPP="/tmp/una_tsan_supp_$$.txt"
  cat > "$TSAN_SUPP" <<'EOF'
race:^snd_pcm_area_copy$
deadlock:^snd_pcm_sw_params_current$
EOF
  export TSAN_OPTIONS="${TSAN_OPTIONS:+$TSAN_OPTIONS:}suppressions=$TSAN_SUPP"
  echo "TSan build detected: suppressing third-party libasound (snd_pcm_area_copy / snd_pcm_sw_params_current) only (0 UNAudio suppressions)"
fi
if ldd "$PROBE" 2>/dev/null | grep -q "libasan"; then
  LSAN_SUPP="/tmp/una_lsan_supp_$$.txt"
  cat > "$LSAN_SUPP" <<'EOF'
leak:_snd_pcm_pipewire_open
EOF
  export LSAN_OPTIONS="${LSAN_OPTIONS:+$LSAN_OPTIONS:}suppressions=$LSAN_SUPP"
  echo "ASan/LSan build detected: suppressing third-party libasound_module_pcm_pipewire (_snd_pcm_pipewire_open) only (0 UNAudio suppressions)"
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
    echo "FAIL: expected strictly 36 una_* symbols and 0 other exported symbols" >&2
    exit 1
  fi
  echo "PASS: strictly 36 una_* dynamic symbols exported"
fi

# Create a temporary non-default PipeWire null sink so tests never disturb user audio.
SINK_NAME="unaudio_ci_null_$$"
SINK_ID=""
SHIM_SO="/tmp/una_dlopen_fail_$$.so"
cleanup() {
  if [ -n "$SINK_ID" ]; then
    pw-cli destroy "$SINK_ID" >/dev/null 2>&1 || true
  fi
  rm -f "$SHIM_SO" "/tmp/una_dlopen_fail_$$.c" "/tmp/una_f2_$$.log" "/tmp/una_f3a_$$.log" \
        "/tmp/una_f3b_$$.log" "/tmp/una_n1_$$.log" "$TSAN_SUPP" "$LSAN_SUPP"
}
trap cleanup EXIT

find_client_id() {
  local pid="$1"
  local cid=""
  for _ in $(seq 1 40); do
    cid=$(pw-dump 2>/dev/null | python3 -c "
import json, sys
for o in json.load(sys.stdin):
    if o.get('type') == 'PipeWire:Interface:Client':
        p = o.get('info', {}).get('props', {})
        if str(p.get('application.process.id', '')) == '$pid':
            print(o['id'])
            break
" 2>/dev/null || true)
    if [ -n "$cid" ]; then
      echo "$cid"
      return 0
    fi
    sleep 0.1
  done
  return 1
}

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

echo "=== 3. PipeWire exclusive=true does NOT lock out other PipeWire streams (F3 regression) ==="
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_LINUX_BACKEND=pipewire UNAUDIO_PROBE_SILENT=1 "$PROBE" 3 0 1 >/tmp/una_f3a_$$.log 2>&1 &
PID_F3=$!
sleep 0.6
if ! PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_LINUX_BACKEND=pipewire UNAUDIO_PROBE_SILENT=1 "$PROBE" 1 0 0 >/tmp/una_f3b_$$.log 2>&1; then
  cat /tmp/una_f3b_$$.log || true
  kill "$PID_F3" 2>/dev/null || true
  wait "$PID_F3" 2>/dev/null || true
  echo "FAIL: second PipeWire client blocked while exclusive=1 stream was running" >&2
  exit 1
fi
wait "$PID_F3"
grep -q "backend=8 (PipeWire)" /tmp/una_f3a_$$.log
grep -q "backend=8 (PipeWire)" /tmp/una_f3b_$$.log
echo "PASS: exclusive=1 stays on PipeWire (backend=8) without locking out concurrent PipeWire clients"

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
PRELOAD_VAL="$SHIM_SO"
ASAN_SO=$(ldd "$PROBE" 2>/dev/null | awk '/libasan\.so/{print $3; exit}')
if [ -n "$ASAN_SO" ]; then
  PRELOAD_VAL="$ASAN_SO:$SHIM_SO"
fi
PIPEWIRE_NODE="$SINK_NAME" LD_PRELOAD="$PRELOAD_VAL" UNAUDIO_PROBE_SILENT=1 "$PROBE" engine 2 - 200 | tee /tmp/una_dl_$$.log
grep -q "backend=7 (ALSA)" /tmp/una_dl_$$.log
rm -f /tmp/una_dl_$$.log
echo "PASS: dlopen failure cleanly fell back to ALSA"

echo "=== 6. F2 Disconnect recovery while playing (pw-cli destroy own client) ==="
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_PROBE_SILENT=1 "$PROBE" disconnect 5 >/tmp/una_f2_$$.log 2>&1 &
PID_F2=$!
CLIENT_ID=$(find_client_id "$PID_F2") || {
  kill "$PID_F2" 2>/dev/null || true
  wait "$PID_F2" 2>/dev/null || true
  cat /tmp/una_f2_$$.log
  echo "FAIL: could not find UNAudio PipeWire client ID for PID $PID_F2" >&2
  exit 1
}
sleep 0.5
echo "Destroying active UNAudio PipeWire client id=$CLIENT_ID (pid=$PID_F2)..."
pw-cli destroy "$CLIENT_ID" >/dev/null 2>&1
RC_F2=0
wait "$PID_F2" || RC_F2=$?
cat /tmp/una_f2_$$.log
if [ "$RC_F2" -ne 0 ]; then
  echo "FAIL: F2 disconnect recovery probe exited with $RC_F2" >&2
  exit 1
fi
echo "PASS: F2 active PipeWire disconnect recovered!"

echo "=== 7. N1 Disconnect while suspended -> resume recovery regression ==="
PIPEWIRE_NODE="$SINK_NAME" UNAUDIO_PROBE_SILENT=1 "$PROBE" engine 2 - 2500 >/tmp/una_n1_$$.log 2>&1 &
PID_N1=$!
CLIENT_ID_N1=$(find_client_id "$PID_N1") || {
  kill "$PID_N1" 2>/dev/null || true
  wait "$PID_N1" 2>/dev/null || true
  cat /tmp/una_n1_$$.log
  echo "FAIL: could not find UNAudio PipeWire client ID for N1 PID $PID_N1" >&2
  exit 1
}
# Wait until probe actually prints "PASS suspend" so destroy is guaranteed to occur during the suspend window.
SUSP_SEEN=0
for _ in $(seq 1 160); do
  if grep -q "^PASS suspend$" /tmp/una_n1_$$.log 2>/dev/null; then
    SUSP_SEEN=1
    break
  fi
  sleep 0.05
done
if [ "$SUSP_SEEN" -ne 1 ]; then
  kill "$PID_N1" 2>/dev/null || true
  wait "$PID_N1" 2>/dev/null || true
  cat /tmp/una_n1_$$.log
  echo "FAIL: N1 probe never entered suspend window" >&2
  exit 1
fi
sleep 0.2
echo "Destroying suspended UNAudio PipeWire client id=$CLIENT_ID_N1 (pid=$PID_N1)..."
pw-cli destroy "$CLIENT_ID_N1" >/dev/null 2>&1
RC_N1=0
wait "$PID_N1" || RC_N1=$?
cat /tmp/una_n1_$$.log
if [ "$RC_N1" -ne 0 ]; then
  echo "FAIL: N1 suspend-disconnect resume probe exited with $RC_N1" >&2
  exit 1
fi
if ! awk '/^PASS suspend$/{s=1; next} s && /^EVENT UNA_EVENT_DEVICE_LOST$/{lost=1} END{exit !(s && lost)}' /tmp/una_n1_$$.log; then
  echo "FAIL: N1 did not observe EVENT UNA_EVENT_DEVICE_LOST after PASS suspend" >&2
  exit 1
fi
echo "PASS: N1 suspended PipeWire disconnect recovered cleanly on resume!"

echo "=== ALL 7 LINUX PIPEWIRE REGRESSION TESTS PASSED ==="
