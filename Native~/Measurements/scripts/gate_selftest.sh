#!/bin/sh
# Checks what gate_android.sh and gate_ios.sh do with the answers of adb, xcodebuild, plutil
# and devicectl, without a device: stand-ins for those tools are put first in PATH and made to
# behave as a missing device, a run that never finishes, a player that stops on an exception,
# a result that is not whole, a failed build, an app whose removal leaves its data, and a
# finished run. A result of an earlier run is always lying on the stand-in device, and must
# never come back as this run's.
#   sh gate_selftest.sh <scratch dir>
# After the cases it changes the scripts one check at a time ("mutants") and expects the cases
# to notice each: a case that passes for the wrong reason shows up there.
# Says nothing about the real tools' options, or about the player on a phone.
set -u
T="${1:?usage: gate_selftest.sh <scratch dir>}"
. "$(dirname "$0")/log_header.sh"
log_header "gate_selftest.sh <scratch>"
S="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$T" && T="$(cd "$T" && pwd)" || exit 1
rm -rf "$T/gate_selftest"
T="$T/gate_selftest"
mkdir -p "$T/bin" "$T/state" "$T/out" "$T/mutants"
: > "$T/gate.apk"

cat > "$T/bin/adb" <<'EOF'
#!/bin/sh
# GATE_FAKE: nodevice twodevices logcatfails startfails neverdone aborted donelogonly filewithoutdone done
gate() { for l in "$@"; do echo "11-28 01:00:00.000 I Unity   : [gate] $l"; done; }
case "$*" in
  start-server) exit 0;;
  get-state) case "$GATE_FAKE" in nodevice) echo "error: no devices/emulators found" >&2; exit 1;; twodevices) echo "error: more than one device/emulator" >&2; exit 1;; *) echo device;; esac;;
  "uninstall com.unaudio.gate") [ "$GATE_FAKE" = uninstallfails ] || rm -f "$GATE_STATE/app_gate.txt"; exit 0;;
  "logcat -c") [ "$GATE_FAKE" = logcatfails ] && exit 1; exit 0;;
  "shell monkey"*) [ "$GATE_FAKE" = startfails ] && exit 1
     case "$GATE_FAKE" in
       done) printf '%s\r\n' "build commit=NEW" "unity=selftest" "file name=no_extension open=error message=deflated" "gate=done" > "$GATE_STATE/app_gate.txt";;
       aborted) printf '%s\r\n' "build commit=NEW" "gate=aborted exception=Boom" > "$GATE_STATE/app_gate.txt";;
       filewithoutdone) printf '%s\r\n' "build commit=NEW" "unity=selftest" > "$GATE_STATE/app_gate.txt";;
     esac; exit 0;;
  "logcat -d -s Unity") case "$GATE_FAKE" in
       done|filewithoutdone) gate "build commit=NEW" "unity=selftest" "gate=done";;
       donelogonly) gate "unity=selftest" "gate=done";;
       aborted) gate "build commit=NEW" "gate=aborted exception=Boom";;
       neverdone) gate "build commit=NEW";;
     esac; exit 0;;
  "shell run-as com.unaudio.gate cat files/gate.txt") [ "$GATE_FAKE" != donelogonly ] && [ -f "$GATE_STATE/app_gate.txt" ] && { cat "$GATE_STATE/app_gate.txt"; exit 0; }; exit 1;;
  shell\ cat*) exit 1;;
  shell\ getprop*|shell\ getconf*) echo fake;;
  *) exit 0;;
esac
EOF
cat > "$T/bin/xcodebuild" <<'EOF'
#!/bin/sh
[ "$GATE_FAKE" = buildfails ] && { echo "error: signing"; exit 65; }
mkdir -p build/Build/Products/Release-iphoneos/UNAudioGate.app
exit 0
EOF
cat > "$T/bin/plutil" <<'EOF'
#!/bin/sh
echo com.unaudio.gate
EOF
cat > "$T/bin/xcrun" <<'EOF'
#!/bin/sh
# xcrun devicectl device <uninstall app|install app|process launch|copy from> ...
# GATE_FAKE: buildfails installfails launchfails neverdone partial aborted oldplayer done
case "$*" in
  *"uninstall app"*) [ "$GATE_FAKE" = uninstallfails ] || rm -f "$GATE_STATE/ios_gate.txt"; exit 0;;
  *"install app"*) [ "$GATE_FAKE" = installfails ] && exit 1; exit 0;;
  *"process launch"*) [ "$GATE_FAKE" = launchfails ] && exit 1
     case "$GATE_FAKE" in
       done|relativeout|buildfails) printf '%s\n' "build commit=NEW" "unity=selftest" "gate=done" > "$GATE_STATE/ios_gate.txt";;
       oldplayer) printf '%s\n' "unity=selftest" "gate=done" > "$GATE_STATE/ios_gate.txt";;
       aborted) printf '%s\n' "build commit=NEW" "gate=aborted exception=Boom" > "$GATE_STATE/ios_gate.txt";;
       partial) printf '%s\n' "build commit=NEW" "unity=selftest" > "$GATE_STATE/ios_gate.txt";;
     esac; exit 0;;
  *"copy from"*) [ -f "$GATE_STATE/ios_gate.txt" ] || exit 1
     while [ $# -gt 1 ]; do [ "$1" = --destination ] && dest="$2"; shift; done
     cp "$GATE_STATE/ios_gate.txt" "$dest";;
  *) exit 0;;
esac
EOF
chmod +x "$T/bin/adb" "$T/bin/xcodebuild" "$T/bin/plutil" "$T/bin/xcrun"

quiet=0
failures=0
check() {  # <android|ios> <script> <fake behaviour> <expected exit> <whole result expected: yes|no> <text its last message must hold>
    out="$T/out/$1.$3.txt"
    rm -rf "$T/proj"; mkdir -p "$T/proj/build/Build/Products/Release-iphoneos/Old.app"
    # what an earlier run left on the device
    printf '%s\n' "build commit=OLD" "unity=selftest" "gate=done" > "$T/state/app_gate.txt"
    cp "$T/state/app_gate.txt" "$T/state/ios_gate.txt"
    rm -f "$out"
    if [ "$1" = android ]; then
        PATH="$T/bin:$PATH" GATE_STATE="$T/state" GATE_FAKE="$3" GATE_WAIT_S=2 GATE_POLL_S=1 sh "$2" "$T/gate.apk" "$out" > "$T/out/stdout.txt" 2> "$T/out/stderr.txt"
    elif [ "$3" = relativeout ]; then
        # an <out file> given relative to where the script is called from
        rm -rf "$T/cwd"; mkdir -p "$T/cwd"; out="$T/cwd/result.txt"
        ( cd "$T/cwd" && PATH="$T/bin:$PATH" GATE_STATE="$T/state" GATE_FAKE="$3" GATE_WAIT_S=2 GATE_POLL_S=1 sh "$2" "$T/proj" TEAM000000 phone result.txt ) > "$T/out/stdout.txt" 2> "$T/out/stderr.txt"
    else
        PATH="$T/bin:$PATH" GATE_STATE="$T/state" GATE_FAKE="$3" GATE_WAIT_S=2 GATE_POLL_S=1 sh "$2" "$T/proj" TEAM000000 phone "$out" > "$T/out/stdout.txt" 2> "$T/out/stderr.txt"
    fi
    rc=$?
    whole=no
    [ -f "$out" ] && grep -v "^#" "$out" | head -1 | grep -q "^build commit=NEW$" && [ "$(tail -1 "$out")" = "gate=done" ] && whole=yes
    old=no; [ -f "$out" ] && grep -q "commit=OLD" "$out" && old=yes
    cr=no; [ -f "$out" ] && grep -q "$(printf '\r')" "$out" && cr=yes
    said="$(cat "$T/out/stderr.txt" "$T/out/stdout.txt" | tr '\n' ' ')"
    verdict=PASS
    [ "$rc" = "$4" ] && [ "$whole" = "$5" ] && [ "$old" = no ] && [ "$cr" = no ] || verdict=FAIL
    case "$said" in *"$6"*) ;; *) verdict=FAIL;; esac
    [ "$verdict" = PASS ] || failures=$((failures + 1))
    [ "$quiet" = 1 ] || echo "$verdict gate_$1.sh when=$3 exit=$rc (expected $4) whole_result_of_this_run=$whole (expected $5) earlier_result_returned=$old said_holds=\"$6\""
}
suite() {  # <gate_android.sh> <gate_ios.sh>
    failures=0
    check android "$1" nodevice 1 no "no devices/emulators found"
    check android "$1" twodevices 1 no "more than one device"
    check android "$1" logcatfails 1 no "could not clear the device log"
    check android "$1" startfails 1 no "could not start"
    check android "$1" uninstallfails 1 no "an earlier result is still on the device"
    check android "$1" neverdone 1 no "did not finish"
    check android "$1" aborted 1 no "the player stopped: gate=aborted exception=Boom"
    check android "$1" donelogonly 1 no "not whole"
    check android "$1" filewithoutdone 1 no "did not finish"
    check android "$1" done 0 yes "1 lines report an error"
    check ios "$2" buildfails 1 no "xcodebuild failed"
    check ios "$2" installfails 1 no "install failed"
    check ios "$2" launchfails 1 no "launch failed"
    check ios "$2" uninstallfails 1 no "an earlier result is still on the device"
    check ios "$2" neverdone 1 no "did not finish"
    check ios "$2" partial 1 no "did not finish"
    check ios "$2" aborted 1 no "the player stopped: gate=aborted exception=Boom"
    check ios "$2" oldplayer 1 no "not whole"
    check ios "$2" done 0 yes "ok: "
    check ios "$2" relativeout 0 yes "ok: "
}
suite "$S/gate_android.sh" "$S/gate_ios.sh"
echo "failures=$failures"
result=$failures

# Mutants: one check removed from a copy of a script; the cases above must notice.
quiet=1
missed=0
mutant() {  # <name> <android|ios> <sed expression>
    cp "$S/gate_android.sh" "$T/mutants/gate_android.sh"; cp "$S/gate_ios.sh" "$T/mutants/gate_ios.sh"; cp "$S/log_header.sh" "$T/mutants/"
    sed "$3" "$S/gate_$2.sh" > "$T/mutants/gate_$2.sh"
    if cmp -s "$S/gate_$2.sh" "$T/mutants/gate_$2.sh"; then echo "mutant=$1 NOT APPLIED (the script has changed)"; missed=$((missed + 1)); return; fi
    suite "$T/mutants/gate_android.sh" "$T/mutants/gate_ios.sh"
    if [ "$failures" -gt 0 ]; then echo "mutant=$1 noticed_by_cases=$failures"; else echo "mutant=$1 NOT NOTICED"; missed=$((missed + 1)); fi
}
mutant android_no_device_check android '/adb get-state/d; /"\$state" = device/d'
mutant android_keeps_earlier_data android '/^adb uninstall "\$PKG" >\/dev\/null 2>&1/d; /^if fetch; then rm -f/d'
mutant android_trusts_the_uninstall android '/^if fetch; then rm -f/d'
mutant android_log_not_cleared_check android 's/^adb logcat -c || .*/adb logcat -c/'
mutant android_start_not_checked android '/shell monkey/s/ || {.*$//'
mutant android_ignores_the_last_line android 's/\[ "\$ended" != "gate=done" \] ||/false ||/'
mutant android_ignores_the_first_line android 's/ || \[ "\${first#build }" = "\$first" \]; then/; then/'
mutant android_keeps_carriage_returns android "s/tr -d '.r' < \"\$OUT.tmp\"/cat \"\$OUT.tmp\"/"
mutant ios_build_not_checked ios 's/^if \[ \$? -ne 0 \]; then/if false; then/; /^rm -rf build\/Build\/Products/d'
mutant ios_keeps_earlier_data ios '/device uninstall app/d; /^if fetch; then rm -f/d'
mutant ios_trusts_the_uninstall ios '/^if fetch; then rm -f/d'
mutant ios_out_file_relative_to_the_project ios '/^case "\$OUT" in/d'
mutant ios_install_not_checked ios '/device install app/s/ || {.*$//'
mutant ios_launch_not_checked ios '/device process launch/s/ || {.*$//'
mutant ios_ignores_the_last_line ios 's/\[ "\$ended" != "gate=done" \] ||/false ||/'
mutant ios_ignores_the_first_line ios 's/ || \[ "\${first#build }" = "\$first" \]; then/; then/'
echo "mutants_not_noticed=$missed"
[ "$result" = 0 ] && [ "$missed" = 0 ]
