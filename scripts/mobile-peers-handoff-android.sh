#!/usr/bin/env bash
# Run the App Links handoff example (examples/mobile-peers/handoff/android) on an emulator or device:
# stage the AAR with ext-android-release.sh, build the provider and caller apps against it for the
# domain EXT_HANDOFF_DOMAIN (default peers.example.com, which nobody verifies), install the provider,
# and run the caller's instrumented tests, which send a sealed request in a link to the provider and
# get the sealed answer back in a link to the caller.
# The tests approve both apps for the domain with `pm set-app-links`, which skips Android's
# verification: only a domain that serves the assetlinks.json examples/mobile-peers/handoff/association.py writes
# lets Android verify the apps itself. On a device with a real domain, run it the same way.
# Needs the Android SDK (platform 34, build-tools, NDK), JDK 17 and Gradle (GRADLE=<path>, else
# `gradle` on PATH, else the newest 8.x in ~/.gradle/wrapper/dists). Publishes nothing.
# --aar <path> runs against that file instead of building one; its name must be ext-android-<version>.aar.
# Usage: EXT_HANDOFF_DOMAIN=<domain> scripts/mobile-peers-handoff-android.sh [--aar <path>]
set -euo pipefail
cd "$(dirname "$0")/.."
given_aar=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --aar) given_aar="${2:?--aar needs a path}"; shift 2 ;;
    *) echo "unknown argument $1" >&2; exit 2 ;;
  esac
done
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
export ANDROID_HOME="$sdk"
adb="$sdk/platform-tools/adb"
gradle="${GRADLE:-$(command -v gradle || { find "$HOME/.gradle/wrapper/dists" -type f -path '*/gradle-8.*/bin/gradle' 2>/dev/null || true; } | sort -V | tail -1)}"
[[ -x "$gradle" ]] || { echo 'need Gradle: set GRADLE or put gradle on PATH' >&2; exit 1; }
version=0.0.1
domain="${EXT_HANDOFF_DOMAIN:-peers.example.com}"
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-handoff.XXXXXX")"
emulator_pid=""
cleanup() {
  for p in dev.ext.handoff.caller.test dev.ext.handoff.caller dev.ext.handoff.provider; do
    "$adb" uninstall "$p" >/dev/null 2>&1 || true
  done
  if [[ -n "$emulator_pid" ]]; then "$adb" emu kill >/dev/null 2>&1 || kill "$emulator_pid" 2>/dev/null || true; fi
  rm -rf "$work"
}
trap cleanup EXIT

mkdir -p "$work/aar"
if [[ -n "$given_aar" ]]; then
  [[ -f "$given_aar" ]] || { echo "no AAR at $given_aar" >&2; exit 2; }
  aar_name="$(basename "$given_aar" .aar)"
  cp "$given_aar" "$work/aar/"
else
  scripts/ext-android-release.sh "$version" | tail -4
  aar_name="ext-android-$version"
  cp "dist/ext-android-$version/$aar_name.aar" "$work/aar/"
  rm -f "dist/ext-android-$version/$aar_name.aar"
  rmdir "dist/ext-android-$version" 2>/dev/null || true
fi
cp -R examples/mobile-peers/handoff/android "$work/app"
printf 'sdk.dir=%s\n' "$sdk" >"$work/app/local.properties"

# A device: the one running, or a headless AVD started for this run.
if [[ -z "$("$adb" devices | awk 'NR>1 && $2=="device"')" ]]; then
  avd="${EXT_ANDROID_AVD:-$("$sdk/emulator/emulator" -list-avds | head -1)}"
  [[ -n "$avd" ]] || { echo 'no running device and no AVD to start' >&2; exit 1; }
  echo "starting emulator $avd"
  "$sdk/emulator/emulator" -avd "$avd" -no-window -no-audio -no-snapshot-save >"$work/emulator.log" 2>&1 &
  emulator_pid=$!
  # Waiting on adb alone hangs when the emulator dies at start (an AVD whose image is gone).
  for _ in $(seq 1 450); do
    if ! kill -0 "$emulator_pid" 2>/dev/null; then
      cat "$work/emulator.log" >&2; emulator_pid=""; echo "emulator $avd exited" >&2; exit 1
    fi
    if [[ "$("$adb" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" == 1 ]]; then break; fi
    sleep 2
  done
  sleep 10
fi

args=(-p "$work/app" -PaarDir="$work/aar" -PaarName="$aar_name" -PhandoffDomain="$domain" --no-daemon --console=plain)
"$adb" logcat -c || true
if ! "$gradle" "${args[@]}" :provider:installDebug :caller:connectedDebugAndroidTest; then
  find "$work/app/caller/build/outputs/androidTest-results" -name '*.xml' -exec grep -h -A40 '<failure' {} + 2>/dev/null | head -200 || true
  echo '--- logcat: crash buffer'
  "$adb" logcat -d -b crash || true
  echo '--- logcat: peers, runtime'
  "$adb" logcat -d -v threadtime | grep -E 'dev\.ext\.handoff|ext-handoff|TestRunner|AndroidRuntime|ActivityTaskManager|IntentResolver' | tail -300 || true
  exit 1
fi
echo "handoff example passed for $domain"
