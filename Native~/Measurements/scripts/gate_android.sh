#!/bin/sh
# Runs the device gate player (unity/DeviceGate.cs, built by FixtureBuilder.BuildGate
# -gateTarget Android) on the Android device adb sees, and fetches its result.
#   sh gate_android.sh <gate.apk> <out file>
# The app shows a blank screen for about a minute and plays nothing audible (volume 0).
set -u
APK="$1"; OUT="$2"; PKG=com.unaudio.gate
. "$(dirname "$0")/log_header.sh"
adb get-state >/dev/null 2>&1 || { echo "no device: adb devices shows nothing" >&2; exit 1; }
adb install -r "$APK" >/dev/null || exit 1
adb logcat -c
adb shell am start -n "$PKG/com.unity3d.player.UnityPlayerGameActivity" >/dev/null 2>&1 || adb shell monkey -p "$PKG" 1 >/dev/null 2>&1
i=0
while [ $i -lt 180 ]; do
    adb logcat -d -s Unity 2>/dev/null | grep -q "\[gate\] gate=done" && break
    sleep 2; i=$((i + 1))
done
{
    log_header "gate_android.sh <gate.apk> <this file>"
    echo "# device=$(adb shell getprop ro.product.model | tr -d '\r') android=$(adb shell getprop ro.build.version.release | tr -d '\r') abi=$(adb shell getprop ro.product.cpu.abi | tr -d '\r')"
    adb shell "run-as $PKG cat files/gate.txt" 2>/dev/null || adb shell cat "/sdcard/Android/data/$PKG/files/gate.txt" 2>/dev/null || adb logcat -d -s Unity | sed -n 's/.*\[gate\] //p'
} > "$OUT"
adb shell am force-stop "$PKG"
adb uninstall "$PKG" >/dev/null
grep -c "" "$OUT"
