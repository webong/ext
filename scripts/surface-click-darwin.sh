#!/usr/bin/env bash
# The live check of selected-window pointer input on macOS (issue 277): clicks, moves, drags and
# scrolls. It builds the two-window AppKit app in pkg/ext-darwin/act/capture/surface/Tests/LiveClick,
# signs it with the hardened runtime (with EXT_SIGN_IDENTITY, or ad hoc), launches it through
# LaunchServices and runs LiveClickTests against it. It needs a logged-in session, and the process
# running it needs Accessibility and Screen Recording. With --accessibility it launches a second
# app and checks scoped Accessibility observation and controls (issue 282). That mode needs
# Accessibility. Leave the session alone while it brings the test apps to the front.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo 'surface-click-darwin.sh needs macOS' >&2; exit 1; }
package=pkg/ext-darwin/act/capture/surface
case "${1:-}" in
  '') filter=LiveClickTests ;;
  --accessibility) filter=LiveScopedAccessibilityTests ;;
  --display-pointer) filter=LiveDisplayPointerTests ;;
  *) echo 'usage: scripts/surface-click-darwin.sh [--accessibility|--display-pointer]' >&2; exit 2 ;;
esac
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-surface-click.XXXXXX")"
app="$work/ExtSurfaceLive.app"
pid=""
focus_pid=""
cleanup() {
  [[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
  [[ -n "$focus_pid" ]] && kill "$focus_pid" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

xcrun swiftc -O "$package/Tests/LiveClick/TwoWindowApp.swift" -o "$work/ExtSurfaceLive"
make_app() {
  local bundle="$1" identifier="$2"
  mkdir -p "$bundle/Contents/MacOS"
  cp "$work/ExtSurfaceLive" "$bundle/Contents/MacOS/ExtSurfaceLive"
  cat >"$bundle/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>ExtSurfaceLive</string>
  <key>CFBundleIdentifier</key><string>$identifier</string>
  <key>CFBundleName</key><string>ExtSurfaceLive</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>NSPrincipalClass</key><string>NSApplication</string>
</dict></plist>
PLIST
  codesign --force --options runtime --sign "${EXT_SIGN_IDENTITY:--}" "$bundle"
}

start_app() {
  local bundle="$1" state="$2" accessibility="$3"
  open -n "$bundle" --env "EXT_SURFACE_LIVE_STATE=$state" --env "EXT_SURFACE_LIVE_ACCESSIBILITY=$accessibility" --env "EXT_SURFACE_LIVE_DISPLAY_CONTROL=$EXT_SURFACE_LIVE_DISPLAY_CONTROL" || return
  for _ in $(seq 50); do
    [[ -s "$state" ]] && break
    sleep 0.1
  done
  [[ -s "$state" ]] || { echo 'the live app wrote no state' >&2; return 1; }
  /usr/bin/python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["pid"])' "$state"
}

export EXT_SURFACE_LIVE_DISPLAY_CONTROL=0
[[ "$filter" != LiveDisplayPointerTests ]] || export EXT_SURFACE_LIVE_DISPLAY_CONTROL=1
state="$work/state.json"
make_app "$app" io.github.webong.ext.surface-live
if [[ "$filter" == LiveScopedAccessibilityTests ]]; then
  focus_app="$work/ExtSurfaceFocus.app"
  focus_state="$work/focus-state.json"
  make_app "$focus_app" io.github.webong.ext.surface-live.focus
  focus_pid="$(start_app "$focus_app" "$focus_state" 1)"
  pid="$(start_app "$app" "$state" 1)"
  export EXT_SURFACE_LIVE_FOCUS_STATE="$focus_state"
else
  pid="$(start_app "$app" "$state" 0)"
fi

if [[ "$filter" == LiveDisplayPointerTests ]]; then package=pkg/ext-darwin; fi
EXT_SURFACE_LIVE_STATE="$state" swift test --disable-sandbox --package-path "$package" --filter "$filter"
