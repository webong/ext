#!/usr/bin/env bash
# Run the mobile peer transports (handoff and paired session) between the Swift and Java SDKs in
# every direction, each with itself too (scripts/check-mobile-peer-interop.py).
# Needs macOS, Xcode, a JDK and the Apple SDK's frameworks (scripts/ext-darwin-xcframework.sh and
# scripts/ext-darwin-ledger-xcframework.sh). Usage: scripts/mobile-peer-interop.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo "mobile-peer-interop.sh needs macOS and Xcode" >&2; exit 1; }
for target in CExtPledge CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$target.xcframework/macos-arm64_x86_64" ]] || {
    echo "Build the Apple SDK with scripts/ext-darwin-xcframework.sh and scripts/ext-darwin-ledger-xcframework.sh first." >&2
    exit 1
  }
done
if [[ -n "${1:-}" ]]; then
  build="$1"
  mkdir -p "$build"
else
  build="$(mktemp -d "${TMPDIR:-/tmp}/ext-mobile-peer.XXXXXX")"
  trap 'rm -rf -- "$build"' EXIT
fi
build="$(cd "$build" && pwd -P)"

scripts/ext-android.sh "$build/java" >/dev/null
export CLANG_MODULE_CACHE_PATH="$build/clang"
export SWIFTPM_MODULECACHE_OVERRIDE="$build/clang"
swift_build=(swift build --package-path tests/crosslang/testdata/peer-swift
  --scratch-path "$build/swift" --manifest-cache local -j 4)
"${swift_build[@]}" --product MobilePeerDriver
swift_bin="$("${swift_build[@]}" --show-bin-path)"
PYTHONDONTWRITEBYTECODE=1 python3 scripts/check-mobile-peer-interop.py \
  --driver swift "$swift_bin/MobilePeerDriver" \
  --driver java "$build/java/ext-java-mobile-peer"
