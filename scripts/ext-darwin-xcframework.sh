#!/usr/bin/env bash
# Build the shared C engine as an Apple xcframework for pkg/ext-darwin.
# macOS (arm64, x86_64) includes the host and its described live-peer ABI.
# iOS (arm64) and Simulator (arm64, x86_64) include the guest core and store.
# The optional CExtWamr framework supplies the remaining host objects on iOS.
# The engine compiles in the shared yyjson parser and miniz's inflate decoder.
# Their licenses go beside the framework as yyjson-LICENSE and
# miniz-LICENSE, the names lib/pledge's CMake install gives them, and must ship with any
# binary that links it.
# --platform ios builds only the iOS and iOS Simulator slices (what the ext-ios release ships),
# --platform macos only the macOS slice (ext-macos); the default, all, builds every slice for
# development and CI.
# Usage: scripts/ext-darwin-xcframework.sh [--platform ios|macos|all]
# Output: pkg/ext-darwin/Frameworks/CExtPledge.xcframework, yyjson-LICENSE, miniz-LICENSE
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo "ext-darwin-xcframework.sh needs macOS and Xcode" >&2; exit 1; }
platform=all
if [[ "${1:-}" == --platform ]]; then platform="${2:?--platform needs ios, macos or all}"; shift 2; fi
[[ $# -eq 0 ]] || { echo 'usage: scripts/ext-darwin-xcframework.sh [--platform ios|macos|all]' >&2; exit 2; }
case "$platform" in
  ios) groups=(ios iossim) ;;
  macos) groups=(macos) ;;
  all) groups=(macos ios iossim) ;;
  *) echo "unknown platform '$platform': ios, macos or all" >&2; exit 2 ;;
esac
engine=lib/pledge
util=util
out="${EXT_SWIFT_FRAMEWORKS:-pkg/ext-darwin/Frameworks}"
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-swift-xcframework.XXXXXX")"
trap 'rm -rf "$work"' EXIT

# Build the canonical macOS host, including the generated interface description.
# Its archive also provides the guest and store. Keep the existing library name
# for SwiftPM and consumers that link the xcframework's archive directly.
if [[ "$platform" == ios ]]; then
  cmake -S "$engine" -B "$work/gen" -DEXT_BUILD_HOST=OFF \
    -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)" >/dev/null
else
  cmake -S "$engine" -B "$work/gen" -G 'Unix Makefiles' -DEXT_BUILD_HOST=ON \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
    -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)" \
    -DCMAKE_OSX_ARCHITECTURES='arm64;x86_64' >/dev/null
  cmake --build "$work/gen" --target ext_pledge_host_static -j 4 >/dev/null
  mkdir -p "$work/macos"
  cp "$work/gen/libext_pledge_host_static.a" "$work/macos/libext_pledge_guest.a"
fi
# The iOS subset uses CMake's generated parser namespace too.
namespace="$work/gen/parser_namespace.h"
# The guest core, then the package store and what it stands on, and the addon's event streams. scripts/ext-darwin-wamr-xcframework.sh
# leaves out of CExtWamr every object named here, so keep the two lists together.
sources=(src/common.c src/wire.c src/progress.c src/reverse.c src/endpoint.c src/services.c src/guest.c src/pledge_sha256.c src/packages.c src/sandbox_rules.c
  ../../util/sha256/sha256.c ../../util/yyjson/yyjson.c
  src/fs_posix.c src/fs_write_posix.c src/random_posix.c src/integrity.c src/archive.c src/store.c src/event_streams.c)

# slice name | sdk | clang target
slices=(
  "ios-arm64|iphoneos|arm64-apple-ios13.0"
  "iossim-arm64|iphonesimulator|arm64-apple-ios13.0-simulator"
  "iossim-x86_64|iphonesimulator|x86_64-apple-ios13.0-simulator"
)
for slice in "${slices[@]}"; do
  IFS='|' read -r name sdk target <<<"$slice"
  [[ " ${groups[*]} " == *" ${name%%-*} "* ]] || continue
  mkdir -p "$work/$name"
  for source in "${sources[@]}"; do
    xcrun -sdk "$sdk" clang -target "$target" -std=c11 -O2 -Wall -Wextra -Werror \
      -DEXT_PLEDGE_HOST_BUILD -DEXT_PLEDGE_HOST_STATIC -fvisibility=hidden \
      -I"$engine/include" -I"$engine/src" -I"$engine/vendor" -I"$util/sha256" -I"$util/yyjson" -include "$namespace" \
      -c "$engine/$source" -o "$work/$name/$(basename "${source%.c}").o"
  done
  xcrun -sdk "$sdk" libtool -static -o "$work/$name/libext_pledge_guest.a" "$work/$name"/*.o
done

# One (universal) library per platform group.
libraries=()
for group in "${groups[@]}"; do
  if [[ "$group" != macos ]]; then
    mkdir -p "$work/$group"
    lipo -create "$work/$group"-*/libext_pledge_guest.a -output "$work/$group/libext_pledge_guest.a"
  fi
  libraries+=(-library "$work/$group/libext_pledge_guest.a" -headers "$work/Headers")
done

headers="$work/Headers"
mkdir -p "$headers"
cp "$engine/include/ext_pledge_host.h" "$engine/include/ext_pledge_author.h" "$engine/include/ext_pledge_guest.h" "$engine/include/ext_pledge_stream.h" "$engine/include/ext_pledge_surface.h" "$engine/wamr/ext_wamr.h" "$headers/"
cat >"$headers/module.modulemap" <<'MODULE'
module CExtPledge {
  header "ext_pledge_host.h"
  header "ext_pledge_author.h"
  header "ext_pledge_guest.h"
  header "ext_pledge_stream.h"
  header "ext_pledge_surface.h"
  export *
}
// The optional WAMR host (CExtWamr.xcframework) ships no headers of its own: two
// xcframeworks cannot ship the same header or module map. Its header and module are
// declared here, and the symbols exist only when that framework is linked.
module CExtWamr {
  header "ext_wamr.h"
  export *
}
MODULE

rm -rf "$out/CExtPledge.xcframework"
mkdir -p "$out"
xcodebuild -create-xcframework "${libraries[@]}" \
  -output "$out/CExtPledge.xcframework" >/dev/null
cp "$util/yyjson/LICENSE" "$out/yyjson-LICENSE"
cp "$engine/vendor/miniz/LICENSE" "$out/miniz-LICENSE"
echo "wrote $out/CExtPledge.xcframework"
