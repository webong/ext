#!/usr/bin/env bash
# Run the shared cases with Swift and Go. Extra --sdk, --driver, --reference
# and --jobs arguments go directly to the shared runner.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo "peer-cases-macos.sh needs macOS and Xcode" >&2; exit 1; }
for target in CExtEngine CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$target.xcframework/macos-arm64_x86_64" ]] || {
    echo "Build the Apple SDK with scripts/ext-darwin-xcframework.sh and scripts/ext-darwin-ledger-xcframework.sh first." >&2
    exit 1
  }
done

if [[ -n "${EXT_PEER_BUILD_DIR:-}" ]]; then
  build="$EXT_PEER_BUILD_DIR"
  mkdir -p "$build"
else
  build="$(mktemp -d /tmp/ext-peer-cases.XXXXXX)"
  trap 'rm -rf -- "$build"' EXIT
fi
build="$(cd "$build" && pwd -P)"
if [[ -z "${EXT_PLUGIN_LIBRARY:-}" ]]; then
  cmake -S lib/plugin -B "$build/plugin" -DEXT_BUILD_SHARED=ON
  cmake --build "$build/plugin" --target ext_plugin_host_shared -j 4
  export EXT_PLUGIN_LIBRARY="$build/plugin/libext_plugin_host.dylib"
fi
if [[ -z "${EXT_LEDGER_LIBRARY:-}" ]]; then
  cmake -S lib/ledger -B "$build/ledger" -DEXT_LEDGER_SHARED=ON
  cmake --build "$build/ledger" --target ext_ledger_shared -j 4
  export EXT_LEDGER_LIBRARY="$build/ledger/libext_ledger.dylib"
fi

go build -o "$build/go-peer-cases" ./tests/crosslang/testdata/peer-driver
export CLANG_MODULE_CACHE_PATH="$build/clang"
export SWIFTPM_MODULECACHE_OVERRIDE="$build/clang"
swift_build=(swift build --package-path tests/crosslang/testdata/peer-swift
  --scratch-path "$build/swift-peer-cases" --manifest-cache local -j 4)
"${swift_build[@]}" --product PeerDriver
swift_bin="$("${swift_build[@]}" --show-bin-path)"
PYTHONDONTWRITEBYTECODE=1 python3 scripts/check-peer-cases.py --cases lib/plugin/testdata/v1/peer-cases.json \
  --driver go "$build/go-peer-cases" --sdk swift "$swift_bin/PeerDriver" "$@"
