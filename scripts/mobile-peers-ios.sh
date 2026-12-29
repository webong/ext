#!/usr/bin/env bash
# Run the two-app iOS mobile peers example (examples/mobile-peers/ios) on the iOS Simulator.
# It generates the Xcode project with XcodeGen, builds the provider and caller apps, then checks:
#   1. with the provider just sent to the background, the caller finds it through the App Group
#      ledger, checks its descriptor and gets an echo back over the App Group socket;
#   2. once iOS ends the provider's background time (the provider stops listening, or iOS ends
#      its process), the caller finds it unreachable;
#   3. the binding is still in the shared ledger.
# Needs macOS, Xcode with an iOS Simulator runtime, XcodeGen (brew install xcodegen) and the Apple
# SDK's frameworks (scripts/ext-darwin-xcframework.sh, scripts/ext-darwin-ledger-xcframework.sh).
# No signing team: Simulator builds are signed ad hoc with their entitlements.
# EXT_IOS_SIMULATOR=<udid> picks the device; otherwise the first available iPhone.
# Usage: scripts/mobile-peers-ios.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
for target in CExtPledge CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$target.xcframework/ios-arm64_x86_64-simulator" ]] || {
    echo "missing pkg/ext-darwin/Frameworks/$target.xcframework: run scripts/ext-darwin-xcframework.sh and scripts/ext-darwin-ledger-xcframework.sh" >&2
    exit 1
  }
done
command -v xcodegen >/dev/null || { echo 'need XcodeGen: brew install xcodegen' >&2; exit 1; }
work="${1:-$(mktemp -d "${TMPDIR:-/tmp}/ext-mobile-peers-ios.XXXXXX")}"
mkdir -p "$work"
group=group.dev.ext.peers
provider=dev.ext.peers.provider
caller=dev.ext.peers.caller

device="${EXT_IOS_SIMULATOR:-$(xcrun simctl list devices available -j | python3 -c '
import json, sys
for runtime, devices in sorted(json.load(sys.stdin)["devices"].items(), reverse=True):
    if "iOS" not in runtime: continue
    for d in devices:
        if d["name"].startswith("iPhone"): print(d["udid"]); sys.exit()
')}"
[[ -n "$device" ]] || { echo 'no available iPhone simulator' >&2; exit 1; }
booted_here=""
if ! xcrun simctl list devices | grep -q "$device) (Booted)"; then
  xcrun simctl boot "$device"
  booted_here=1
fi
xcrun simctl bootstatus "$device" -b >/dev/null
# Where the Simulator's sockets go (EchoPeer.socketBase): /tmp/ext-<socketRelDir>-<sha256(group) prefix>.
sockets="/tmp/ext-ep-$(printf %s "$group" | shasum -a 256 | cut -c1-8)"
rm -rf "$sockets"
cleanup() {
  rm -rf "$sockets"
  xcrun simctl terminate "$device" "$caller" >/dev/null 2>&1 || true
  xcrun simctl terminate "$device" "$provider" >/dev/null 2>&1 || true
  xcrun simctl uninstall "$device" "$caller" >/dev/null 2>&1 || true
  xcrun simctl uninstall "$device" "$provider" >/dev/null 2>&1 || true
  [[ -z "$booted_here" ]] || xcrun simctl shutdown "$device" >/dev/null 2>&1 || true
}
trap cleanup EXIT

# The project sits beside its spec (build settings such as CODE_SIGN_ENTITLEMENTS are relative to
# it) and is not checked in; the build goes to the work directory.
xcodegen generate --quiet --spec examples/mobile-peers/ios/project.yml
for scheme in Provider Caller; do
  xcodebuild -quiet -project examples/mobile-peers/ios/MobilePeers.xcodeproj -scheme "$scheme" \
    -destination "platform=iOS Simulator,id=$device" -derivedDataPath "$work/dd" build
done
products="$work/dd/Build/Products/Debug-iphonesimulator"
# Start from nothing: a fresh install has an empty App Group container.
xcrun simctl uninstall "$device" "$caller" >/dev/null 2>&1 || true
xcrun simctl uninstall "$device" "$provider" >/dev/null 2>&1 || true
xcrun simctl install "$device" "$products/Provider.app"
xcrun simctl install "$device" "$products/Caller.app"
status="$(xcrun simctl get_app_container "$device" "$provider" "$group")/status"

# Waits until <app>.json in the App Group reports one of the given states; prints the record.
wait_for() {
  local app="$1" seconds="$2"; shift 2
  for _ in $(seq 1 $((seconds * 2))); do
    if [[ -f "$status/$app.json" ]] && python3 -c '
import json, sys
sys.exit(0 if json.load(open(sys.argv[1]))["state"] in sys.argv[2:] else 1)' "$status/$app.json" "$@"; then
      cat "$status/$app.json"; echo; return 0
    fi
    sleep 0.5
  done
  echo "$app did not reach ${*}:" >&2
  cat "$status/$app.json" >&2 2>/dev/null || echo "(no $app status)" >&2
  return 1
}
field() { python3 -c 'import json, sys; print(json.load(open(sys.argv[1])).get(sys.argv[2], ""))' "$status/$1.json" "$2"; }

echo '--- the provider serves'
# Simulator apps are processes of this Mac, so the pid simctl reports can be watched from here.
provider_pid="$(xcrun simctl launch "$device" "$provider" | awk '{print $NF}')"
wait_for provider 30 serving

echo '--- the caller comes to the front, the provider goes to the background, and the call is answered'
xcrun simctl launch "$device" "$caller" >/dev/null
wait_for caller 30 answered failed unreachable
[[ "$(field caller state)" == answered && "$(field caller echo)" == "hello from the caller" ]] || {
  echo 'the caller was not answered' >&2; exit 1
}

# iOS ends it one of two ways: it calls the background task's expiration handler (the provider
# stops listening and reports it), or it ends the process without one (seen after a fresh boot),
# leaving a socket file that refuses. A caller must handle both.
echo '--- iOS ends the provider'"'"'s background time'
ended=""
for _ in $(seq 1 480); do
  if [[ "$(field provider state)" == stopped ]]; then ended="it stopped listening"; break; fi
  if ! kill -0 "$provider_pid" 2>/dev/null; then ended="iOS ended its process"; break; fi
  sleep 0.5
done
[[ -n "$ended" ]] || { echo 'the provider kept running in the background for 4 minutes' >&2; exit 1; }
echo "$ended"

echo '--- the caller comes back: the binding is still there, the provider is not'
rm -f "$status/caller.json"
xcrun simctl terminate "$device" "$caller" >/dev/null
xcrun simctl launch "$device" "$caller" >/dev/null
wait_for caller 30 answered failed unreachable
[[ "$(field caller state)" == unreachable ]] || { echo 'the caller should find no live provider' >&2; exit 1; }
[[ "$(field caller bindings)" == 1 ]] || { echo 'the binding should outlive the provider'"'"'s socket' >&2; exit 1; }
echo "mobile peers iOS example passed"
