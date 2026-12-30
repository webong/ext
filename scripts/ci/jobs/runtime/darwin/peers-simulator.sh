#!/usr/bin/env bash
# runtime/darwin/peers-simulator: the mobile peers on the iOS Simulator. ExtPeerMobileTests, the two
# App Group apps and the push wake (scripts/mobile-peers-ios.sh), and the Universal Link handoff
# (scripts/mobile-peers-handoff-ios.sh). The iOS counterpart of runtime/android (peers-emulator).
#
# It may run on the self-hosted Mac (areas.json "self_hosted"), whose runner instances share one
# machine. So it takes a lock for the machine first: the relay listens on a fixed port (47661) and
# the local domain on 443. It runs on an iPhone of its own, made for the run and deleted after it,
# and never on the Simulators of the person whose Mac it is. The handoff script makes its own as well.
. "$(dirname "$0")/../../lib.sh"

lock=/tmp/ext-ci-ios-peers.lock
until shlock -f "$lock" -p $$; do
  echo "waiting for another run's iOS peers ($(cat "$lock" 2>/dev/null))"
  sleep 15
done
name=ext-ci-peers
device=""
cleanup() {
  [[ -z "$device" ]] || { xcrun simctl shutdown "$device" >/dev/null 2>&1 || true; xcrun simctl delete "$device" >/dev/null 2>&1 || true; }
  rm -f "$lock"
}
trap cleanup EXIT

# XcodeGen generates the example projects. A hosted runner installs it; the self-hosted Mac must
# already have it, since a job there installs nothing outside its own directories.
if ! command -v xcodegen >/dev/null; then
  [ "${RUNNER_ENVIRONMENT:-}" != self-hosted ] || { echo 'install XcodeGen on the self-hosted Mac: brew install xcodegen' >&2; exit 1; }
  brew install xcodegen
fi

# The Apple SDK's frameworks, for the iOS Simulator among the others
(
scripts/ext-darwin-xcframework.sh --platform all
scripts/ext-darwin-ledger-xcframework.sh --platform all
)
ci_import_env

# An iPhone for this run, like the first available one. A run that was killed may have left its own:
# under the lock, a device with this name belongs to no other run.
xcrun simctl list devices -j | python3 -c '
import json, sys
for devices in json.load(sys.stdin)["devices"].values():
    for d in devices:
        if d["name"] == sys.argv[1]: print(d["udid"])
' "$name" | while read -r stale; do xcrun simctl delete "$stale" || true; done
read -r devtype runtime < <(xcrun simctl list devices available -j | python3 -c '
import json, sys
for runtime, devices in sorted(json.load(sys.stdin)["devices"].items(), reverse=True):
    if "iOS" not in runtime: continue
    for d in devices:
        if d["name"].startswith("iPhone"): print(d["deviceTypeIdentifier"], runtime); sys.exit()
')
[[ -n "${runtime:-}" ]] || { echo 'no iPhone simulator is installed' >&2; exit 1; }
device="$(xcrun simctl create "$name" "$devtype" "$runtime")"
echo "iPhone $device ($devtype, $runtime)"
xcrun simctl boot "$device"
xcrun simctl bootstatus "$device" -b >/dev/null

# The mobile peers, whose App Group sockets and app lifecycle differ from macOS
(
cd pkg/ext-darwin
# Its build stays in the job's directory: xcodebuild would use the Mac owner's DerivedData
# whatever HOME says.
xcodebuild test -scheme Ext-Package -destination "platform=iOS Simulator,id=$device" \
  -derivedDataPath "$RUNNER_TEMP/peers-simulator-dd" -only-testing:ExtPeerMobileTests
)
ci_import_env

# Two apps of one App Group talking over Ext and losing each other when iOS ends the provider's
# background time, then another vendor's app waking the provider through the user's service
# (examples/mobile-peers/ios)
(
EXT_IOS_SIMULATOR="$device" scripts/mobile-peers-ios.sh
)
ci_import_env

# Two apps that share nothing, calling each other by Universal Links on a domain this Mac stands in
# for (examples/mobile-peers/handoff/ios), on an iPhone it makes for the run's CA
(
scripts/mobile-peers-handoff-ios.sh
)
ci_import_env
