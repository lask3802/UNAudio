#!/bin/sh
# Builds, signs and runs the device gate player on an iPhone, and fetches its result.
#   sh gate_ios.sh <Xcode project exported by FixtureBuilder.BuildGate -gateTarget iOS> <team id|auto> <device> <out file>
# <team id>: Xcode > Settings > Accounts > the team's ID (10 characters), or 'auto': the team of
# a wildcard development profile on this Mac that holds the phone and a signing certificate of
# this Mac. <device>: the Name column of 'xcrun devicectl list devices', or a model such as
# iPhone12,1 when one phone of that model is attached. 'auto' and a model are looked up by
# gate_ios_find.py (next to this script; python3 of Xcode).
# It can be started from a remote shell (ssh): the signing key is in the login keychain, which
# is unlocked only in the session of whoever is logged in at the Mac's screen, so from any
# other session the script runs itself there, as a launchd job that exists for this run only
# (nothing stays installed; no password is stored). Somebody has to be logged in at the Mac.
# GATE_WAIT_S (default 360) is how long to wait for the run to finish, GATE_POLL_S (default 10)
# how often to look. From a remote shell: GATE_JOB_MAX_S (default 3600) is the longest the
# whole run may take before it is stopped, GATE_JOB_POLL_S (default 2) how often the job is
# looked at. The build signs with the profiles this Mac already has and changes nothing in
# the developer account; GATE_ALLOW_PROVISIONING=1 lets Xcode register the app or the phone
# with the team and fetch a profile (-allowProvisioningUpdates).
# The phone has to be unlocked, in Developer Mode, and paired with the Mac. The app shows a
# blank screen for about a minute and plays nothing audible (volume 0).
# Exit status:
#   0  a whole result of this run, from the app's first start: its first line is the player's
#      'build' line and its last 'gate=done'.
#   3  a whole result, but only of a second start: nothing had come of the first by a third
#      of GATE_WAIT_S, and the app was started once more (the result's header then says
#      started_once_more=yes). The first start was stopped by the system's Local Network
#      prompt (see below), so this is not a clean run and not a pass: report it as one more
#      occurrence of the stall.
#   1  anything else (a step failed, no whole result); 2 for wrong arguments.
# 0 says that the run reached its end, not that every check passed. The summary printed at
# the end only finds lines that say 'error=' or 'failed' (a section that could not run). A
# check that ran and failed is a value in its own line: an 'init=' that is not Ok (a 'device
# init=' line is then all there is of the device section), loaded=False, frames_match=False,
# unity_had_clip_after_unaudio_load=True, 'vfs loaded=' or a 'file ... loaded=' below its
# number of clips, first_mix_ms=-1, starved or xruns above 0, an 'exception_logged=' line,
# and 'device way=' lines that are missing altogether. Neither the exit status nor the
# summary reports those: the result has to be read (unity/README.md says how). The device
# name is not written to the result.
# Run from ssh on an iPhone 11 (Native~/Measurements/logs/iphone11/gate.txt). What it does
# with the answers of launchctl, xcodebuild and devicectl is checked by gate_selftest.sh. If a
# step fails, its message and the end of <project>/build.log say where.
set -u
[ $# -eq 4 ] || { echo "usage: gate_ios.sh <Xcode project> <team id|auto> <device name|model> <out file>" >&2; exit 2; }
PROJ="$1"; TEAM="$2"; DEVICE="$3"; OUT="$4"; WAIT="${GATE_WAIT_S:-360}"; POLL="${GATE_POLL_S:-10}"
case "$POLL" in ""|0|*[!0-9]*) POLL=10;; esac
case "$OUT" in /*) ;; *) OUT="$(pwd)/$OUT";; esac
case "$PROJ" in /*) ;; *) PROJ="$(pwd)/$PROJ";; esac
HERE="$(cd "$(dirname "$0")" && pwd)"

# before anything can fail: a result that is lying there is an earlier run's
rm -f "$OUT" "$OUT.tmp"

# Not in the session at the Mac's screen (ssh, a job runner): run this script there and pass
# on what it prints and how it ends.
if [ -z "${GATE_IN_SESSION:-}" ] && command -v launchctl > /dev/null 2>&1 && [ "$(launchctl managername 2> /dev/null)" != Aqua ]; then
    DOMAIN="gui/$(id -u)"
    launchctl print "$DOMAIN" > /dev/null 2>&1 || { echo "nobody is logged in at this Mac's screen: the signing key is only usable in that session (log in there, then run this again)" >&2; exit 1; }
    LABEL="com.unaudio.gate.run$$.$(date +%s)"; W=""; TAIL=""; STARTED=""
    # the job, the relay and the files must not outlive this script, whichever way it ends
    trap '[ -n "$TAIL" ] && kill "$TAIL" 2> /dev/null; [ -n "$STARTED" ] && launchctl bootout "$DOMAIN/$LABEL" > /dev/null 2>&1; [ -n "$W" ] && rm -rf "$W"' EXIT
    trap 'exit 130' INT TERM HUP
    W=$(mktemp -d "${TMPDIR:-/tmp}/gate_ios.XXXXXX") || exit 1
    quoted() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }
    # printf, not echo: the sh of macOS rewrites backslashes in what echo prints
    {
        printf '%s\n' "#!/bin/sh"
        printf '%s\n' "export GATE_IN_SESSION=1 GATE_WAIT_S=$(quoted "$WAIT") GATE_POLL_S=$(quoted "$POLL") GATE_ALLOW_PROVISIONING=$(quoted "${GATE_ALLOW_PROVISIONING:-}") PATH=$(quoted "$PATH")"
        [ -z "${DEVELOPER_DIR:-}" ] || printf '%s\n' "export DEVELOPER_DIR=$(quoted "$DEVELOPER_DIR")"
        printf '%s\n' "sh $(quoted "$HERE/$(basename "$0")") $(quoted "$PROJ") $(quoted "$TEAM") $(quoted "$DEVICE") $(quoted "$OUT") >> $(quoted "$W/log") 2>&1"
        printf '%s\n' "echo \$? > $(quoted "$W/status.part") && mv $(quoted "$W/status.part") $(quoted "$W/status")"
    } > "$W/job.sh"
    xml() { printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g'; }
    {
        printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>'
        printf '%s\n' '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">'
        printf '%s\n' "<plist version=\"1.0\"><dict><key>Label</key><string>$LABEL</string>"
        printf '%s\n' "<key>ProgramArguments</key><array><string>/bin/sh</string><string>$(xml "$W/job.sh")</string></array>"
        # Interactive: launchd throttles the CPU and I/O of a job that does not say what it is
        printf '%s\n' "<key>ProcessType</key><string>Interactive</string>"
        printf '%s\n' "<key>RunAtLoad</key><true/></dict></plist>"
    } > "$W/job.plist"
    : > "$W/log"
    STARTED=1
    launchctl bootstrap "$DOMAIN" "$W/job.plist" || { STARTED=""; echo "could not start a job in the session at this Mac's screen" >&2; exit 1; }
    tail -n +1 -f "$W/log" &
    TAIL=$!
    # GATE_JOB_MAX_S: a build or a devicectl call that hangs (a dialog on the Mac's screen that
    # nobody sees, for one) must not keep this waiting for ever
    MAX="${GATE_JOB_MAX_S:-3600}"; began=$(date +%s)
    idle=0
    while [ ! -f "$W/status" ] && [ "$idle" -lt 5 ]; do
        sleep "${GATE_JOB_POLL_S:-2}"
        # a job that is gone without a status was stopped from outside (a logout, for one)
        if launchctl print "$DOMAIN/$LABEL" 2> /dev/null | grep -q "state = running"; then idle=0; else idle=$((idle + 1)); fi
        if [ $(( $(date +%s) - began )) -ge "$MAX" ]; then
            sleep 1
            echo "the job in the session at this Mac's screen took longer than $MAX s (GATE_JOB_MAX_S): stopping it; the end of $PROJ/build.log may say where it was" >&2
            exit 1
        fi
    done
    sleep 1
    kill "$TAIL" 2> /dev/null; TAIL=""
    rc=$(cat "$W/status" 2> /dev/null)
    case "$rc" in ""|*[!0-9]*) echo "the job in the session at this Mac's screen ended without saying how" >&2; rc=1;; esac
    exit "$rc"
fi

cd "$PROJ" || exit 1
# 'auto' and a model are looked up; a name and a team id are used as they are
case "$DEVICE" in *[!A-Za-z0-9,]*|*,*,*) model="";; [A-Za-z]*[0-9],[0-9]*) model=1;; *) model="";; esac
if [ "$TEAM" = auto ] || [ -n "$model" ]; then
    rm -f devices.json
    xcrun devicectl list devices --json-output devices.json > /dev/null 2>&1 || { rm -f devices.json; echo "devicectl could not list the devices" >&2; exit 1; }
    found=$(python3 "$HERE/gate_ios_find.py" devices.json "$DEVICE" "$TEAM"); rc=$?
    rm -f devices.json
    [ "$rc" -eq 0 ] || exit 1
    DEVICE=$(echo "$found" | sed -n 1p); TEAM=$(echo "$found" | sed -n 2p)
    [ -n "$DEVICE" ] && [ -n "$TEAM" ] || { echo "gate_ios_find.py gave no device or no team" >&2; exit 1; }
fi
# A locked phone refuses to start an app; better to know before a build of several minutes.
# (A devicectl without this query, or a phone that does not answer it, is not an error here.)
rm -f lock.json
if xcrun devicectl device info lockState --device "$DEVICE" --json-output lock.json > /dev/null 2>&1 && grep -q -E '"passcodeRequired"[[:space:]]*:[[:space:]]*true' lock.json; then
    rm -f lock.json
    echo "the phone is locked: unlock it and keep it unlocked, then run this again" >&2; exit 1
fi
rm -f lock.json
# a build that fails must not leave an earlier one to be installed
rm -rf build/Build/Products
PROVISIONING=""; [ "${GATE_ALLOW_PROVISIONING:-}" = 1 ] && PROVISIONING="-allowProvisioningUpdates"
xcodebuild -project Unity-iPhone.xcodeproj -scheme Unity-iPhone -configuration Release -destination "generic/platform=iOS" \
    -derivedDataPath build $PROVISIONING DEVELOPMENT_TEAM="$TEAM" CODE_SIGN_STYLE=Automatic build > build.log 2>&1
if [ $? -ne 0 ]; then
    echo "xcodebuild failed; the end of $PROJ/build.log:" >&2
    tail -20 build.log >&2
    [ -n "$PROVISIONING" ] || echo "(if it says that no profile was found: GATE_ALLOW_PROVISIONING=1 lets Xcode register the app and the phone with the team)" >&2
    exit 1
fi
APP=$(find build/Build/Products -maxdepth 2 -name '*.app' | head -1)
[ -n "$APP" ] || { echo "no .app was built" >&2; exit 1; }
ID=$(plutil -extract CFBundleIdentifier raw -o - "$APP/Info.plist" 2>/dev/null) || ID=""
[ -n "$ID" ] || { echo "could not read the bundle identifier of $APP" >&2; exit 1; }
# Reinstalling keeps an app's data, and with it the result of an earlier run: remove the app first.
xcrun devicectl device uninstall app --device "$DEVICE" "$ID" > /dev/null 2>&1
xcrun devicectl device install app --device "$DEVICE" "$APP" || { echo "install failed" >&2; exit 1; }
fetch() {
    rm -f "$OUT.tmp"
    xcrun devicectl device copy from --device "$DEVICE" --domain-type appDataContainer --domain-identifier "$ID" \
        --source Documents/gate.txt --destination "$OUT.tmp" > /dev/null 2>&1 && [ -f "$OUT.tmp" ]
}
# Nothing may be there before the app has run: a result now is an earlier run's.
if fetch; then rm -f "$OUT.tmp"; echo "an earlier result is still on the device (removing the app did not remove its data)" >&2; exit 1; fi
xcrun devicectl device process launch --device "$DEVICE" "$ID" || { echo "launch failed (on the phone: trust the developer under Settings > General > VPN & Device Management, then run this again)" >&2; exit 1; }
# The player writes Documents/gate.txt whole when it has ended, so the file is the signal.
echo "waiting up to $WAIT s for the run to finish (keep the phone unlocked)"
# Seen on an iPhone 11 (iOS 26.5) in 2 of 9 starts made this way after a fresh install: the
# process was there and no result came (50 s one time, 6 minutes the other). The cause
# (Documentation/AssetBundleAudioClips.md, section 7.2): the player was a Development build
# (FixtureBuilder now builds one only with -gateDevelopment true), whose Unity player
# connection broadcasts on the local network, and iOS asks whether the app may
# find devices on the local network; when that prompt comes up after the app is active, Unity
# stops until it is answered. A start made while the prompt of the previous start is still on
# the screen runs. So the app is started once more if nothing has come by a third of the wait:
# that gets the figures of this build, and it is still the stall, so the script then ends with
# status 3 and never says 'ok'.
AGAIN=$((WAIT / 3)); again=no
stalled=0; restart=0
waited=0
ended=""
while [ "$waited" -lt "$WAIT" ]; do
    sleep "$POLL"; waited=$((waited + POLL))
    if fetch; then
        ended=$(tr -d '\r' < "$OUT.tmp" | tail -1 | sed -n 's/^\(gate=[a-z]*\).*/\1/p')
        [ -n "$ended" ] && break
    elif [ "$again" = no ] && [ "$waited" -ge "$AGAIN" ]; then
        again=yes
        stalled=$waited
        echo "no result after $waited s: starting the app once more"
        xcrun devicectl device process launch --device "$DEVICE" --terminate-existing "$ID" > /dev/null 2>&1 || restart=$?
    fi
done
{
    echo "# date=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# system=$(uname -srm)"
    echo "# command=gate_ios.sh <project> <team> <device> <this file>; the player's commit and native library are in its 'build' line"
    echo "# bundle_id=$ID"
    echo "# started_once_more=$again"
    [ -f "$OUT.tmp" ] && tr -d '\r' < "$OUT.tmp"
} > "$OUT"
rm -f "$OUT.tmp"
first=$(grep -v "^#" "$OUT" | head -1)
if [ "$ended" != "gate=done" ] || [ "${first#build }" = "$first" ]; then
    case "$ended" in
        "") echo "the run did not finish (no whole Documents/gate.txt within $WAIT s); $OUT holds what there was" >&2;;
        gate=done) echo "the run finished but its result is not whole (first line '$(echo "$first" | cut -c1-40)'); $OUT holds what there was" >&2;;
        *) echo "the player stopped: $(grep "^gate=" "$OUT" | tail -1 | cut -c1-200)" >&2;;
    esac
    [ "$again" = no ] || echo "(the app's first start had given no result after $stalled s, and it was started once more)" >&2
    exit 1
fi
errors=$(grep -c -E " error=|=error| failed" "$OUT")
summary() {
    if [ "$errors" != 0 ]; then
        echo "$errors lines report an error:"
        grep -E " error=|=error| failed" "$OUT" | cut -c1-200
    fi
}
if [ "$again" = yes ]; then
    echo "whole result of a second start: $(grep -c "" "$OUT") lines in $OUT"
    summary
    how="it was started once more"; [ "$restart" = 0 ] || how="starting it once more was tried (devicectl said $restart)"
    echo "not a clean run: the app's first start had given no result after $stalled s, and $how; for a Development build of the player (dev=True in its unity= line) the known cause is the Local Network prompt (Documentation/AssetBundleAudioClips.md, section 7.2); for any other build the cause is not known. Exit status 3" >&2
    exit 3
fi
echo "ok: $(grep -c "" "$OUT") lines in $OUT"
summary
