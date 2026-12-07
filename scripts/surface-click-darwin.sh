#!/usr/bin/env bash
# The live check of selected-window pointer input on macOS (issue 277): clicks, moves, drags and
# scrolls. It builds the two-window AppKit app in pkg/ext-darwin/act/capture/surface/Tests/LiveClick,
# signs it with the hardened runtime (with EXT_SIGN_IDENTITY, or ad hoc), launches it through
# LaunchServices and runs LiveClickTests against it. It needs a logged-in session, and the process
# running it needs Accessibility and Screen Recording. It brings the app to the front while it runs:
# leave the session alone until it ends, since another app taking the front or the Space fails it.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo 'surface-click-darwin.sh needs macOS' >&2; exit 1; }
package=pkg/ext-darwin/act/capture/surface
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-surface-click.XXXXXX")"
app="$work/ExtSurfaceLive.app"
pid=""
cleanup() {
  [[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

mkdir -p "$app/Contents/MacOS"
xcrun swiftc -O "$package/Tests/LiveClick/TwoWindowApp.swift" -o "$app/Contents/MacOS/ExtSurfaceLive"
cat >"$app/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>ExtSurfaceLive</string>
  <key>CFBundleIdentifier</key><string>io.github.webong.ext.surface-live</string>
  <key>CFBundleName</key><string>ExtSurfaceLive</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>NSPrincipalClass</key><string>NSApplication</string>
</dict></plist>
PLIST
codesign --force --options runtime --sign "${EXT_SIGN_IDENTITY:--}" "$app"

state="$work/state.json"
open -n "$app" --env "EXT_SURFACE_LIVE_STATE=$state"
for _ in $(seq 50); do
  [[ -s "$state" ]] && break
  sleep 0.1
done
[[ -s "$state" ]] || { echo 'the live app wrote no state' >&2; exit 1; }
pid="$(/usr/bin/python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["pid"])' "$state")"

EXT_SURFACE_LIVE_STATE="$state" swift test --package-path "$package" --filter LiveClickTests
