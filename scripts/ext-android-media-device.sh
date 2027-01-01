#!/usr/bin/env bash
# Build and run the interactive Ext-only media projection fixture against an AAR.
# Usage: scripts/ext-android-media-device.sh [--build-only] path/to/ext-android.aar
set -euo pipefail
script_dir="$(cd "$(dirname "$0")" && pwd)"
script_path="$script_dir/$(basename "$0")"
req_file="$script_dir/ext-android-media-device.requirements.json"
if [[ -z "${EXT_ANDROID_MEDIA_DEVICE_RESOLVED:-}" && -z "${JAVA_HOME:-}" ]]; then
  ext_cmd="${EXT_BIN:-$(command -v ext || true)}"
  if [[ -n "$ext_cmd" && -f "$req_file" ]]; then
    if "$ext_cmd" package resolve --file "$req_file" --json >/dev/null 2>&1; then
      exec env EXT_ANDROID_MEDIA_DEVICE_RESOLVED=1 "$ext_cmd" package resolve --file "$req_file" --exec -- "$script_path" ${1+"$@"}
    fi
  fi
fi
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
platform="$(ls -d "$sdk"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -1)"
tools="$(ls -d "$sdk"/build-tools/* 2>/dev/null | sort -V | tail -1)"
[[ -f "$platform" && -x "$tools/aapt2" && -x "$tools/d8" ]] || { echo 'Android platform and build-tools are required' >&2; exit 1; }
build_only=
if [[ "${1:-}" == --build-only ]]; then build_only=1; shift; fi
aar="${1:?pass the Android AAR as the sole argument}"
aar="$(cd "$(dirname "$aar")" && pwd -P)/$(basename "$aar")"
cd "$(dirname "$0")/.."
fixture=pkg/ext-android/fixtures/media
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-android-media.XXXXXX")"
package=io.ext.kit.surface.mediatest
adb="$sdk/platform-tools/adb"
installed=
cleanup() {
  if [[ -n "$installed" ]]; then "$adb" uninstall "$package" >/dev/null 2>&1 || true; fi
  rm -rf "$work"
}
trap cleanup EXIT

unzip -q "$aar" -d "$work/aar"
mkdir -p "$work/classes" "$work/apk" "$work/apk/lib"
javac -Xlint:all --release 17 -classpath "$platform:$work/aar/classes.jar" -d "$work/classes" \
  "$fixture"/java/io/ext/system/mediatest/*.java
jar cf "$work/test.jar" -C "$work/classes" .
"$tools/d8" --lib "$platform" --min-api 28 --output "$work/apk" "$work/test.jar" "$work/aar/classes.jar"
cp -R "$work/aar/jni/." "$work/apk/lib/"
"$tools/aapt2" link -o "$work/base.apk" -I "$platform" --manifest "$fixture/AndroidManifest.xml" \
  --min-sdk-version 28 --target-sdk-version 34
(cd "$work/apk" && zip -q -r "$work/base.apk" .)
"$tools/zipalign" -f -p 4 "$work/base.apk" "$work/aligned.apk"
keytool -genkeypair -keystore "$work/debug.keystore" -storepass android -keypass android -alias debug \
  -keyalg RSA -keysize 2048 -validity 10000 -dname 'CN=Ext media fixture' >/dev/null 2>&1
"$tools/apksigner" sign --ks "$work/debug.keystore" --ks-pass pass:android --key-pass pass:android \
  --out "$work/fixture.apk" "$work/aligned.apk"
if [[ -n "$build_only" ]]; then echo 'Android media fixture APK built and signed'; exit 0; fi

"$adb" get-state >/dev/null
"$adb" uninstall "$package" >/dev/null 2>&1 || true
"$adb" install -t "$work/fixture.apk" >/dev/null
installed=1
"$adb" logcat -c
echo 'Deny the first screen sharing prompt. Approve sharing the entire screen at the next four prompts.'
"$adb" shell am start -W -n "$package/.MediaActivity" >/dev/null
logs() {
  "$adb" logcat -d -v brief -s EXTMEDIA:I AndroidRuntime:E
}
for _ in $(seq 1 100); do
  log="$(logs)"
  if grep -q 'DONE ' <<<"$log"; then break; fi
  sleep 2
done
printf '%s\n' "$log"
grep -q 'DONE passed' <<<"$log"
