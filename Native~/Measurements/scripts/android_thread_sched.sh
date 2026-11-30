#!/bin/sh
# Runs the gate player on the phone adb sees (ANDROID_SERIAL picks one of several) and, while it
# runs, lists the scheduling of every thread of the app a few times a second: toybox ps gives the
# policy, the real-time priority, the nice value and the processor a thread last ran on.
#   sh android_thread_sched.sh <gate.apk> <raw listing out> <gate result out>
# Condense the listing with thread_sched_summary.py. The header lines name the phone and the
# top frequency of each processor, which tells its small cores from its big ones.
# Each listing is a round trip over adb (a few a second at best), so a thread that lives for
# less than that may not be seen, and "last ran on" is a sample, not a trace.
HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -eq 3 ] || { echo "usage: android_thread_sched.sh <gate.apk> <raw listing out> <gate result out>" >&2; exit 2; }
APK="$1"; O="$2"; G="$3"; ID=com.unaudio.gate
{
  echo "# model=$(adb shell getprop ro.product.model | tr -d '\r') android=$(adb shell getprop ro.build.version.release | tr -d '\r') sdk=$(adb shell getprop ro.build.version.sdk | tr -d '\r')"
  for c in 0 1 2 3 4 5 6 7; do echo "# cpu$c max_khz=$(adb shell cat /sys/devices/system/cpu/cpu$c/cpufreq/cpuinfo_max_freq 2>/dev/null | tr -d '\r')"; done
} > "$O"
rm -f "$G.rc"
( sh "$HERE/gate_android.sh" "$APK" "$G" > "$G.console" 2>&1; echo $? > "$G.rc" ) &
i=0
while [ $i -lt 600 ] && [ ! -f "$G.rc" ]; do
  pid=$(adb shell pidof $ID 2>/dev/null | tr -d '\r')
  if [ -n "$pid" ]; then
    echo "sample=$i" >> "$O"
    adb shell "ps -T -p $pid -o TID,SCH,RTPRIO,NI,PRI,PSR,CMD" 2>&1 | tr -d '\r' >> "$O"
  fi
  i=$((i+1)); sleep 0.2
done
wait
rc=$(cat "$G.rc"); rm -f "$G.rc"
echo "gate_exit=$rc samples=$(grep -c '^sample=' "$O")"
exit "$rc"
