#!/bin/sh
# Runs the device gate player (unity/DeviceGate.cs, built by FixtureBuilder.BuildGate
# -gateTarget Android) on an Android device over adb, and fetches its result.
#   sh gate_android.sh <gate.apk> <out file>
# With more than one device attached, name one in ANDROID_SERIAL. GATE_WAIT_S (default 360)
# is how long to wait for the run to finish, GATE_POLL_S (default 2) how often to look.
# The app shows a blank screen for about a minute and plays nothing audible (volume 0).
# Exit status 0 only for a whole result of this run: its first line is the player's 'build'
# line and its last 'gate=done'. That means the run reached its end, not that every check
# passed. The summary printed at the end only finds lines that say 'error=' or 'failed' (a
# section that could not run). A check that ran and failed is a value in its own line: an
# 'init=' that is not Ok (a 'device init=' line is then all there is of the device section),
# loaded=False, frames_match=False, unity_had_clip_after_unaudio_load=True, 'vfs loaded=' or
# a 'file ... loaded=' below its number of clips, first_mix_ms=-1, starved or xruns above 0,
# an 'exception_logged=' line, and 'device way=' lines that are missing altogether. Neither
# the exit status nor the summary reports those: the result has to be read (unity/README.md
# says how). When the result is not whole, what was fetched is still written to <out file>;
# for a run that did not finish, do it again and read 'adb logcat -d -s Unity' while the app
# is still installed.
# Run on a Pixel 7a (Native~/Measurements/logs/pixel7a/gate.txt); what it does with adb's
# answers is checked by gate_selftest.sh.
set -u
[ $# -eq 2 ] || { echo "usage: gate_android.sh <gate.apk> <out file>" >&2; exit 2; }
APK="$1"; OUT="$2"; PKG=com.unaudio.gate; WAIT="${GATE_WAIT_S:-360}"; POLL="${GATE_POLL_S:-2}"
case "$POLL" in ""|0|*[!0-9]*) POLL=2;; esac
. "$(dirname "$0")/log_header.sh"
rm -f "$OUT"
adb start-server >/dev/null 2>&1   # so that its start-up messages are not taken for an answer
state=$(adb get-state 2>/dev/null) || { echo "adb sees no usable device: $(adb get-state 2>&1 | tail -1)" >&2; echo "(with more than one attached, set ANDROID_SERIAL)" >&2; exit 1; }
[ "$state" = device ] || { echo "adb: the device is '$state', not ready" >&2; exit 1; }
adb uninstall "$PKG" >/dev/null 2>&1   # an earlier run's data must not be taken for this one
adb install -r "$APK" >/dev/null || { echo "adb install failed" >&2; exit 1; }
adb logcat -c || { echo "could not clear the device log" >&2; exit 1; }
# The player writes its file whole when it has ended, so a file that can be read is the signal.
fetch() {
    adb shell "run-as $PKG cat files/gate.txt" > "$OUT.tmp" 2>/dev/null && { from=app_files; return 0; }
    adb shell cat "/sdcard/Android/data/$PKG/files/gate.txt" > "$OUT.tmp" 2>/dev/null && { from=external_files; return 0; }
    return 1
}
# Nothing may be there before the app has run: a result now is an earlier run's.
if fetch; then rm -f "$OUT.tmp"; echo "an earlier result is still on the device (removing $PKG did not remove its data)" >&2; exit 1; fi
# Start whatever activity the APK declares as its launcher.
adb shell monkey -p "$PKG" -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1 || { echo "could not start $PKG" >&2; exit 1; }
waited=0
from=""
while [ "$waited" -lt "$WAIT" ]; do
    fetch && break
    # the log has the last line but the file cannot be read: go on to the log lines below
    adb logcat -d -s Unity 2>/dev/null | grep -q "\[gate\] gate=" && { fetch; break; }
    sleep "$POLL"; waited=$((waited + POLL))
done
if [ -z "$from" ]; then
    # Without the file, the log lines; they are only accepted below when none was dropped from the start.
    adb logcat -d -s Unity 2>/dev/null | sed -n 's/.*\[gate\] //p' > "$OUT.tmp"; from=logcat
fi
{
    log_header "gate_android.sh <gate.apk> <this file>"
    echo "# the commit above is this script's checkout; the player's own commit and native libraries are in its 'build' line"
    echo "# apk_sha256=$( (sha256sum "$APK" 2>/dev/null || shasum -a 256 "$APK") | cut -d' ' -f1)"
    echo "# device=$(adb shell getprop ro.product.model | tr -d '\r') android=$(adb shell getprop ro.build.version.release | tr -d '\r') abi=$(adb shell getprop ro.product.cpu.abi | tr -d '\r') page_size=$(adb shell getconf PAGE_SIZE 2>/dev/null | tr -d '\r')"
    echo "# result_from=$from"
    tr -d '\r' < "$OUT.tmp"
} > "$OUT"
rm -f "$OUT.tmp"
adb shell am force-stop "$PKG"
adb uninstall "$PKG" >/dev/null
first=$(grep -v "^#" "$OUT" | head -1)
ended=$(tail -1 "$OUT" | sed -n 's/^\(gate=[a-z]*\).*/\1/p')
if [ "$ended" != "gate=done" ] || [ "${first#build }" = "$first" ]; then
    case "$ended" in
        "") echo "the run did not finish (no last line within $WAIT s); $OUT holds what there was" >&2;;
        gate=done) echo "the run finished but its result is not whole (first line '$(echo "$first" | cut -c1-40)'); $OUT holds what there was" >&2;;
        *) echo "the player stopped: $(tail -1 "$OUT" | cut -c1-200)" >&2;;
    esac
    exit 1
fi
echo "ok: $(grep -c "" "$OUT") lines in $OUT"
errors=$(grep -c -E " error=|=error| failed" "$OUT")
if [ "$errors" != 0 ]; then
    echo "$errors lines report an error (on Android 'file name=no_extension open=error' is expected: the APK stores that copy deflated):"
    grep -E " error=|=error| failed" "$OUT" | cut -c1-200
fi
