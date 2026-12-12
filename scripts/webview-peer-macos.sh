#!/usr/bin/env bash
# Exercise the Swift WebView peer from an independent Ext Go host on macOS.
set -euo pipefail
if [[ $# -ne 0 || "$(uname -s)" != Darwin ]]; then
  echo "usage: scripts/webview-peer-macos.sh (macOS with Xcode)" >&2
  exit 2
fi
ext="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ext"
example="$ext/examples/web/swift/peer-webview"
work="$(mktemp -d /tmp/ext-webview-peer.XXXXXX)"
trap 'rm -rf -- "$work"' EXIT

if [[ -z "${EXT_LEDGER_LIBRARY:-}" ]]; then
  cmake -S lib/ledger -B "$work/ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=OFF >/dev/null
  cmake --build "$work/ledger" --target ext_ledger_shared -j 4 >/dev/null
  export EXT_LEDGER_LIBRARY="$work/ledger/libext_ledger.dylib"
fi
if [[ -z "${EXT_PLUGIN_LIBRARY:-}" ]]; then
  cmake -S lib/plugin -B "$work/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
  cmake --build "$work/plugin" --target ext_plugin_host_shared -j 4 >/dev/null
  export EXT_PLUGIN_LIBRARY="$work/plugin/libext_plugin_host.dylib"
fi
for target in CExtEngine CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$target.xcframework/macos-arm64_x86_64" ]] || {
    echo "build the macOS XCFrameworks with scripts/ext-darwin-xcframework.sh --platform macos and scripts/ext-darwin-ledger-xcframework.sh --platform macos" >&2
    exit 1
  }
done

export GOWORK="$ext/go.work"
go build -o "$work/peer-go" ./examples/plugins/go/plugin-peer
go build -o "$work/local-guest" ./tests/crosslang/testdata/graph-guest
export CLANG_MODULE_CACHE_PATH="$work/clang"
export SWIFTPM_MODULECACHE_OVERRIDE="$work/clang"
swift_build=(swift build --package-path "$example" --scratch-path "$work/swift" --manifest-cache local --disable-sandbox -j 4)
"${swift_build[@]}" --product PeerWebViewFixture
swift_bin="$("${swift_build[@]}" --show-bin-path)"

export EXT_GO_PEER_FIXTURE="$work/peer-go"
export EXT_LOCAL_PEER_GUEST_FIXTURE="$work/local-guest"
export EXT_WEBVIEW_PEER_FIXTURE="$swift_bin/PeerWebViewFixture"
sw_vers -productVersion
go version
swift --version
go test ./tests/crosslang -count=1 -run '^TestExtAppOwnedWebViewPeer$' -v
