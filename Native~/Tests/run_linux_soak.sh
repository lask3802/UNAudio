#!/usr/bin/env bash
# Reproducible Linux PipeWire 30-minute loaded soak runner with real per-PID RSS & pw-top monitoring.
# Routes silent output (UNAUDIO_PROBE_SILENT=1, master_volume=0) to a pinned PipeWire sink so it
# never disturbs desktop audio or inherits another client's graph switch.
#
# Usage:
#   Native~/Tests/run_linux_soak.sh <build_dir> <fixtures_dir> [seconds=1800] [pipewire_node] [cpu_workers=4]
set -euo pipefail

BUILD_DIR="${1:?Usage: $0 <build_dir> <fixtures_dir> [seconds=1800] [pipewire_node] [cpu_workers=4]}"
FIXTURES="${2:?Usage: $0 <build_dir> <fixtures_dir> [seconds=1800] [pipewire_node] [cpu_workers=4]}"
SECONDS_DUR="${3:-1800}"
SINK="${4:-alsa_output.pci-0000_0d_00.4.analog-stereo}"
CPU_WORKERS="${5:-4}"
PROBE="$BUILD_DIR/una_device_probe"

if [ ! -x "$PROBE" ]; then
  echo "ERROR: $PROBE not found" >&2
  exit 1
fi
if [ ! -d "$FIXTURES" ]; then
  echo "ERROR: fixtures directory '$FIXTURES' not found (run Native~/Tests/gen_bench_fixtures.sh)" >&2
  exit 1
fi

WORKERS=()
MON_PID=""
cleanup() {
  [ -n "$MON_PID" ] && kill "$MON_PID" 2>/dev/null || true
  for w in "${WORKERS[@]}"; do
    kill "$w" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup EXIT INT TERM

echo "=== LINUX LOADED SOAK START $(date -Iseconds) ==="
echo "Pinned PIPEWIRE_NODE=$SINK"
echo "Duration=${SECONDS_DUR}s, Voices=32+BGM+SFX, CPU_WORKERS=${CPU_WORKERS} x nice -n 10 sha256"
echo "Default sink at start: $(pactl get-default-sink 2>/dev/null || true)"
echo "ulimit -r: $(ulimit -r)"
echo "Loadavg at start: $(cat /proc/loadavg)"
echo "--- Initial pw-top ---"
pw-top -b -n 2 2>/dev/null | awk '/^S[[:space:]]+ID/{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}'

for _ in $(seq 1 "$CPU_WORKERS"); do
  nice -n 10 bash -c 'while :; do head -c 1048576 /dev/zero | sha256sum >/dev/null; done' &
  WORKERS+=($!)
done

PIPEWIRE_NODE="$SINK" UNAUDIO_PROBE_SILENT=1 UNAUDIO_PROBE_VOICES=32 \
  "$PROBE" field "$SECONDS_DUR" "$FIXTURES" 0 0 &
PROBE_PID=$!

(
  sleep 2
  T=2
  if kill -0 "$PROBE_PID" 2>/dev/null; then
    THR=$(ps -L -o tid=,cls=,ni=,pri=,comm= -p "$PROBE_PID" 2>/dev/null | tr '\n' ';')
    echo "SOAK_THREADS pid=$PROBE_PID $THR"
  fi
  INTERVAL=60
  if [ "$SECONDS_DUR" -lt 120 ]; then INTERVAL=5; fi
  while kill -0 "$PROBE_PID" 2>/dev/null; do
    if [ -r "/proc/$PROBE_PID/status" ]; then
      RSS=$(awk '/^VmRSS:/{print $2}' "/proc/$PROBE_PID/status" 2>/dev/null || echo "-1")
      ANON=$(awk '/^RssAnon:/{print $2}' "/proc/$PROBE_PID/status" 2>/dev/null || echo "-1")
      HWM=$(awk '/^VmHWM:/{print $2}' "/proc/$PROBE_PID/status" 2>/dev/null || echo "-1")
      COMM=$(cat "/proc/$PROBE_PID/comm" 2>/dev/null || echo "unknown")
      LA=$(cat /proc/loadavg)
      DS=$(pactl get-default-sink 2>/dev/null || echo "unknown")
      echo "SOAK_SYS pid=$PROBE_PID comm=$COMM t=${T}s VmRSS=${RSS} kB RssAnon=${ANON} kB VmHWM=${HWM} kB loadavg=${LA} default_sink=${DS}"
    fi
    if [ $((T % 120)) -lt "$INTERVAL" ] || [ "$T" -le 10 ]; then
      PW_SNAP=$(pw-top -b -n 2 2>/dev/null | awk '/^S[[:space:]]+ID/{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}' | grep -E "pci-0000_0d_00|G535|UNAudio|FreeRDP" | tr '\n' '|')
      echo "SOAK_PWTOP t=${T}s ${PW_SNAP}"
    fi
    sleep "$INTERVAL"
    T=$((T + INTERVAL))
  done
) &
MON_PID=$!

PROBE_RC=0
wait "$PROBE_PID" || PROBE_RC=$?
kill "$MON_PID" 2>/dev/null || true
wait "$MON_PID" 2>/dev/null || true
echo "SOAK_PROBE_EXIT=$PROBE_RC"
echo "Default sink at end: $(pactl get-default-sink 2>/dev/null || true)"
echo "=== LINUX LOADED SOAK END $(date -Iseconds) exit=$PROBE_RC ==="
exit "$PROBE_RC"
