#!/usr/bin/env bash
# Check a published SDK release the way a consumer gets it: download the release's assets from
# GitHub, verify them against its checksums.txt, then build (and where the host can, run) a
# project in a temporary directory outside this checkout that depends only on what was published.
# The consumer projects live in examples/published-consumer; nothing here reads pkg/ or lib/.
#
#   ext-ios-vX.Y.Z      SwiftPM from dist/ext-ios at exact X.Y.Z; tests on an iOS Simulator
#   ext-macos-vX.Y.Z    SwiftPM from dist/ext-macos at the commit of ext-macos-X.Y.Z; swift test
#   ext-android-vX.Y.Z  the released AAR from a flat repository; an R8-minified release build,
#                       and its instrumented test when a device is attached (adb devices)
#   ext-windows-vX.Y.Z  the released .nupkg files as a local NuGet source; builds anywhere,
#                       runs it on Windows
#
# Needs gh (authenticated), plus Xcode for Apple, the Android SDK, JDK 17 and Gradle 8 for Android
# (GRADLE=<path>, else gradle on PATH, else the newest 8.x in ~/.gradle/wrapper/dists), and the
# .NET 8 SDK for Windows. Publishes nothing.
# Usage: scripts/published-consumer.sh <tag> [--scoped-accessibility]
# The optional macOS check requires a release with the scoped ExtSurface API.
set -euo pipefail
cd "$(dirname "$0")/.."
usage='usage: scripts/published-consumer.sh <tag> [--scoped-accessibility]'
tag="${1:?$usage}"
scoped_accessibility="${2:-}"
if [[ $# -gt 2 || ( $# -eq 2 && ( "$scoped_accessibility" != --scoped-accessibility || "$tag" != ext-macos-v* ) ) ]]; then
  echo "$usage" >&2
  exit 2
fi
repo="${EXT_REPO:-webong/ext}"
templates="$PWD/examples/published-consumer"
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-published.XXXXXX")"
trap 'rm -rf "$work"' EXIT

sha256_check() {
  if command -v sha256sum >/dev/null; then sha256sum -c "$@"; else shasum -a 256 -c "$@"; fi
}

# The release's assets, verified. Every asset must be listed, and every listed file must match.
for attempt in 1 2 3; do
  gh release download "$tag" --repo "$repo" --dir "$work/assets" --clobber && break
  [[ $attempt -lt 3 ]] || exit 1
  sleep $((attempt * 5))
done
(
  cd "$work/assets"
  sha256_check checksums.txt
  for f in *; do
    [[ "$f" == checksums.txt || "$f" == *LICENSE ]] && continue
    grep -q "[ *]$f\$" checksums.txt || { echo "$f is not in checksums.txt" >&2; exit 1; }
  done
)
echo "verified $(($(wc -l <"$work/assets/checksums.txt"))) checksums of $tag"

swift_package() { # <dependency line>
  cp -R "$templates/swift" "$work/app"
  local accessibility_dependency=""
  if [[ -n "$scoped_accessibility" ]]; then
    mv "$work/app/ScopedAccessibilityTests.swift" "$work/app/Tests/PublishedCheckTests/"
    accessibility_dependency='.product(name: "ExtSurface", package: "ext"),'
  fi
  cat >"$work/app/Package.swift" <<EOF
// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "PublishedConsumer",
    platforms: [.iOS(.v13), .macOS(.v12)],
    dependencies: [
        $1
    ],
    targets: [
        .target(name: "PublishedCheck", dependencies: [
            .product(name: "ExtWeb", package: "ext"),
            .product(name: "ExtWebKit", package: "ext"),
        ]),
        .testTarget(name: "PublishedCheckTests", dependencies: [
            "PublishedCheck",
            $accessibility_dependency
        ]),
    ]
)
EOF
  # The binary targets the manifest pins must be the assets just verified.
  (cd "$work/app" && swift package resolve)
  manifest="$(find "$work/app/.build/checkouts" -maxdepth 2 -name Package.swift | head -1)"
  sums="$(for z in "$work/assets"/*.xcframework.zip; do shasum -a 256 "$z" | cut -d' ' -f1; done)"
  for sum in $(grep -o 'checksum: "[0-9a-f]*"' "$manifest" | cut -d'"' -f2); do
    grep -qx "$sum" <<<"$sums" || { echo "the manifest pins checksum $sum, which no release asset has" >&2; exit 1; }
  done
  echo "the manifest pins $(grep -c 'checksum: "' "$manifest") of the verified xcframeworks"
}

case "$tag" in
  ext-ios-v*)
    version="${tag#ext-ios-v}"
    swift_package ".package(url: \"https://github.com/$repo\", exact: \"$version\")"
    device="$(xcrun simctl list devices available -j | python3 -c '
import json,sys
d=json.load(sys.stdin)["devices"]
print(next(x["udid"] for k,v in d.items() if "iOS" in k for x in v if x["name"].startswith("iPhone")))')"
    (cd "$work/app" && xcodebuild test -scheme PublishedConsumer-Package -destination "platform=iOS Simulator,id=$device" -quiet)
    ;;
  ext-macos-v*)
    version="${tag#ext-macos-v}"
    read -r kind commit < <(gh api "repos/$repo/git/ref/tags/ext-macos-$version" -q '"\(.object.type) \(.object.sha)"')
    [[ "$kind" == commit ]] || commit="$(gh api "repos/$repo/git/tags/$commit" -q .object.sha)"
    swift_package ".package(url: \"https://github.com/$repo\", revision: \"$commit\")"
    (cd "$work/app" && swift test)
    ;;
  ext-android-v*)
    version="${tag#ext-android-v}"
    sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
    gradle="${GRADLE:-$(command -v gradle || { find "$HOME/.gradle/wrapper/dists" -type f -path '*/gradle-8.*/bin/gradle' 2>/dev/null || true; } | sort -V | tail -1)}"
    [[ -x "$gradle" ]] || { echo 'need Gradle 8: set GRADLE or put gradle on PATH' >&2; exit 1; }
    cp -R "$templates/android" "$work/app"
    printf 'sdk.dir=%s\n' "$sdk" >"$work/app/local.properties"
    args=(-p "$work/app" -PaarDir="$work/assets" -PaarName="ext-android-$version" --no-daemon --console=plain -q)
    "$gradle" "${args[@]}" assembleRelease assembleReleaseAndroidTest
    if [[ -n "$("$sdk/platform-tools/adb" devices | awk 'NR>1 && $2=="device"')" ]]; then
      "$gradle" "${args[@]}" connectedReleaseAndroidTest
    else
      echo 'no device attached: built the minified app, did not run it'
    fi
    ;;
  ext-windows-v*)
    version="${tag#ext-windows-v}"
    cp -R "$templates/dotnet" "$work/app"
    # dotnet is a native Windows program: give it Windows paths when run from Git Bash.
    native="$work"
    if command -v cygpath >/dev/null; then native="$(cygpath -m "$work")"; fi
    cat >"$work/app/nuget.config" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<configuration>
  <packageSources>
    <clear />
    <add key="release" value="$native/assets" />
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json" />
  </packageSources>
  <packageSourceMapping>
    <packageSource key="release"><package pattern="EXT.IO.*" /></packageSource>
    <packageSource key="nuget.org"><package pattern="*" /></packageSource>
  </packageSourceMapping>
</configuration>
EOF
    export NUGET_PACKAGES="$native/nuget"
    dotnet build "$native/app/PublishedConsumer.csproj" -c Release -p:ExtVersion="$version" -nologo -v q
    if [[ "$(uname -s)" == MINGW* || "$(uname -s)" == MSYS* || "${OS:-}" == Windows_NT ]]; then
      dotnet run --project "$native/app/PublishedConsumer.csproj" -c Release --no-build -p:ExtVersion="$version"
    else
      echo 'not Windows: built against the published packages, did not run'
    fi
    ;;
  *) echo "no consumer check for $tag" >&2; exit 2 ;;
esac
echo "published consumer check passed: $tag"
