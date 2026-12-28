#!/usr/bin/env bash
# Build and run an Objective-C program against pkg/ext-darwin through its EXT*
# facades and the ext_pledge_guest_* C ABI. Set EXT_RUST_WASM_GUEST to also check the web-view
# host (the Rust shared example built for wasm32-wasip1).
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo 'ext-darwin-objc.sh needs macOS and Xcode' >&2; exit 1; }
scripts/ext-darwin-xcframework.sh >/dev/null
scripts/ext-darwin-ledger-xcframework.sh >/dev/null
sdk=pkg/ext-darwin
swift build --package-path "$sdk" >/dev/null
build="$(swift build --package-path "$sdk" --show-bin-path)"
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-objc.XXXXXX")"
trap 'rm -rf "$work"' EXIT
objects=()
for target in ExtGuest ExtGuestABI ExtWasmWebView CExtGuestShim; do
  while IFS= read -r object; do objects+=("$object"); done < <(find "$build/$target.build" -name '*.o')
done
# The Swift-generated headers (<Target>-Swift.h) sit beside each target's objects with older
# toolchains and elsewhere in the build tree with newer ones (Xcode 26 on macOS 26), so each is found
# wherever this toolchain put it.
headers=()
for target in ExtGuest ExtGuestABI ExtWasmWebView; do
  header="$(find "$build/.." -name "$target-Swift.h" -print -quit 2>/dev/null)"
  [[ -n "$header" ]] || { echo "no $target-Swift.h under $build/.." >&2; exit 1; }
  headers+=(-I "$(dirname "$header")")
done
# Swift objects auto-link compatibility libraries that live in the toolchain.
toolchain_swift="$(dirname "$(xcrun -f swiftc)")/../lib/swift/macosx"
sdk_path="$(xcrun --sdk macosx --show-sdk-path)"
xcrun --sdk macosx clang -isysroot "$sdk_path" -fobjc-arc -fmodules -Wall -Wextra -Werror -Wno-unused-parameter \
  "${headers[@]}" \
  "$sdk/Tests/ObjC/main.m" "${objects[@]}" "$sdk/Frameworks/CExtPledge.xcframework/macos-arm64_x86_64/libext_pledge_guest.a" \
  -framework Foundation -framework WebKit -L/usr/lib/swift -L"$sdk_path/usr/lib/swift" -L"$toolchain_swift" \
  -Wl,-rpath,/usr/lib/swift -o "$work/objc-check"
"$work/objc-check"
