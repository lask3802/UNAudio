#!/bin/sh
# Runs the device gate player (unity/DeviceGate.cs, built by FixtureBuilder.BuildGate
# -gateTarget Android) on the Android device adb sees, and fetches its result.
#   sh gate_android.sh <gate.apk> <out file>
# The app shows a blank screen for about a minute and plays nothing audible (volume 0).
# Not yet run on a device: if it stops early, the lines it printed and 'adb logcat -d -s Unity'
# say where.
set -u
APK="$1"; OUT="$2"; PKG=com.unaudio.gate
. "$(dirname "$0")/log_header.sh"
adb get-state >/dev/null 2>&1 || { echo "no device: adb devices shows nothing" >&2; exit 1; }
adb install -r "$APK" >/dev/null || exit 1
adb logcat -c
# Start whatever activity the APK declares as its launcher.
adb shell monkey -p "$PKG" -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1 || { echo "could not start $PKG" >&2; exit 1; }
i=0
done=0
while [ $i -lt 180 ]; do
    if adb logcat -d -s Unity 2>/dev/null | grep -q "\[gate\] gate=done"; then done=1; break; fi
    sleep 2; i=$((i + 1))
done
[ $done = 1 ] || echo "the run did not report gate=done within 6 minutes; what the log has so far is kept" >&2
{
    log_header "gate_android.sh <gate.apk> <this file>"
    echo "# device=$(adb shell getprop ro.product.model | tr -d '\r') android=$(adb shell getprop ro.build.version.release | tr -d '\r') abi=$(adb shell getprop ro.product.cpu.abi | tr -d '\r')"
    adb shell "run-as $PKG cat files/gate.txt" 2>/dev/null || adb shell cat "/sdcard/Android/data/$PKG/files/gate.txt" 2>/dev/null || adb logcat -d -s Unity | sed -n 's/.*\[gate\] //p'
} > "$OUT"
adb shell am force-stop "$PKG"
adb uninstall "$PKG" >/dev/null
grep -c "" "$OUT"
