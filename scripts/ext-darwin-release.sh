#!/usr/bin/env bash
# Stage a release of the Apple SDK (plugin, web, clipboard, system, and network code) for one
# platform. The sources are pkg/ext-darwin's, and two packages are released from them:
#   --platform ios    ext-ios: the iOS and iOS Simulator slices, tagged ext-ios-v<version>, for dist/ext-ios
#   --platform macos  ext-macos: the macOS slice, tagged ext-macos-v<version>, for dist/ext-macos
# Both export the same module names (ExtWeb, ExtSurface, ...), so an app depends on one of them.
# SwiftPM resolves a package from a repository root and this monorepo's root is not a package, so
# a release is two pieces:
#   1. CExtPledge.xcframework.zip and CExtLedger.xcframework.zip, the plugin
#      engine and C ledger for the platform's slices, attached to the release, and
#   2. a distribution package (Package.swift plus the Swift sources) that declares only that
#      platform and whose binary targets point at those archives by URL and checksum, to publish at
#      the root of the package's dist/ branch (scripts/dist-branch.sh), where SwiftPM can resolve it.
# This script builds both under dist/ext-<platform>-<version>/ and checks the distribution package
# builds against the archives. It publishes nothing. It leaves the platform's xcframeworks in
# pkg/ext-darwin/Frameworks, where the release build's tests use them; run
# both xcframework build scripts without --platform to get every slice back for development.
#
# What only makes sense on macOS ships only in ext-macos: the ExtFramesGuest executable, a
# JSON-line guest a host starts as a process, which iOS cannot do.
#
# CExtPledge compiles in the engine's vendored code, the yyjson parser (MIT) and miniz's
# inflate decoder (MIT): their licenses are staged as yyjson-LICENSE and miniz-LICENSE beside
# the archives and in the package's LICENSES/ directory, and ship with any binary that links it.
#
# --with-wamr also stages the optional WAMR host: CExtWamr.xcframework.zip, a second release
# asset, and the ExtWasmWamr product in the distribution package. WAMR is Apache-2.0 with the
# LLVM exception: its license is staged as WAMR-LICENSE beside the archives and in the package's
# LICENSES/ directory, and must ship with any binary that links it. Without the flag the package
# carries neither the product nor its sources.
# Usage: scripts/ext-darwin-release.sh --platform ios|macos [--with-wamr] <version, for example 0.1.0>
set -euo pipefail
cd "$(dirname "$0")/.."
usage='usage: scripts/ext-darwin-release.sh --platform ios|macos [--with-wamr] <version>'
platform=""
with_wamr=""
while [[ $# -gt 1 ]]; do
  case "$1" in
    --platform) platform="${2:?$usage}"; shift 2 ;;
    --with-wamr) with_wamr=1; shift ;;
    *) echo "$usage" >&2; exit 2 ;;
  esac
done
version="${1:?$usage}"
case "$platform" in
  ios) platforms='[.iOS(.v13)]' ;;
  macos) platforms='[.macOS(.v12)]' ;;
  *) echo "$usage" >&2; exit 2 ;;
esac
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo 'version must look like 0.1.0' >&2; exit 2; }
[[ "$(uname -s)" == Darwin ]] || { echo 'needs macOS and Xcode' >&2; exit 1; }
name="ext-$platform"
tag="$name-v$version"
repository="${EXT_REPOSITORY:-webong/ext}"
sdk=pkg/ext-darwin
out="dist/$name-$version"
rm -rf "$out"
mkdir -p "$out"

./scripts/plugin-mobile-assets.sh --check
./scripts/ext-darwin-xcframework.sh --platform "$platform" >/dev/null
./scripts/ext-darwin-ledger-xcframework.sh --platform "$platform" >/dev/null
( cd "$sdk/Frameworks" && ditto -c -k --sequesterRsrc --keepParent CExtPledge.xcframework "../../../$out/CExtPledge.xcframework.zip" )
( cd "$sdk/Frameworks" && ditto -c -k --sequesterRsrc --keepParent CExtLedger.xcframework "../../../$out/CExtLedger.xcframework.zip" )
checksum="$(swift package compute-checksum "$out/CExtPledge.xcframework.zip")"
ledger_checksum="$(swift package compute-checksum "$out/CExtLedger.xcframework.zip")"
vendored=(yyjson-LICENSE miniz-LICENSE)
for license in "${vendored[@]}"; do cp "$sdk/Frameworks/$license" "$out/$license"; done
url="https://github.com/$repository/releases/download/$tag/CExtPledge.xcframework.zip"
ledger_url="https://github.com/$repository/releases/download/$tag/CExtLedger.xcframework.zip"
wamr_checksum=""
wamr_url="https://github.com/$repository/releases/download/$tag/CExtWamr.xcframework.zip"
if [[ -n "$with_wamr" ]]; then
  ./scripts/ext-darwin-wamr-xcframework.sh --platform "$platform" >/dev/null
  ( cd "$sdk/Frameworks" && ditto -c -k --sequesterRsrc --keepParent CExtWamr.xcframework "../../../$out/CExtWamr.xcframework.zip" )
  wamr_checksum="$(swift package compute-checksum "$out/CExtWamr.xcframework.zip")"
  cp "$sdk/Frameworks/WAMR-LICENSE" "$out/WAMR-LICENSE"
fi

# The distribution package: the manifest with the binary target by URL and checksum.
dist="$out/package"
mkdir -p "$dist"
cp -RL "$sdk/Sources" "$dist/Sources"
for source in BundleRunner BundleServer BundleAssets; do
  [[ -f "$dist/Sources/ExtWebKit/$source.swift" ]] || { echo "distribution is missing $source" >&2; exit 1; }
done
[[ -f "$dist/Sources/ExtWeb/BundlePolicy.swift" ]] || { echo 'distribution is missing BundlePolicy' >&2; exit 1; }
[[ -f "$dist/Sources/ExtPackageStore/PackageStore.swift" ]] || { echo 'distribution is missing ExtPackageStore' >&2; exit 1; }
[[ -f "$dist/Sources/ExtPackageStore/ArchiveDownloader.swift" ]] || { echo 'distribution is missing the archive downloader' >&2; exit 1; }
[[ -f "$dist/Sources/ExtPeerMobile/HandoffPeer.swift" ]] || { echo 'distribution is missing ExtPeerMobile' >&2; exit 1; }
[[ -f "$dist/Sources/ExtWasmWebView/WebViewPluginHost.swift" ]] || { echo 'distribution is missing ExtWasmWebView' >&2; exit 1; }
[[ -f "$dist/Sources/ExtWebWorkspacePeer/AppWebViewHost.swift" ]] || { echo 'distribution is missing ExtWebWorkspacePeer' >&2; exit 1; }
[[ -f "$dist/Sources/ExtHost/SocketHost.swift" ]] || { echo 'distribution is missing ExtHost' >&2; exit 1; }
[[ -f "$dist/Sources/ExtHost/HostEventStream.swift" ]] || { echo 'distribution is missing ExtHost event streams' >&2; exit 1; }
[[ -f "$dist/Sources/ExtGuest/EventStreams.swift" ]] || { echo 'distribution is missing ExtGuest event streams' >&2; exit 1; }
[[ -f "$dist/Sources/ExtGuest/Guest.swift" ]] || { echo 'distribution is missing ExtGuest' >&2; exit 1; }
[[ -f "$dist/Sources/ExtPeer/PeerService.swift" ]] || { echo 'distribution is missing ExtPeer' >&2; exit 1; }
[[ -f "$dist/Sources/ExtClipboard/Clipboard.swift" ]] || { echo 'distribution is missing ExtClipboard' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/Surface.swift" ]] || { echo 'distribution is missing ExtSurface' >&2; exit 1; }
[[ -f "$dist/Sources/ExtHostResources/Resources.swift" ]] || { echo 'distribution is missing ExtHostResources resources' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/Accessibility.swift" ]] || { echo 'distribution is missing ExtSurface accessibility observation' >&2; exit 1; }
[[ -f "$dist/Sources/ExtNetwork/Network.swift" ]] || { echo 'distribution is missing ExtNetwork' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/AccessibilityControl.swift" ]] || { echo 'distribution is missing ExtSurface accessibility control' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/DisplayPointer.swift" ]] || { echo 'distribution is missing display pointer sessions' >&2; exit 1; }
[[ -f "$dist/Sources/ExtPointerPeer/DisplayPointerHost.swift" ]] || { echo 'distribution is missing the scoped pointer peer' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/AppleEvent.swift" ]] || { echo 'distribution is missing ExtSurface Apple events' >&2; exit 1; }
[[ -f "$dist/Sources/ExtAppleEventPeer/AppleEventCommandHost.swift" ]] || { echo 'distribution is missing the typed Apple Event peer' >&2; exit 1; }
[[ -f "$dist/Sources/ExtAudio/AudioPlayback.swift" ]] || { echo 'distribution is missing ExtAudio playback' >&2; exit 1; }
[[ -f "$dist/Sources/ExtShare/KeyboardExtension.swift" ]] || { echo 'distribution is missing ExtShare keyboard extension' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/MediaCapture.swift" ]] || { echo 'distribution is missing ExtSurface media capture' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/Permission.swift" ]] || { echo 'distribution is missing ExtSurface permission' >&2; exit 1; }
[[ -f "$dist/Sources/ExtShare/ShareExtension.swift" ]] || { echo 'distribution is missing ExtShare share extension' >&2; exit 1; }
[[ -f "$dist/Sources/ExtSurface/SurfaceControl.swift" ]] || { echo 'distribution is missing ExtSurface surface control' >&2; exit 1; }
rm -rf "$dist/Sources/ExtConformanceFixture"
[[ "$platform" == macos ]] || rm -rf "$dist/Sources/ExtFramesGuest"
cp "$sdk/README.md" "$dist/README.md"
cp "$sdk/APPLE_EVENT_PEER.md" "$dist/APPLE_EVENT_PEER.md"
cp LICENSE "$dist/LICENSE"
mkdir -p "$dist/LICENSES"
for license in "${vendored[@]}"; do cp "$out/$license" "$dist/LICENSES/$license"; done
if [[ -n "$with_wamr" ]]; then
  cp "$out/WAMR-LICENSE" "$dist/LICENSES/WAMR-LICENSE"
else
  rm -rf "$dist/Sources/ExtWasmWamr"
fi
python3 - "$sdk/Package.swift" "$dist/Package.swift" "$url" "$checksum" "$ledger_url" "$ledger_checksum" "$wamr_url" "$wamr_checksum" "$platform" "$platforms" <<'PY'
import re, sys
source, target, url, checksum, ledger_url, ledger_checksum, wamr_url, wamr_checksum, platform, platforms = sys.argv[1:11]
text = open(source).read()
# One platform per release: ext-ios declares iOS, ext-macos declares macOS.
development = 'platforms: [.macOS(.v12), .iOS(.v13)],'
if development not in text:
    raise SystemExit('the development manifest no longer has the expected platforms')
text = text.replace(development, f'platforms: {platforms},')
local = '.binaryTarget(name: "CExtPledge", path: "Frameworks/CExtPledge.xcframework")'
if local not in text:
    raise SystemExit('the development manifest no longer has the expected binary target')
text = text.replace(local, f'.binaryTarget(name: "CExtPledge", url: "{url}", checksum: "{checksum}")')
ledger_local = '.binaryTarget(name: "CExtLedger", path: "Frameworks/CExtLedger.xcframework")'
if ledger_local not in text:
    raise SystemExit('the development manifest no longer has the expected ledger target')
text = text.replace(ledger_local, f'.binaryTarget(name: "CExtLedger", url: "{ledger_url}", checksum: "{ledger_checksum}")')
# The WAMR host is opt-in. The development manifest enables it when a local xcframework exists;
# a release either pins it by URL and checksum or leaves it out entirely.
text = re.sub(r'// The WAMR host is opt-in.*?\nlet withWamr[^\n]*\n\n', '', text, flags=re.S)
text = text.replace('import Foundation\n', '')
block = re.search(r'\nif withWamr \{.*?\n\}\n', text, flags=re.S)
if not block:
    raise SystemExit('the development manifest no longer has the expected WAMR block')
if wamr_checksum:
    pinned = block.group(0).replace('if withWamr {', 'do {')
    pinned = pinned.replace('.binaryTarget(name: "CExtWamr", path: "Frameworks/CExtWamr.xcframework")',
                            f'.binaryTarget(name: "CExtWamr", url: "{wamr_url}", checksum: "{wamr_checksum}")')
    text = text.replace(block.group(0), pinned)
else:
    text = text.replace(block.group(0), '')
# Drop what only the repository's own tree can use: the tests, which read src/ctx/web and the
# engine, and the conformance fixture, which is not part of the SDK.
text = re.sub(r'\n\s*\.testTarget\([^\n]*\),', '', text)
text = re.sub(r'\n\s*\.library\(name: "ExtConformanceFixture"[^\n]*\n', '\n', text)
text = re.sub(r'\n\s*\.target\(name: "ExtConformanceFixture"[^\n]*\),', '', text)
# The frames guest is a process a host starts: it ships only for macOS.
if platform != 'macos':
    text = re.sub(r'\n\s*\.executable\(name: "ExtFramesGuest"[^\n]*\n', '\n', text)
    text = re.sub(r'\n\s*\.executableTarget\(name: "ExtFramesGuest"[^\n]*\),', '', text)
for gone in ('ExtConformanceFixture',) + (() if platform == 'macos' else ('ExtFramesGuest',)):
    if f'"{gone}"' in text:
        raise SystemExit(f'the release manifest still names {gone}')
text = re.sub(r'// Development manifest\..*?\n(?=let package)', f'// Release manifest of ext-{platform}, generated by scripts/ext-darwin-release.sh. The binary\n// target is the published engine archive, pinned by checksum.\n', text, flags=re.S)
open(target, 'w').write(text)
PY

# Prove the staged package builds. The archive is on a release that does not exist
# yet, so build a copy whose binary target is the unzipped local xcframework.
verify="$(mktemp -d "${TMPDIR:-/tmp}/$name-release.XXXXXX")"
trap 'rm -rf "$verify"' EXIT
cp -R "$dist/Sources" "$verify/Sources"
ditto -x -k "$out/CExtPledge.xcframework.zip" "$verify/Frameworks"
ditto -x -k "$out/CExtLedger.xcframework.zip" "$verify/Frameworks"
sed -E "s#\.binaryTarget\(name: \"CExtPledge\", url: \"[^\"]*\", checksum: \"[^\"]*\"\)#.binaryTarget(name: \"CExtPledge\", path: \"Frameworks/CExtPledge.xcframework\")#" "$dist/Package.swift" >"$verify/Package.swift"
sed -i '' -E "s#\.binaryTarget\(name: \"CExtLedger\", url: \"[^\"]*\", checksum: \"[^\"]*\"\)#.binaryTarget(name: \"CExtLedger\", path: \"Frameworks/CExtLedger.xcframework\")#" "$verify/Package.swift"
if [[ -n "$with_wamr" ]]; then
  ditto -x -k "$out/CExtWamr.xcframework.zip" "$verify/Frameworks"
  sed -i '' -E "s#\.binaryTarget\(name: \"CExtWamr\", url: \"[^\"]*\", checksum: \"[^\"]*\"\)#.binaryTarget(name: \"CExtWamr\", path: \"Frameworks/CExtWamr.xcframework\")#" "$verify/Package.swift"
fi
if [[ "$platform" == macos ]]; then
  swift build --disable-sandbox --package-path "$verify" >/dev/null
else
  for destination in 'generic/platform=iOS' 'generic/platform=iOS Simulator'; do
    (cd "$verify" && xcodebuild build -quiet -scheme Ext-Package -destination "$destination" \
      -derivedDataPath "$verify/.derived" >/dev/null)
  done
fi

echo "package   $name"
echo "version   $version"
echo "tag       $tag"
echo "archive   $out/CExtPledge.xcframework.zip"
echo "ledger    $out/CExtLedger.xcframework.zip"
echo "checksum  $checksum"
echo "url       $url"
echo "licenses  $out/yyjson-LICENSE $out/miniz-LICENSE"
if [[ -n "$with_wamr" ]]; then
  echo "wamr      $out/CExtWamr.xcframework.zip"
  echo "wamr sum  $wamr_checksum"
  echo "license   $out/WAMR-LICENSE"
fi
echo "package   $dist (builds against the archive)"
