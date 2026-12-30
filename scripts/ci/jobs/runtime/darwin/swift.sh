#!/usr/bin/env bash
# runtime/darwin/swift: the iOS builds and Swift tests of native libraries, and the CoreML adapter (from xallet/tab, when EXT_ADAPTERS is given) through CTN.
# (Split out of what was runtime/native/native; the steps are unchanged.)
. "$(dirname "$0")/../../lib.sh"

# Generic iOS ExtSurface build
if [ "$RUNNER_OS" = macOS ]; then
(
cd pkg/ext-darwin/act/capture/surface
xcodebuild -scheme ExtSurface -destination 'generic/platform=iOS' -sdk iphoneos CODE_SIGNING_ALLOWED=NO build
)
ci_import_env
fi

# Generic iOS ExtHostResources, ExtShare and ExtAudio builds
if [ "$RUNNER_OS" = macOS ]; then
(
scripts/ext-darwin-xcframework.sh --platform all
scripts/ext-darwin-ledger-xcframework.sh --platform all
for package in act/share:ExtShare act/capture/audio:ExtAudio; do
  (cd "pkg/ext-darwin/${package%%:*}" && xcodebuild -scheme "${package##*:}" -destination 'generic/platform=iOS' -sdk iphoneos CODE_SIGNING_ALLOWED=NO build)
done
(cd pkg/ext-darwin && xcodebuild -scheme Ext-Package -destination 'generic/platform=iOS' -sdk iphoneos CODE_SIGNING_ALLOWED=NO build)
)
ci_import_env
fi

# iOS Simulator: the mobile peers, whose App Group sockets and app lifecycle differ from macOS
if [ "$RUNNER_OS" = macOS ]; then
(
set -euo pipefail
# The frameworks were built for every platform by the step above. Pick an installed iPhone simulator.
device="$(xcrun simctl list devices available | grep -m1 -E 'iPhone' | sed -E 's/^ *(.*) \(([0-9A-F-]{36})\).*/\2/')"
[[ -n "$device" ]] || { echo 'no iPhone simulator is installed' >&2; exit 1; }
cd pkg/ext-darwin
xcodebuild test -scheme Ext-Package -destination "platform=iOS Simulator,id=$device" -only-testing:ExtPeerMobileTests
)
ci_import_env
fi

# iOS Simulator: two apps of one App Group talking over Ext, and losing each other when iOS ends
# the provider's background time (examples/mobile-peers/ios)
if [ "$RUNNER_OS" = macOS ]; then
(
set -euo pipefail
command -v xcodegen >/dev/null || brew install xcodegen
scripts/mobile-peers-ios.sh
# Two apps that share nothing, calling each other by Universal Links on a domain this Mac stands in
# for (examples/mobile-peers/handoff/ios)
scripts/mobile-peers-handoff-ios.sh
)
ci_import_env
fi

# Generic iOS ExtNetwork build
if [ "$RUNNER_OS" = macOS ]; then
(
cd pkg/ext-darwin/net
xcodebuild -scheme ExtNetwork -destination 'generic/platform=iOS' -sdk iphoneos CODE_SIGNING_ALLOWED=NO build
)
ci_import_env
fi

# Swift tests (ExtSurface)
if [ "$RUNNER_OS" = macOS ]; then
(
cd pkg/ext-darwin/act/capture/surface
swift test
)
ci_import_env
fi

# Swift tests (ExtShare, ExtAudio, ExtDesktop and the clipboard; runtime/swift runs the whole pkg/ext-darwin package, ExtHostResources included)
if [ "$RUNNER_OS" = macOS ]; then
(
for package in act/share act/capture/audio act/desktop; do
  swift test --package-path "pkg/ext-darwin/$package"
done
swift build --package-path pkg/ext-darwin/act/desktop/Guest
swift test --package-path pkg/ext-darwin/act/clipboard
scripts/clipboard-macos.sh
scripts/audio-macos.sh
scripts/pointer-provider.sh
)
ci_import_env
fi

# Swift tests (ExtNetwork)
if [ "$RUNNER_OS" = macOS ]; then
(
cd pkg/ext-darwin/net
swift test
)
ci_import_env
fi

# Swift tests (ExtML)
if [ "$RUNNER_OS" = macOS ]; then
(
cd pkg/ext-darwin/int/model
swift test
)
ci_import_env
fi

# Validate native CoreML guest through CTN (when an adapter repository's workflow supplies EXT_ADAPTERS)
if [ "$RUNNER_OS" = macOS ] && [ -n "${EXT_ADAPTERS:-}" ]; then
(
guest="$(mktemp -d "$RUNNER_TEMP/coreml-adapter.XXXXXX")"
cp "$EXT_ADAPTERS/coreml/Package.swift" "$EXT_ADAPTERS/coreml/Package.resolved" "$guest/"
cp -RL "$EXT_ADAPTERS/coreml/Sources" "$guest/"
swift build --product ext-coreml-guest --package-path "$guest"
EXT_COREML_GUEST_BINARY="$guest/.build/debug/ext-coreml-guest" go test ./src/ctn/internal/app -run '^TestModelRunThroughCoreMLGuest$' -count=1
)
ci_import_env
fi
