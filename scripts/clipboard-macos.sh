#!/usr/bin/env bash
# Build the macOS clipboard Ext resource guest and exercise it through the C
# Ext host API. The client test uses only Ext; the guest owns the native bridge.
set -euo pipefail
if [[ $# -ne 0 || "$(uname -s)" != Darwin ]]; then
  echo "usage: scripts/clipboard-macos.sh (macOS with Xcode)" >&2
  exit 2
fi
ext="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ext"
work="$(mktemp -d /tmp/ext-clipboard-macos.XXXXXX)"
trap 'rm -rf -- "$work"' EXIT

if [[ -z "${EXT_PLEDGE_LIBRARY:-}" ]]; then
  cmake -S lib/pledge -B "$work/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
  cmake --build "$work/plugin" --target ext_pledge_host_shared -j 4 >/dev/null
  export EXT_PLEDGE_LIBRARY="$work/plugin/libext_pledge_host.dylib"
fi
export CLANG_MODULE_CACHE_PATH="$work/clang"
export SWIFTPM_MODULECACHE_OVERRIDE="$work/clang"
mkdir -p "$work/clang"
for target in CExtEngine CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$target.xcframework/macos-arm64_x86_64" ]] || {
    if [[ "$target" == CExtEngine ]]; then
      scripts/ext-darwin-xcframework.sh --platform macos >/dev/null
    else
      scripts/ext-darwin-ledger-xcframework.sh --platform macos >/dev/null
    fi
  }
done
guest="pkg/ext-darwin/act/clipboard/Guest"
swift build --disable-sandbox --package-path "$guest" --scratch-path "$work/swift" --manifest-cache local -c release --product ExtClipboardGuest >/dev/null
swift_bin="$(swift build --disable-sandbox --package-path "$guest" --scratch-path "$work/swift" --manifest-cache local -c release --product ExtClipboardGuest --show-bin-path)"
case "$(uname -m)" in
  arm64) guest_arch=arm64 ;;
  x86_64) guest_arch=amd64 ;;
  *) echo 'unsupported macOS guest architecture' >&2; exit 1 ;;
esac
package="$work/system.clipboard.macos"
python3 scripts/release/pack-resource-guest.py "$guest/ext.json" "$swift_bin/ExtClipboardGuest" "$package" darwin "$guest_arch"

export EXT_MACOS_CLIPBOARD_PACKAGE="$package"
export GOWORK="$ext/go.work"
go version
swift --version
go test ./tests/crosslang -count=1 -run '^TestClipboardNativeGuestThroughExtHost$' -v
