#!/bin/sh
# Checks what gate_android.sh, gate_ios.sh and gate_ios_find.py do with the answers of adb,
# launchctl, security, xcodebuild, plutil and devicectl, without a device: stand-ins for those
# tools are put first in PATH and made to behave as a missing device, a run that never
# finishes, a player that stops on an exception, a result that is not whole, a failed build, an
# app whose removal leaves its data, a locked phone, an app whose first start does nothing
# (its result may be fetched from a second start, and that is exit status 3, not a pass), a
# remote shell (where the script has to run itself in the session at the Mac's screen, pass on
# how that ended and leave no job behind), provisioning profiles that do not fit, and a
# finished run. A result of an earlier run is always lying on the stand-in device, and must
# never come back as this run's.
#   sh gate_selftest.sh <scratch dir>
# After the cases it changes the scripts one check at a time ("mutants") and expects the cases
# to notice each: a case that passes for the wrong reason shows up there.
# Says nothing about the real tools' options, or about the player on a phone. Needs python3.
# A case that waits longer than 25 s is stopped and counted as failed.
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
# Signs only in the session at the screen, only for the team it was told to expect, and asks
# the developer account for something exactly when the case expects it to.
[ "$GATE_FAKE" = buildfails ] && { echo "error: signing"; exit 65; }
[ "${GATE_SESSION:-Aqua}" = Aqua ] || { echo "error: errSecInternalComponent"; exit 65; }
asks=no; team=""
for a in "$@"; do
    [ "$a" = -allowProvisioningUpdates ] && asks=yes
    case "$a" in DEVELOPMENT_TEAM=*) team="${a#DEVELOPMENT_TEAM=}";; esac
done
want="${GATE_EXPECT_ASKS:-no}"   # told by the case, not read from what the script under test exports
[ "$asks" = "$want" ] || { echo "error: stand-in: asks the developer account=$asks, expected $want"; exit 65; }
[ "$team" = "$GATE_EXPECT_TEAM" ] || { echo "error: stand-in: team '$team'"; exit 65; }
mkdir -p build/Build/Products/Release-iphoneos/UNAudioGate.app
exit 0
EOF
cat > "$T/bin/plutil" <<'EOF'
#!/bin/sh
echo com.unaudio.gate
EOF
cat > "$T/bin/xcrun" <<'EOF'
#!/bin/sh
# xcrun devicectl list devices | device <info lockState|uninstall app|install app|process launch|copy from> ...
# GATE_FAKE: buildfails installfails launchfails locked neverdone partial aborted oldplayer stalls_once done_late done
# GATE_DEVICES: one none two unpaired unavailable
device=""; json=""; dest=""; prev=""
for a in "$@"; do
    case "$prev" in --device) device="$a";; --json-output) json="$a";; --destination) dest="$a";; esac
    prev="$a"
done
phone() { printf '{"identifier":"%s","hardwareProperties":{"productType":"iPhone12,1","udid":"%s"},"deviceProperties":{"name":"%s"},"connectionProperties":{"pairingState":"%s","tunnelState":"%s"}}' "$1" "$2" "$3" "$4" "${5:-disconnected}"; }
case "$*" in
  *"list devices"*)
     tablet='{"identifier":"ID-FAKE-9","hardwareProperties":{"productType":"iPad7,5","udid":"UDID-FAKE-9"},"deviceProperties":{"name":"fake tablet"},"connectionProperties":{"pairingState":"paired"}}'
     case "${GATE_DEVICES:-one}" in
       one) list="$tablet,$(phone ID-FAKE-1 UDID-FAKE-1 "fake phone" paired)";;
       two) list="$(phone ID-FAKE-1 UDID-FAKE-1 "fake phone" paired),$(phone ID-FAKE-2 UDID-FAKE-2 "other phone" paired)";;
       unpaired) list="$(phone ID-FAKE-1 UDID-FAKE-1 "fake phone" unpaired)";;
       unavailable) list="$(phone ID-FAKE-1 UDID-FAKE-1 "fake phone" paired unavailable)";;
       *) list="$tablet";;
     esac
     printf '{"result":{"devices":[%s]}}\n' "$list" > "$json"; exit 0;;
  *"info lockState"*) [ "$GATE_FAKE" = locked ] && v=true || v=false
     printf '{\n  "result" : {\n    "passcodeRequired" : %s,\n    "unlockedSinceBoot" : true\n  }\n}\n' "$v" > "$json"; exit 0;;
esac
[ "$device" = "$GATE_EXPECT_DEVICE" ] || { echo "stand-in: device '$device'" >&2; exit 1; }
case "$*" in
  *"uninstall app"*) [ "$GATE_FAKE" = uninstallfails ] || rm -f "$GATE_STATE/ios_gate.txt"; exit 0;;
  *"install app"*) [ "$GATE_FAKE" = installfails ] && exit 1; exit 0;;
  *"process launch"*) case "$GATE_FAKE" in launchfails|locked) exit 1;; esac
     echo launch >> "$GATE_STATE/launches"
     # stalls_once: the first start does nothing; started again (the first one terminated), it runs
     if [ "$GATE_FAKE" = stalls_once ]; then case "$*" in *--terminate-existing*) GATE_FAKE=done;; esac; fi
     case "$GATE_FAKE" in
       done|buildfails) printf '%s\n' "build commit=NEW" "unity=selftest" "gate=done" > "$GATE_STATE/ios_gate.txt";;
       done_late) ( sleep 2; printf '%s\n' "build commit=NEW" "unity=selftest" "gate=done" > "$GATE_STATE/ios_gate.txt" ) > /dev/null 2>&1 &;;
       oldplayer) printf '%s\n' "unity=selftest" "gate=done" > "$GATE_STATE/ios_gate.txt";;
       aborted) printf '%s\n' "build commit=NEW" "gate=aborted exception=Boom" > "$GATE_STATE/ios_gate.txt";;
       partial) printf '%s\n' "build commit=NEW" "unity=selftest" > "$GATE_STATE/ios_gate.txt";;
     esac; exit 0;;
  *"copy from"*) [ -f "$GATE_STATE/ios_gate.txt" ] || exit 1
     cp "$GATE_STATE/ios_gate.txt" "$dest";;
  *) exit 0;;
esac
EOF
cat > "$T/bin/launchctl" <<'EOF'
#!/bin/sh
# managername | print gui/<uid>[/<label>] | bootstrap gui/<uid> <plist> | bootout gui/<uid>/<label>
# GATE_SESSION: Aqua (the session at the screen) or Background (a remote shell)
# GATE_FAKE: remote_nosession remote_bootstrapfails remote_killed remote_hangs
# The job gets what launchd would give it: a session and an environment of its own (plus what
# the other stand-ins read), so what it needs from the caller has to be in the job itself.
case "$1" in
  managername) echo "${GATE_SESSION:-Aqua}";;
  print) case "$2" in
       gui/*/*) [ -f "$GATE_STATE/job.label" ] || exit 113
          if [ -f "$GATE_STATE/job.pid" ] && kill -0 "$(cat "$GATE_STATE/job.pid")" 2> /dev/null; then echo "	state = running"; else echo "	state = not running"; fi;;
       *) [ "$GATE_FAKE" = remote_nosession ] && { echo "Bad request." >&2; exit 113; }; exit 0;;
     esac;;
  bootstrap) case "$GATE_FAKE" in remote_nosession|remote_bootstrapfails) echo "Bootstrap failed: 5: Input/output error" >&2; exit 5;; esac
     sed -n 's/.*<key>Label<\/key><string>\([^<]*\)<\/string>.*/\1/p' "$3" > "$GATE_STATE/job.label"
     job=$(sed -n 's/.*<string>\(.*\)<\/string><\/array>.*/\1/p' "$3" | sed -e 's/&lt;/</g' -e 's/&gt;/>/g' -e 's/&amp;/\&/g')
     # a job that was stopped from outside: it is loaded, never ran to its end, and says nothing
     [ "$GATE_FAKE" = remote_killed ] && exit 0
     # a job that never ends: a build waiting for a dialog nobody sees
     [ "$GATE_FAKE" = remote_hangs ] && { printf '%s\n' "sleep 1000" > "$job"; }
     ( cd / && exec env -i HOME="$HOME" PATH=/usr/bin:/bin GATE_SESSION=Aqua GATE_STATE="$GATE_STATE" GATE_FAKE="$GATE_FAKE" GATE_DEVICES="${GATE_DEVICES:-one}" \
         GATE_EXPECT_TEAM="${GATE_EXPECT_TEAM:-}" GATE_EXPECT_DEVICE="${GATE_EXPECT_DEVICE:-}" GATE_EXPECT_ASKS="${GATE_EXPECT_ASKS:-no}" \
         python3 -c 'import os, sys; os.setsid(); os.execvp(sys.argv[1], sys.argv[1:])' sh "$job" ) > /dev/null 2>&1 &
     echo $! > "$GATE_STATE/job.pid";;
  bootout) [ -f "$GATE_STATE/job.pid" ] && kill -TERM -- "-$(cat "$GATE_STATE/job.pid")" 2> /dev/null
     rm -f "$GATE_STATE/job.label" "$GATE_STATE/job.pid";;
esac
exit 0
EOF
cat > "$T/bin/security" <<'EOF'
#!/bin/sh
# find-identity -v -p codesigning | cms -D -i <profile> (the stand-in profiles are plain plists)
case "$1" in
  find-identity) echo '  1) 4F170827ABCEA51A35DCBD8331E3DF6DF28DDB5F "Apple Development: stand-in (ABCDE12345)"'; echo "     1 valid identities found";;
  cms) cat "$4";;
esac
EOF
cat > "$T/bin/gate_limit.py" <<'EOF'
# gate_limit.py <seconds> <command...>: the command in a session of its own; all of it is
# killed after <seconds> (exit 124), so a case that waits for ever fails instead of hanging.
import os, signal, subprocess, sys
p = subprocess.Popen(sys.argv[2:], start_new_session=True)
try:
    sys.exit(p.wait(timeout=float(sys.argv[1])))
except subprocess.TimeoutExpired:
    os.killpg(p.pid, signal.SIGKILL)
    sys.exit(124)
EOF
chmod +x "$T/bin/adb" "$T/bin/xcodebuild" "$T/bin/plutil" "$T/bin/xcrun" "$T/bin/launchctl" "$T/bin/security"

profile() {  # <name> <team> <application-identifier> <expires> <device> <certificate, base64> [get-task-allow: true|false]
    cat > "$T/home/Library/Developer/Xcode/UserData/Provisioning Profiles/$1.mobileprovision" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>TeamIdentifier</key><array><string>$2</string></array>
<key>Entitlements</key><dict><key>application-identifier</key><string>$3</string><key>get-task-allow</key><${7:-true}/></dict>
<key>ExpirationDate</key><date>$4</date>
<key>ProvisionedDevices</key><array><string>UDID-FAKE-9</string><string>$5</string></array>
<key>DeveloperCertificates</key><array><data>b3RoZXI=</data><data>$6</data></array>
</dict></plist>
EOF
}
profiles() {  # <good|nophone|othercert|adhoc|twoteams|none>: what is on the stand-in Mac
    rm -rf "$T/home"; mkdir -p "$T/home/Library/Developer/Xcode/UserData/Provisioning Profiles"
    good="ZmFrZWNlcnQ="   # 'fakecert', whose SHA-1 the stand-in 'security find-identity' lists
    # always there: an expired profile and one for another app, neither of which may be taken
    profile old TEAMOLD001 "TEAMOLD001.*" 2020-01-01T00:00:00Z UDID-FAKE-1 "$good"
    profile app TEAMAPP001 "TEAMAPP001.com.example.other" 2099-01-01T00:00:00Z UDID-FAKE-1 "$good"
    case "$1" in
      good) profile wild TEAMAUTO01 "TEAMAUTO01.*" 2099-01-01T00:00:00Z UDID-FAKE-1 "$good";;
      nophone) profile wild TEAMAUTO01 "TEAMAUTO01.*" 2099-01-01T00:00:00Z UDID-FAKE-7 "$good";;
      othercert) profile wild TEAMAUTO01 "TEAMAUTO01.*" 2099-01-01T00:00:00Z UDID-FAKE-1 "c29tZW9uZQ==";;
      adhoc) profile wild TEAMAUTO01 "TEAMAUTO01.*" 2099-01-01T00:00:00Z UDID-FAKE-1 "$good" false;;
      twoteams) profile wild TEAMAUTO01 "TEAMAUTO01.*" 2099-01-01T00:00:00Z UDID-FAKE-1 "$good"
                profile wild2 TEAMAUTO02 "TEAMAUTO02.*" 2099-01-01T00:00:00Z UDID-FAKE-1 "$good";;
    esac
}

quiet=0
failures=0
check() {  # <android|ios> <script> <case> <expected exit> <whole result expected: yes|no> <text its last message must hold>
    out="$T/out/$1.$3.txt"
    rm -rf "$T/proj" "$T/cwd" "$T/tmp"; mkdir -p "$T/proj/build/Build/Products/Release-iphoneos/Old.app" "$T/cwd" "$T/tmp"
    # what an earlier run left on the device
    printf '%s\n' "build commit=OLD" "unity=selftest" "gate=done" > "$T/state/app_gate.txt"
    cp "$T/state/app_gate.txt" "$T/state/ios_gate.txt"
    rm -f "$T/state/job.label" "$T/state/job.pid" "$T/state/launches"
    wantagain=no
    if [ "$1" = android ]; then
        cp "$T/state/app_gate.txt" "$out"   # and in the <out file>
        PATH="$T/bin:$PATH" GATE_STATE="$T/state" GATE_FAKE="$3" GATE_WAIT_S=2 GATE_POLL_S=1 python3 "$T/bin/gate_limit.py" 25 sh "$2" "$T/gate.apk" "$out" > "$T/out/stdout.txt" 2> "$T/out/stderr.txt"
        rc=$?
    else
        # the case names say what differs from: a team id and a device name given, in the
        # session at the screen, one phone attached, a fitting profile on the Mac
        fake="$3"; team=TEAM000000; device=phone; session=Aqua; allow=""; devices=one; have=good; wait_s=2; max_s=30
        wantteam=TEAM000000; wantdevice=phone; wantasks=no; proj="$T/proj"; outarg="$out"
        case "$3" in auto*|remote_auto) team=auto; device=iPhone12,1; wantteam=TEAMAUTO01; wantdevice=ID-FAKE-1; fake=done;; esac
        case "$3" in remote*) session=Background;; esac
        case "$3" in
          relativeout) fake=done; outarg=result.txt; out="$T/cwd/result.txt";;
          stalls_once) wantagain=yes;;
          remote_stalls_once) fake=stalls_once; wantagain=yes;;
          done_late) wait_s=15;;   # the result comes after 2 s, a third of the wait is 5 s: no second start
          allowprov) fake=done; allow=1; wantasks=yes;;
          model) fake=done; device=iPhone12,1; wantdevice=ID-FAKE-1;;
          auto_byname) device="fake phone";;
          auto_nophone) devices=none;;
          auto_twophones) devices=two;;
          auto_unpaired) devices=unpaired;;
          auto_not_attached) devices=unavailable;;
          auto_phone_not_in_profile) have=nophone;;
          auto_expired_profile) have=none;;
          auto_other_certificate) have=othercert;;
          auto_adhoc_profile) have=adhoc;;
          auto_twoteams) have=twoteams;;
          remote) fake=done;;
          remote_allowprov) fake=done; allow=1; wantasks=yes;;
          # quotes, what XML escapes, and backslashes (which the echo of macOS's sh would rewrite)
          remote_quoted) fake=done; device=$(printf '%s' "it's a \"phone\" & <more> a\\tb\\c"); wantdevice="$device";;
          remote_relative) fake=done; proj=../proj; outarg=result.txt; out="$T/cwd/result.txt";;
          remote_buildfails) fake=buildfails;;
          remote_neverdone) fake=neverdone;;
          remote_hangs) max_s=2;;
        esac
        profiles "$have"
        cp "$T/state/ios_gate.txt" "$out"   # an earlier result in the <out file> too
        ( cd "$T/cwd" && HOME="$T/home" TMPDIR="$T/tmp" PATH="$T/bin:$PATH" GATE_STATE="$T/state" GATE_FAKE="$fake" GATE_SESSION="$session" GATE_DEVICES="$devices" \
            GATE_EXPECT_TEAM="$wantteam" GATE_EXPECT_DEVICE="$wantdevice" GATE_EXPECT_ASKS="$wantasks" GATE_ALLOW_PROVISIONING="$allow" \
            GATE_JOB_POLL_S=0.2 GATE_JOB_MAX_S="$max_s" GATE_WAIT_S="$wait_s" GATE_POLL_S=1 \
            python3 "$T/bin/gate_limit.py" 25 sh "$2" "$proj" "$team" "$device" "$outarg" ) > "$T/out/stdout.txt" 2> "$T/out/stderr.txt"
        rc=$?
    fi
    whole=no
    [ -f "$out" ] && grep -v "^#" "$out" | head -1 | grep -q "^build commit=NEW$" && [ "$(tail -1 "$out")" = "gate=done" ] && whole=yes
    old=no; [ -f "$out" ] && grep -q "commit=OLD" "$out" && old=yes
    cr=no; [ -f "$out" ] && grep -q "$(printf '\r')" "$out" && cr=yes
    # nothing of a remote run may stay: no job, no relay, no file with the device's name in it
    left=no; [ -f "$T/state/job.label" ] && left=job
    [ -z "$(ls -A "$T/tmp")" ] || left=files
    if pgrep -f "tail -n [+]1 -f $T/tmp/" > /dev/null 2>&1; then sleep 1; pgrep -f "tail -n [+]1 -f $T/tmp/" > /dev/null 2>&1 && { left=relay; pkill -f "tail -n [+]1 -f $T/tmp/"; }; fi
    [ -f "$T/state/job.pid" ] && kill -KILL -- "-$(cat "$T/state/job.pid")" 2> /dev/null
    # the app is started once, or twice when nothing came of the first start, and the result says which
    starts=0; [ -f "$T/state/launches" ] && starts=$(grep -c "" "$T/state/launches")
    again=ok
    [ "$starts" -le 2 ] || again="started $starts times"
    if [ "$1" = ios ] && [ "$whole" = yes ]; then grep -q "^# started_once_more=$wantagain$" "$out" || again="header"; fi
    said="$(cat "$T/out/stderr.txt" "$T/out/stdout.txt" | tr '\n' ' ')"
    # 'ok' is said with exit status 0 and with no other: a run that needed a second start, or
    # failed, must not read as a pass to somebody who looks at the last lines only
    okword=fine
    case "$said" in *"ok: "*) [ "$rc" = 0 ] || okword="said ok with exit $rc";; *) [ "$rc" != 0 ] || okword="exit 0 without ok";; esac
    verdict=PASS
    [ "$rc" = "$4" ] && [ "$whole" = "$5" ] && [ "$old" = no ] && [ "$cr" = no ] && [ "$left" = no ] && [ "$again" = ok ] && [ "$okword" = fine ] || verdict=FAIL
    case "$said" in *"$6"*) ;; *) verdict=FAIL;; esac
    [ "$verdict" = PASS ] || failures=$((failures + 1))
    [ "$quiet" = 1 ] || echo "$verdict gate_$1.sh when=$3 exit=$rc (expected $4) whole_result_of_this_run=$whole (expected $5) earlier_result_returned=$old left_behind=$left second_start=$again ok_word=$okword said_holds=\"$6\""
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
    check ios "$2" locked 1 no "the phone is locked"
    check ios "$2" uninstallfails 1 no "an earlier result is still on the device"
    check ios "$2" neverdone 1 no "did not finish"
    check ios "$2" partial 1 no "did not finish"
    check ios "$2" aborted 1 no "the player stopped: gate=aborted exception=Boom"
    check ios "$2" oldplayer 1 no "not whole"
    check ios "$2" done 0 yes "ok: "
    check ios "$2" relativeout 0 yes "ok: "
    check ios "$2" stalls_once 3 yes "not a clean run"
    check ios "$2" done_late 0 yes "ok: "
    check ios "$2" allowprov 0 yes "ok: "
    check ios "$2" model 0 yes "ok: "
    check ios "$2" auto 0 yes "ok: "
    check ios "$2" auto_byname 0 yes "ok: "
    check ios "$2" auto_nophone 1 no "0 devices known to this Mac fit"
    check ios "$2" auto_twophones 1 no "2 devices known to this Mac fit"
    check ios "$2" auto_unpaired 1 no "not paired"
    check ios "$2" auto_not_attached 1 no "not attached"
    check ios "$2" auto_phone_not_in_profile 1 no "0 teams have"
    check ios "$2" auto_expired_profile 1 no "0 teams have"
    check ios "$2" auto_other_certificate 1 no "0 teams have"
    check ios "$2" auto_adhoc_profile 1 no "0 teams have"
    check ios "$2" auto_twoteams 1 no "2 teams have"
    check ios "$2" remote 0 yes "ok: "
    check ios "$2" remote_auto 0 yes "ok: "
    check ios "$2" remote_allowprov 0 yes "ok: "
    check ios "$2" remote_quoted 0 yes "ok: "
    check ios "$2" remote_relative 0 yes "ok: "
    check ios "$2" remote_stalls_once 3 yes "not a clean run"
    check ios "$2" remote_buildfails 1 no "xcodebuild failed"
    check ios "$2" remote_neverdone 1 no "within 2 s"
    check ios "$2" remote_hangs 1 no "took longer than 2 s"
    check ios "$2" remote_nosession 1 no "nobody is logged in"
    check ios "$2" remote_bootstrapfails 1 no "could not start a job"
    check ios "$2" remote_killed 1 no "ended without saying how"
}
suite "$S/gate_android.sh" "$S/gate_ios.sh"
echo "failures=$failures"
result=$failures

# Mutants: one check removed from a copy of a script; the cases above must notice.
quiet=1
missed=0
mutant() {  # <name> <gate_android.sh|gate_ios.sh|gate_ios_find.py> <sed expression>
    cp "$S/gate_android.sh" "$S/gate_ios.sh" "$S/gate_ios_find.py" "$S/log_header.sh" "$T/mutants/"
    sed "$3" "$S/$2" > "$T/mutants/$2"
    if cmp -s "$S/$2" "$T/mutants/$2"; then echo "mutant=$1 NOT APPLIED (the script has changed)"; missed=$((missed + 1)); return; fi
    suite "$T/mutants/gate_android.sh" "$T/mutants/gate_ios.sh"
    if [ "$failures" -gt 0 ]; then echo "mutant=$1 noticed_by_cases=$failures"; else echo "mutant=$1 NOT NOTICED"; missed=$((missed + 1)); fi
}
mutant android_no_device_check gate_android.sh '/adb get-state/d; /"\$state" = device/d'
mutant android_earlier_out_file_kept gate_android.sh '/^rm -f "\$OUT"$/d'
mutant android_keeps_earlier_data gate_android.sh '/^adb uninstall "\$PKG" >\/dev\/null 2>&1/d; /^if fetch; then rm -f/d'
mutant android_trusts_the_uninstall gate_android.sh '/^if fetch; then rm -f/d'
mutant android_log_not_cleared_check gate_android.sh 's/^adb logcat -c || .*/adb logcat -c/'
mutant android_start_not_checked gate_android.sh '/shell monkey/s/ || {.*$//'
mutant android_ignores_the_last_line gate_android.sh 's/\[ "\$ended" != "gate=done" \] ||/false ||/'
mutant android_ignores_the_first_line gate_android.sh 's/ || \[ "\${first#build }" = "\$first" \]; then/; then/'
mutant android_keeps_carriage_returns gate_android.sh "s/tr -d '.r' < \"\$OUT.tmp\"/cat \"\$OUT.tmp\"/"
mutant ios_build_not_checked gate_ios.sh 's/^if \[ \$? -ne 0 \]; then/if false; then/; /^rm -rf build\/Build\/Products/d'
mutant ios_earlier_out_file_kept gate_ios.sh '/^rm -f "\$OUT" "\$OUT.tmp"$/d'
mutant ios_keeps_earlier_data gate_ios.sh '/device uninstall app/d; /^if fetch; then rm -f/d'
mutant ios_trusts_the_uninstall gate_ios.sh '/^if fetch; then rm -f/d'
mutant ios_out_file_relative_to_the_project gate_ios.sh '/^case "\$OUT" in/d'
mutant ios_project_relative_to_the_job gate_ios.sh '/^case "\$PROJ" in/d'
mutant ios_install_not_checked gate_ios.sh '/device install app/s/ || {.*$//'
mutant ios_launch_not_checked gate_ios.sh '/device process launch/s/ || {.*$//'
mutant ios_ignores_the_last_line gate_ios.sh 's/\[ "\$ended" != "gate=done" \] ||/false ||/'
mutant ios_ignores_the_first_line gate_ios.sh 's/ || \[ "\${first#build }" = "\$first" \]; then/; then/'
mutant ios_never_starts_the_app_again gate_ios.sh 's/^    elif \[ "\$again" = no \] && /    elif false \&\& /'
mutant ios_starts_again_beside_the_first gate_ios.sh '/^        xcrun devicectl device process launch/s/ --terminate-existing//'
mutant ios_starts_the_app_every_time gate_ios.sh '/^        again=yes$/d'
mutant ios_starts_again_at_once gate_ios.sh 's/^AGAIN=\$((WAIT \/ 3)); again=no$/AGAIN=0; again=no/'
mutant ios_result_does_not_say_it_started_again gate_ios.sh '/started_once_more=/d'
mutant ios_second_start_is_a_pass gate_ios.sh 's/^    exit 3$/    exit 0/'
mutant ios_second_start_says_ok gate_ios.sh 's/^    echo "whole result of a second start: /    echo "ok: /'
mutant ios_second_start_is_any_failure gate_ios.sh 's/^    exit 3$/    exit 1/'
mutant ios_lock_not_checked gate_ios.sh 's/ && grep -q -E .*lock\.json; then$/ \&\& false; then/'
mutant ios_always_asks_the_developer_account gate_ios.sh 's/^PROVISIONING=""; .*/PROVISIONING="-allowProvisioningUpdates"/'
mutant ios_never_asks_the_developer_account gate_ios.sh 's/ && PROVISIONING="-allowProvisioningUpdates"$//'
mutant ios_signs_in_the_remote_session gate_ios.sh 's/ != Aqua \]; then$/ != Aqua ] \&\& false; then/'
mutant ios_session_at_the_screen_not_checked gate_ios.sh '/^    launchctl print "\$DOMAIN" > \/dev\/null/d'
mutant ios_job_start_not_checked gate_ios.sh '/^    launchctl bootstrap/s/ || {.*$//'
mutant ios_job_left_behind gate_ios.sh 's/launchctl bootout "\$DOMAIN\/\$LABEL" > \/dev\/null 2>&1; //'
mutant ios_temp_files_left_behind gate_ios.sh 's/; \[ -n "\$W" \] && rm -rf "\$W"'"'"' EXIT$/'"'"' EXIT/'
mutant ios_relay_left_running gate_ios.sh 's/^    trap '"'"'\[ -n "\$TAIL" \] && kill "\$TAIL" 2> \/dev\/null; /    trap '"'"'/; /^    kill "\$TAIL" 2> \/dev\/null; TAIL=""$/d'
mutant ios_job_asks_the_developer_account gate_ios.sh 's/GATE_ALLOW_PROVISIONING=\$(quoted "\${GATE_ALLOW_PROVISIONING:-}")/GATE_ALLOW_PROVISIONING=1/'
mutant ios_job_without_the_callers_wait gate_ios.sh 's/ GATE_WAIT_S=\$(quoted "\$WAIT")//'
mutant ios_waits_for_ever_for_a_dead_job gate_ios.sh 's/; else idle=\$((idle + 1)); fi$/; else idle=0; fi/'
mutant ios_no_limit_on_the_job gate_ios.sh 's/ -ge "\$MAX" \]; then$/ -ge "$MAX" ] \&\& false; then/'
mutant ios_how_the_job_ended_dropped gate_ios.sh 's/^    exit "\$rc"$/    exit 0/'
mutant ios_job_without_a_status_passes gate_ios.sh 's/ended without saying how" >&2; rc=1;;/ended without saying how" >\&2; rc=0;;/'
mutant ios_does_not_wait_for_the_job gate_ios.sh 's/&& \[ "\$idle" -lt 5 \]; do/\&\& [ "$idle" -lt 0 ]; do/'
mutant ios_device_name_not_quoted gate_ios.sh 's/\$(quoted "\$DEVICE")/$DEVICE/'
mutant find_takes_the_first_phone gate_ios_find.py 's/if len(fits) != 1:/if len(fits) < 1:/'
mutant find_unpaired_phone gate_ios_find.py 's/!= "paired"/== "never"/'
mutant find_phone_not_attached gate_ios_find.py 's/== "unavailable"/== "never"/'
mutant find_takes_an_expired_profile gate_ios_find.py 's/ or expires <= now//'
mutant find_takes_an_ad_hoc_profile gate_ios_find.py 's/ is not True:/ is None:/'
mutant find_takes_a_profile_of_another_app gate_ios_find.py 's/ or app != ids\[0\] + "\.\*"//'
mutant find_takes_a_profile_without_the_phone gate_ios_find.py 's/ and udid not in profile.get("ProvisionedDevices", \[\])/ and False/'
mutant find_takes_a_profile_without_the_certificate gate_ios_find.py 's/if not any(hashlib/if False and not any(hashlib/'
mutant find_takes_one_of_two_teams gate_ios_find.py 's/if len(teams) != 1:/if len(teams) < 1:/'
echo "mutants_not_noticed=$missed"
[ "$result" = 0 ] && [ "$missed" = 0 ]
