#!/usr/bin/env bash
# Run the mobile peers example (examples/mobile-peers/android) on an emulator or device: stage the
# AAR with ext-android-release.sh, build the provider, caller and visitor apps against it, install
# the provider, and run
# - the caller's instrumented tests, which find, pin and call the provider over Binder (unary and a
#   socketpair session) and wake it after the system kills it;
# - the visitor's, another vendor's app signed with a key made for the run, which reaches the
#   provider only through the user's service (examples/mobile-peers/relay-service/relay.py, on
#   127.0.0.1:47661, playing FCM through adb) and gets its answers with the provider in the
#   background, with its process gone, in Doze, and once force-stopped and opened again.
# Then it checks that the service carried only sealed envelopes.
# Needs the Android SDK (platform 34, build-tools, NDK), JDK 17 (keytool), Python 3 and Gradle
# (GRADLE=<path>, else `gradle` on PATH, else the newest 8.x in ~/.gradle/wrapper/dists). Publishes nothing.
# --aar <path> runs against that file instead of building one; its name must be ext-android-<version>.aar.
# Usage: scripts/mobile-peers-android.sh [--aar <path>]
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
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-mobile-peers.XXXXXX")"
emulator_pid=""
relay_pid=""
relay_port=47661
reversed=""
cleanup() {
  if [[ -n "$relay_pid" ]]; then kill "$relay_pid" 2>/dev/null || true; wait "$relay_pid" 2>/dev/null || true; fi
  if [[ -n "$reversed" ]]; then "$adb" -s "$reversed" reverse --remove "tcp:$relay_port" >/dev/null 2>&1 || true; fi
  for p in dev.ext.peers.caller.test dev.ext.peers.caller dev.other.visitor.test dev.other.visitor dev.ext.peers.provider; do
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
cp -R examples/mobile-peers/android "$work/app"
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

serial="$("$adb" devices | awk 'NR>1 && $2=="device" {print $1; exit}')"
export ANDROID_SERIAL="$serial"

# The user's service, on the Mac. The emulator reaches the Mac's loopback interface at 10.0.2.2; a
# device reaches it through adb reverse.
if [[ "$("$adb" shell getprop ro.kernel.qemu | tr -d '\r')" == 1 || "$("$adb" shell getprop ro.boot.qemu | tr -d '\r')" == 1 ]]; then
  relay_url="http://10.0.2.2:$relay_port/v1/"
else
  "$adb" reverse "tcp:$relay_port" "tcp:$relay_port" >/dev/null
  reversed="$serial"
  relay_url="http://127.0.0.1:$relay_port/v1/"
fi
python3 examples/mobile-peers/relay-service/relay.py --port "$relay_port" --adb "$serial" --adb-path "$adb" \
  --log "$work/relay.jsonl" >"$work/relay.out" 2>&1 &
relay_pid=$!
for _ in $(seq 1 50); do
  grep -q listening "$work/relay.out" 2>/dev/null && break
  kill -0 "$relay_pid" 2>/dev/null || { cat "$work/relay.out" >&2; echo 'the relay did not start' >&2; exit 1; }
  sleep 0.1
done

# Another vendor's signing key, made for the run.
keytool -genkeypair -keystore "$work/visitor.keystore" -storepass visitor -keypass visitor -alias visitor \
  -keyalg EC -groupname secp256r1 -validity 2 -dname 'CN=Another vendor' >/dev/null 2>&1

args=(-p "$work/app" -PaarDir="$work/aar" -PaarName="$aar_name" -PrelayUrl="$relay_url"
  -PvisitorKeystore="$work/visitor.keystore" --no-daemon --console=plain)
"$adb" logcat -c || true
if ! "$gradle" "${args[@]}" :provider:installDebug :caller:connectedDebugAndroidTest :visitor:connectedDebugAndroidTest; then
  find "$work/app/caller/build/outputs/androidTest-results" "$work/app/visitor/build/outputs/androidTest-results" \
    -name '*.xml' -exec grep -h -A40 '<failure' {} + 2>/dev/null | head -200 || true
  echo '--- relay'
  cat "$work/relay.out" || true
  echo '--- logcat: crash buffer'
  "$adb" logcat -d -b crash || true
  echo '--- logcat: peers, runtime'
  "$adb" logcat -d -v threadtime | grep -E 'dev\.ext\.peers|dev\.other\.visitor|ext-peers|TestRunner|AndroidRuntime|ActivityManager.*(peers|visitor)' | tail -300 || true
  exit 1
fi

# What the service held: who wrote to whom, and envelopes it cannot open.
python3 - "$work/relay.jsonl" <<'PY'
import json, sys
events = [json.loads(line) for line in open(sys.argv[1])]
messages = [e for e in events if e["event"] == "message"]
wakes = [e for e in events if e["event"] == "wake"]
text = open(sys.argv[1]).read()
for secret in ("hello from another vendor", "woken from nothing", "woken in doze", "after the user opens it"):
    assert secret not in text, f"the service saw the text {secret!r}"
assert len(messages) >= 8, f"four requests and four answers, got {len(messages)} messages"
assert all(set(m["envelope"]) >= {"ciphertext", "sig", "epk"} for m in messages), "every message is a sealed envelope"
assert wakes and all(w["allowlisted"] for w in wakes), "each push let the app past Doze"
print(f"relay: {len(messages)} sealed envelopes, {len(wakes)} pushes, no plaintext")
PY
echo "mobile peers example passed"
