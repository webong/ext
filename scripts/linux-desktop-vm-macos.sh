#!/usr/bin/env bash
# Boots desktop VMs of an image that scripts/linux-desktop-vm.sh built with foot and xterm, through the
# macOS guest (pkg/ext-darwin/act/desktop/Guest), and drives them. Requires a Mac that can run VMs, so
# CI's hosted runners don't run it.
#
#   linux-desktop-vm-macos.sh IMAGE   IMAGE is the directory that holds kernel and disk.img
set -euo pipefail
[[ $# -eq 1 && -f $1/kernel && -f $1/disk.img ]] || { echo 'usage: linux-desktop-vm-macos.sh IMAGE' >&2; exit 2; }
image=$(cd "$1" && pwd)
cd "$(dirname "$0")/.."
for framework in CExtPledge:ext-darwin-xcframework CExtLedger:ext-darwin-ledger-xcframework; do
  [[ -d pkg/ext-darwin/Frameworks/${framework%%:*}.xcframework ]] || "scripts/${framework##*:}.sh" --platform macos
done
package=pkg/ext-darwin/act/desktop/Guest
swift build --package-path "$package"
guest=$(swift build --package-path "$package" --show-bin-path)/ExtDesktopGuest
codesign --force --sign - --entitlements "$package/entitlements.plist" "$guest"
EXT_DESKTOP_LINUX_KERNEL=$image/kernel EXT_DESKTOP_LINUX_DISK=$image/disk.img python3 "$package/test.py" "$guest"
