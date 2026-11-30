#!/usr/bin/env python3
"""Used by gate_ios.sh: which phone, and which team signs for it.

  gate_ios_find.py <file written by 'xcrun devicectl list devices --json-output'> <device> <team id|auto>

<device> is a name, an identifier or a model (iPhone12,1) of a device this Mac knows; it has to
be paired and attached. Prints two lines: the identifier to give to 'devicectl --device', and
the team id. With 'auto' the team is that of a wildcard development profile (get-task-allow)
on this Mac which is not expired, holds the phone, and holds a signing certificate whose key
is in this Mac's keychain: what Xcode's automatic signing uses when it may not ask the
developer account for anything. Device names are never printed.
"""
import datetime
import glob
import hashlib
import json
import os
import plistlib
import re
import subprocess
import sys


def fail(message):
    sys.stderr.write(message + "\n")
    sys.exit(1)


def main():
    if len(sys.argv) != 4:
        fail("usage: gate_ios_find.py <devices.json> <device> <team id|auto>")
    wanted, team = sys.argv[2], sys.argv[3]
    with open(sys.argv[1]) as f:
        devices = json.load(f).get("result", {}).get("devices", [])
    fits = []
    for d in devices:
        hw, props = d.get("hardwareProperties", {}), d.get("deviceProperties", {})
        if wanted in (hw.get("productType"), props.get("name"), d.get("identifier"), hw.get("udid"), hw.get("serialNumber")):
            fits.append(d)
    if len(fits) != 1:
        fail("%d devices known to this Mac fit the <device> given (it has to be one): attach the phone, or give its name" % len(fits))
    device = fits[0]
    connection = device.get("connectionProperties", {})
    if connection.get("pairingState") != "paired":
        fail("the phone is not paired with this Mac (attach it, unlock it and trust the Mac)")
    if connection.get("tunnelState") == "unavailable":
        fail("the phone is known to this Mac but not attached (devicectl lists it as unavailable)")
    if team != "auto":
        print(device["identifier"])
        print(team)
        return
    udid = device.get("hardwareProperties", {}).get("udid")
    listed = subprocess.run(["security", "find-identity", "-v", "-p", "codesigning"], capture_output=True, text=True).stdout
    identities = set(re.findall(r"\b[0-9A-F]{40}\b", listed))
    if not identities:
        fail("this Mac has no code signing identity (Xcode > Settings > Accounts > Manage Certificates)")
    home = os.path.expanduser("~")
    teams, seen = set(), 0
    now = datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)   # plist dates are naive UTC
    for folder in ("Library/Developer/Xcode/UserData/Provisioning Profiles", "Library/MobileDevice/Provisioning Profiles"):
        for path in glob.glob(os.path.join(home, folder, "*.mobileprovision")):
            raw = subprocess.run(["security", "cms", "-D", "-i", path], capture_output=True).stdout
            try:
                profile = plistlib.loads(raw)
            except Exception:
                continue
            seen += 1
            ids = profile.get("TeamIdentifier") or []
            app = profile.get("Entitlements", {}).get("application-identifier", "")
            expires = profile.get("ExpirationDate")
            if not ids or app != ids[0] + ".*":
                continue
            if profile.get("Entitlements", {}).get("get-task-allow") is not True:   # a development profile
                continue
            if not isinstance(expires, datetime.datetime) or expires <= now:
                continue
            if not profile.get("ProvisionsAllDevices") and udid not in profile.get("ProvisionedDevices", []):
                continue
            if not any(hashlib.sha1(c).hexdigest().upper() in identities for c in profile.get("DeveloperCertificates", [])):
                continue
            teams.add(ids[0])
    if len(teams) != 1:
        fail("%d teams have a wildcard development profile on this Mac that holds this phone and a certificate of this Mac "
             "(%d profiles looked at): give the team id; with none, GATE_ALLOW_PROVISIONING=1 lets Xcode make one" % (len(teams), seen))
    print(device["identifier"])
    print(teams.pop())


main()
