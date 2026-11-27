#!/bin/sh
# Builds, signs and runs the device gate player on an iPhone, and fetches its result. Run it
# in Terminal on the Mac itself (a signed build needs the login keychain, which a remote
# shell does not have).
#   sh gate_ios.sh <Xcode project exported by FixtureBuilder.BuildGate -gateTarget iOS> <team id> <device name> <out file>
# <team id>: Xcode > Settings > Accounts > the team's ID (10 characters).
# The app shows a blank screen for about a minute and plays nothing audible (volume 0).
# Not yet run on a device (the project builds unsigned): if a step fails, its message and
# the end of <project>/build.log say where.
set -u
PROJ="$1"; TEAM="$2"; DEVICE="$3"; OUT="$4"; ID=com.unaudio.gate
cd "$PROJ" || exit 1
xcodebuild -project Unity-iPhone.xcodeproj -scheme Unity-iPhone -configuration Release -destination "generic/platform=iOS" \
    -derivedDataPath build -allowProvisioningUpdates DEVELOPMENT_TEAM="$TEAM" CODE_SIGN_STYLE=Automatic build > build.log 2>&1
if [ $? -ne 0 ]; then
    echo "xcodebuild failed; the end of $PROJ/build.log:" >&2
    tail -20 build.log >&2
    exit 1
fi
APP=$(find build/Build/Products -maxdepth 2 -name '*.app' | head -1)
[ -n "$APP" ] || { echo "no .app was built" >&2; exit 1; }
xcrun devicectl device install app --device "$DEVICE" "$APP" || exit 1
xcrun devicectl device process launch --device "$DEVICE" "$ID" || exit 1
echo "waiting 90 s for the run to finish (keep the phone unlocked)"; sleep 90
{
    echo "# commit=${UNA_COMMIT:-unknown}"
    echo "# date=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# command=gate_ios.sh <project> <team> <device> <this file>"
} > "$OUT"
xcrun devicectl device copy from --device "$DEVICE" --domain-type appDataContainer --domain-identifier "$ID" \
    --source Documents/gate.txt --destination "$OUT.tmp" && cat "$OUT.tmp" >> "$OUT" && rm -f "$OUT.tmp"
grep -c "" "$OUT"
