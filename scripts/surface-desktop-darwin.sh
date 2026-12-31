#!/usr/bin/env bash
# Attaches the macOS surface guest to the desktop this runs on, and follows a window of its own there.
# It needs a logged-in session. It asks for no permission, and captures only where it already may.
#
#   surface-desktop-darwin.sh [--input]   also takes the focus and clicks, drags and scrolls in that window;
#                                         the program that runs it needs Accessibility
set -euo pipefail
cd "$(dirname "$0")/.."
for framework in CExtPledge:ext-darwin-xcframework CExtLedger:ext-darwin-ledger-xcframework; do
  [[ -d pkg/ext-darwin/Frameworks/${framework%%:*}.xcframework ]] || "scripts/${framework##*:}.sh" --platform macos
done
package=pkg/ext-darwin/act/capture/surface/Guest
work=$(mktemp -d "${TMPDIR:-/tmp}/ext-surface-desktop.XXXXXX")
trap 'rm -rf "$work"' EXIT
swiftc -o "$work/window" "$package/Tests/window.swift"
swift build --package-path "$package"
python3 "$package/Tests/test.py" "$(swift build --package-path "$package" --show-bin-path)/ExtSurfaceGuest" "$work/window" "$@"
