#!/usr/bin/env bash
# Test the Android SDK the way an app consumes it: stage the AAR with ext-android-release.sh,
# build examples/android-consumer against it (a flat local repository, R8 on, minified release),
# and run its instrumented tests on an emulator or device. It checks what the in-repo tests
# cannot: packaged libraries per ABI, minSdk and manifest merging, Java 17 desugaring, and that
# R8 does not strip what the AAR's native code calls. Publishes nothing.
# Needs the Android SDK (platform 34, build-tools, NDK), JDK 17, cargo with wasm32-wasip1, and
# Gradle (GRADLE=<path>, else `gradle` on PATH, else the newest 8.x in ~/.gradle/wrapper/dists).
# Downloads the Android Gradle Plugin and androidx.test from Google/Maven on first use.
# --aar <path> tests that exact file instead of building one, so a release gates what it ships;
# its name must be ext-android[-wamr]-<version>.aar.
# --require-webview-peer requires the positive isolated-world check on a capable provider.
# --require-webview-timing requires positive document-end and idle checks on a capable provider.
# Usage: scripts/ext-android-consumer.sh [--with-wamr] [--aar <path>] [--require-webview-peer] [--require-webview-timing]
set -euo pipefail
cd "$(dirname "$0")/.."
with_wamr=""
given_aar=""
require_webview_peer=""
require_webview_timing=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --with-wamr) with_wamr=1; shift ;;
    --aar) given_aar="${2:?--aar needs a path}"; shift 2 ;;
    --require-webview-peer) require_webview_peer=1; shift ;;
    --require-webview-timing) require_webview_timing=1; shift ;;
    *) echo "unknown argument $1" >&2; exit 2 ;;
  esac
done
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
export ANDROID_HOME="$sdk"
adb="$sdk/platform-tools/adb"
gradle="${GRADLE:-$(command -v gradle || { find "$HOME/.gradle/wrapper/dists" -type f -path '*/gradle-8.*/bin/gradle' 2>/dev/null || true; } | sort -V | tail -1)}"
[[ -x "$gradle" ]] || { echo 'need Gradle: set GRADLE or put gradle on PATH' >&2; exit 1; }
version=0.0.1
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-android-consumer.XXXXXX")"
emulator_pid=""
cleanup() {
  "$adb" uninstall dev.ext.consumer >/dev/null 2>&1 || true
  "$adb" uninstall dev.ext.consumer.test >/dev/null 2>&1 || true
  if [[ -n "$emulator_pid" ]]; then "$adb" emu kill >/dev/null 2>&1 || kill "$emulator_pid" 2>/dev/null || true; fi
  rm -rf "$work"
}
trap cleanup EXIT

# The AAR in a repository of its own: the one given, or one staged by the release script.
mkdir -p "$work/aar"
if [[ -n "$given_aar" ]]; then
  [[ -f "$given_aar" ]] || { echo "no AAR at $given_aar" >&2; exit 2; }
  aar_name="$(basename "$given_aar" .aar)"
  cp "$given_aar" "$work/aar/"
else
  scripts/ext-android-release.sh ${with_wamr:+--with-wamr} "$version" >/dev/null
  aar_name="ext-android-${with_wamr:+wamr-}$version"
  cp "dist/ext-android-$version/$aar_name.aar" "$work/aar/"
  rm -f "dist/ext-android-$version/$aar_name.aar"
  rmdir "dist/ext-android-$version" 2>/dev/null || true
fi

# The Wasm ABI module the host tests run.
CARGO_TARGET_DIR="$work/cargo" cargo build --release --locked \
  --manifest-path pkg/ext-rust/Cargo.toml --target wasm32-wasip1 --example shared
cp -R examples/android-consumer "$work/app"
mkdir -p "$work/app/app/src/main/assets"
cp "$work/cargo/wasm32-wasip1/release/examples/shared.wasm" "$work/app/app/src/main/assets/wasm-guest.wasm"
printf 'sdk.dir=%s\n' "$sdk" >"$work/app/local.properties"

# A device: the one running, or a headless AVD started for this run.
if [[ -z "$("$adb" devices | awk 'NR>1 && $2=="device"')" ]]; then
  avd="${EXT_ANDROID_AVD:-$("$sdk/emulator/emulator" -list-avds | head -1)}"
  [[ -n "$avd" ]] || { echo 'no running device and no AVD to start' >&2; exit 1; }
  echo "starting emulator $avd"
  "$sdk/emulator/emulator" -avd "$avd" -no-window -no-audio -no-snapshot-save >/dev/null 2>&1 &
  emulator_pid=$!
  "$adb" wait-for-device
  for _ in $(seq 1 450); do
    if [[ "$("$adb" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" == 1 ]]; then break; fi
    sleep 2
  done
  sleep 10
fi

args=(-p "$work/app" -PaarDir="$work/aar" -PaarName="$aar_name" --no-daemon --console=plain)
[[ -z "$with_wamr" ]] || args+=(-PwithWamr)
[[ -z "$require_webview_peer" ]] || args+=(-PrequireWebViewPeer=true)
[[ -z "$require_webview_timing" ]] || args+=(-PrequireWebViewTiming=true)
"$adb" logcat -c || true
if ! "$gradle" "${args[@]}" connectedReleaseAndroidTest; then
  # The work directory is removed on exit, so print what explains a failure: the failing
  # tests' messages, then the device's crash buffer and the app's log (a native crash's
  # backtrace is in the first, an uncaught exception in both).
  find "$work/app/app/build/outputs/androidTest-results" -name '*.xml' -exec grep -h -A40 '<failure' {} + 2>/dev/null | head -200 || true
  echo '--- logcat: crash buffer'
  "$adb" logcat -d -b crash || true
  echo '--- logcat: tests, native and runtime'
  "$adb" logcat -d -v threadtime | grep -E 'dev\.ext\.consumer|TestRunner|AndroidRuntime|DEBUG|libc|ext_|wamr|WAMR' | tail -400 || true
  exit 1
fi
# The merged manifest must carry the minimum the AAR needs.
apk="$(find "$work/app/app/build/outputs/apk" -name '*.apk' -path '*release*' ! -name '*androidTest*' | head -1)"
if [[ -n "$apk" ]]; then
  libs="$(unzip -Z1 "$apk" | grep '^lib/' | sort | tr '\n' ' ')"
  echo "packaged: $libs"
fi
echo "consumer test passed ${with_wamr:+(with WAMR)}"
