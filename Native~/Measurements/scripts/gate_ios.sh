#!/bin/sh
# Builds, signs and runs the device gate player on an iPhone, and fetches its result. Run it
# in Terminal on the Mac itself (a signed build needs the login keychain, which a remote
# shell does not have).
#   sh gate_ios.sh <Xcode project exported by FixtureBuilder.BuildGate -gateTarget iOS> <team id> <device name> <out file>
# <team id>: Xcode > Settings > Accounts > the team's ID (10 characters). <device name>: the
# Name column of 'xcrun devicectl list devices'. GATE_WAIT_S (default 360) is how long to wait
# for the run to finish, GATE_POLL_S (default 10) how often to look.
# The app shows a blank screen for about a minute and plays nothing audible (volume 0).
# Exit status 0 only for a whole result of this run: its first line is the player's 'build'
# line and its last 'gate=done'. That means the run reached its end, not that every check
# passed: the lines that report an error are printed at the end. The device name is not
# written to the result.
# Not yet run on a device (the project builds unsigned); what it does with the answers of
# xcodebuild and devicectl is checked by gate_selftest.sh. If a step fails, its message and
# the end of <project>/build.log say where.
set -u
[ $# -eq 4 ] || { echo "usage: gate_ios.sh <Xcode project> <team id> <device name> <out file>" >&2; exit 2; }
PROJ="$1"; TEAM="$2"; DEVICE="$3"; OUT="$4"; WAIT="${GATE_WAIT_S:-360}"; POLL="${GATE_POLL_S:-10}"
case "$POLL" in ""|0|*[!0-9]*) POLL=10;; esac
case "$OUT" in /*) ;; *) OUT="$(pwd)/$OUT";; esac
rm -f "$OUT" "$OUT.tmp"
cd "$PROJ" || exit 1
# a build that fails must not leave an earlier one to be installed
rm -rf build/Build/Products
xcodebuild -project Unity-iPhone.xcodeproj -scheme Unity-iPhone -configuration Release -destination "generic/platform=iOS" \
    -derivedDataPath build -allowProvisioningUpdates DEVELOPMENT_TEAM="$TEAM" CODE_SIGN_STYLE=Automatic build > build.log 2>&1
if [ $? -ne 0 ]; then
    echo "xcodebuild failed; the end of $PROJ/build.log:" >&2
    tail -20 build.log >&2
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
waited=0
ended=""
while [ "$waited" -lt "$WAIT" ]; do
    sleep "$POLL"; waited=$((waited + POLL))
    if fetch; then
        ended=$(tr -d '\r' < "$OUT.tmp" | tail -1 | sed -n 's/^\(gate=[a-z]*\).*/\1/p')
        [ -n "$ended" ] && break
    fi
done
{
    echo "# date=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# system=$(uname -srm)"
    echo "# command=gate_ios.sh <project> <team> <device> <this file>; the player's commit and native library are in its 'build' line"
    echo "# bundle_id=$ID"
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
    exit 1
fi
echo "ok: $(grep -c "" "$OUT") lines in $OUT"
errors=$(grep -c -E " error=|=error| failed" "$OUT")
if [ "$errors" != 0 ]; then
    echo "$errors lines report an error:"
    grep -E " error=|=error| failed" "$OUT" | cut -c1-200
fi
