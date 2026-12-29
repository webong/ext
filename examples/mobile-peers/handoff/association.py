#!/usr/bin/env python3
"""Write the two files a domain serves so that iOS and Android open its links in the example's apps.

    .well-known/apple-app-site-association   iOS: which app opens which path (Universal Links)
    .well-known/assetlinks.json              Android: which signed app may claim the domain (App Links)

Upload both to https://<domain>/.well-known/ over HTTPS, with no redirect, served as
application/json. Each app claims its own path on the one domain, so the provider opens
/provider/... and the caller /caller/... . Ext needs nothing from the domain: it is the developer's,
and these files are how the platforms check that the apps and the domain belong together.

    association.py --out <dir> [--team-id <Apple Team ID>] [--android-cert <SHA-256>]... [--only ios|android]

--team-id is the Apple Developer Team ID the iOS apps are signed with; without it, no iOS file.
--android-cert is the SHA-256 of the certificate the Android apps are signed with, as
`keytool -list -v` or `apksigner verify --print-certs` prints it; give it once per certificate
(a debug key and a release key, say). Without it, the debug keystore's certificate is used
(~/.android/debug.keystore), which only debug builds carry. --only writes one platform's file.
"""
import argparse
import json
import os
import re
import subprocess
import sys

# The example's apps: who opens which path. An app of your own lists its own identifiers here.
APPS = [
    {"ios": "dev.ext.handoff.provider", "android": "dev.ext.handoff.provider", "path": "/provider/*",
     "comment": "requests for the provider"},
    {"ios": "dev.ext.handoff.caller", "android": "dev.ext.handoff.caller", "path": "/caller/*",
     "comment": "answers for the caller"},
]


def apple(team_id):
    return {"applinks": {"details": [
        {"appIDs": [f"{team_id}.{app['ios']}"], "components": [{"/": app["path"], "comment": app["comment"]}]}
        for app in APPS
    ]}}


def android(certs):
    return [
        {"relation": ["delegate_permission/common.handle_all_urls"],
         "target": {"namespace": "android_app", "package_name": app["android"], "sha256_cert_fingerprints": certs}}
        for app in APPS
    ]


def fingerprint(value):
    hexits = re.sub(r"[^0-9A-Fa-f]", "", value)
    if len(hexits) != 64:
        raise SystemExit(f"not a SHA-256 fingerprint: {value}")
    return ":".join(hexits[i:i + 2] for i in range(0, 64, 2)).upper()


def debug_certificate():
    keystore = os.path.expanduser("~/.android/debug.keystore")
    if not os.path.exists(keystore):
        raise SystemExit(f"no {keystore}: build a debug app once, or give --android-cert")
    out = subprocess.run(
        ["keytool", "-list", "-v", "-keystore", keystore, "-alias", "androiddebugkey", "-storepass", "android"],
        check=True, capture_output=True, text=True).stdout
    match = re.search(r"SHA256:\s*([0-9A-F:]{95})", out)
    if not match:
        raise SystemExit("keytool printed no SHA256 fingerprint")
    return match.group(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", required=True)
    parser.add_argument("--team-id")
    parser.add_argument("--android-cert", action="append", default=[])
    parser.add_argument("--only", choices=["ios", "android"])
    args = parser.parse_args()
    if args.only == "ios" and not args.team_id:
        raise SystemExit("--only ios needs --team-id")
    if args.team_id is not None and not re.fullmatch(r"[A-Z0-9]{10}", args.team_id):
        raise SystemExit(f"an Apple Team ID is ten capital letters and digits, not {args.team_id!r}")
    well_known = os.path.join(args.out, ".well-known")
    os.makedirs(well_known, exist_ok=True)
    written = []
    if args.team_id and args.only != "android":
        # The name has no extension; serve it as application/json all the same.
        written.append(write(os.path.join(well_known, "apple-app-site-association"), apple(args.team_id)))
    if args.only != "ios":
        certs = [fingerprint(c) for c in args.android_cert] or [debug_certificate()]
        written.append(write(os.path.join(well_known, "assetlinks.json"), android(certs)))
    for path in written:
        print(path)


def write(path, value):
    with open(path, "w") as f:
        json.dump(value, f, indent=2)
        f.write("\n")
    return path


if __name__ == "__main__":
    sys.exit(main())
