#!/usr/bin/env bash
# Build and run the native workspace integration test. Set EXT_ANDROIDX_CLASSPATH to AndroidX WebKit
# 1.9+ and its runtime dependencies (colon-separated AARs or unminified JARs). Nothing is fetched.
# Document-end injection additionally needs AndroidX WebKit 1.16+ and a supporting provider.
# Requires an already running device/emulator; ANDROID_SERIAL selects it.
# --aar <path> uses the shipped SDK instead of sources; --minify verifies R8 consumer rules.
# --build-only <apk> prepares a signed test APK without touching a device.
# --without-androidx checks navigation and explicit rejection of unsupported userscripts.
set -euo pipefail
cd "$(dirname "$0")/.."
aar=""
minify=""
build_only=""
without_androidx=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --aar) aar="${2:?--aar requires a path}"; shift 2 ;;
    --minify) minify=1; shift ;;
    --without-androidx) without_androidx=1; shift ;;
    --build-only) build_only="${2:?--build-only requires an output APK}"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ -z "$minify" || -n "$aar" ]] || { echo '--minify requires --aar' >&2; exit 2; }
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
platform="$(ls -d "$sdk"/platforms/android-*/android.jar | sort -V | tail -1)"
build_tools="$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)"
adb="$sdk/platform-tools/adb"
if [[ -z "$without_androidx" ]]; then
  : "${EXT_ANDROIDX_CLASSPATH:?provide AndroidX WebKit and runtime dependency AARs or JARs}"
fi
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-workspace-android.XXXXXX")"
package=io.github.webong.ext.web.workspacetest
installed=""
cleanup() {
  if [[ -n "$installed" ]]; then "$adb" uninstall "$package" >/dev/null 2>&1 || true; fi
  rm -rf "$work"
}
trap cleanup EXIT
if [[ -z "$build_only" ]]; then "$adb" get-state >/dev/null; fi
mkdir -p "$work/classes" "$work/dex"
sources=(pkg/ext-android/web/src/androidTest/java/io/github/webong/ext/web/workspacetest/*.java
  pkg/ext-android/web/src/androidTest/java/io/github/webong/ext/web/android/*.java
  pkg/ext-android/web/src/test/java/io/github/webong/ext/web/CookieQueryChecks.java
  pkg/ext-android/web/src/test/java/io/github/webong/ext/web/ExtensionArtifactChecks.java)
classpath="$platform"
inputs=()
if [[ -n "$aar" ]]; then
  unzip -p "$aar" classes.jar >"$work/sdk.jar"
  unzip -p "$aar" proguard.txt >"$work/consumer.pro"
  classpath="$classpath:$work/sdk.jar"
  inputs+=("$work/sdk.jar")
else
  sources+=(pkg/ext-android/web/src/main/java/io/github/webong/ext/web/*.java
    pkg/ext-android/web/src/android/java/io/github/webong/ext/web/android/*.java)
fi
javac --release 17 -Xlint:all -Werror -classpath "$classpath" -d "$work/classes" "${sources[@]}"
inputs+=($(find "$work/classes" -name '*.class'))
if [[ -z "$without_androidx" ]]; then
  IFS=: read -r -a dependencies <<< "$EXT_ANDROIDX_CLASSPATH"
  for index in "${!dependencies[@]}"; do
    dependency="${dependencies[$index]}"
    if [[ "$dependency" == *.aar ]]; then
      unzip -p "$dependency" classes.jar >"$work/dependency-$index.jar"
      inputs+=("$work/dependency-$index.jar")
      # Drain the listing: grep -q can SIGPIPE unzip under pipefail and silently
      # skip AndroidX's reflection-boundary keep rules.
      if unzip -Z1 "$dependency" | grep -x proguard.txt >/dev/null; then
        printf '\n' >>"$work/consumer.pro"
        unzip -p "$dependency" proguard.txt >>"$work/consumer.pro"
      fi
    else
      [[ -z "$minify" ]] || { echo 'Use dependency AARs with --minify so their consumer rules are included' >&2; exit 2; }
      inputs+=("$dependency")
    fi
  done
fi
if [[ -n "$minify" ]]; then
  cat >>"$work/consumer.pro" <<'RULES'
-keep public class io.github.webong.ext.web.workspacetest.TestActivity { public <init>(); }
-dontwarn androidx.annotation.**
RULES
  java -cp "$build_tools/lib/d8.jar" com.android.tools.r8.R8 --release \
    --lib "$platform" --min-api 24 --output "$work/dex" --pg-conf "$work/consumer.pro" "${inputs[@]}"
else
  "$build_tools/d8" --lib "$platform" --min-api 24 --output "$work/dex" "${inputs[@]}"
fi
"$build_tools/aapt2" link -o "$work/base.apk" -I "$platform" \
  -A tests/fixtures/web/extension --manifest pkg/ext-android/web/src/androidTest/AndroidManifest.xml --min-sdk-version 24 --target-sdk-version 34
(cd "$work/dex" && zip -q "$work/base.apk" classes*.dex)
"$build_tools/zipalign" -f -p 4 "$work/base.apk" "$work/aligned.apk"
keytool -genkeypair -keystore "$work/key" -storepass android -keypass android -alias debug \
  -keyalg RSA -keysize 2048 -validity 1 -dname 'CN=Ext workspace tests' >/dev/null 2>&1
"$build_tools/apksigner" sign --ks "$work/key" --ks-pass pass:android --out "$work/signed.apk" "$work/aligned.apk"
if [[ -n "$build_only" ]]; then
  cp "$work/signed.apk" "$build_only"
  echo "test APK: $build_only"
  exit 0
fi
"$adb" install --no-incremental -r -t "$work/signed.apk" >/dev/null
installed=1
expected=true
[[ -z "$without_androidx" ]] || expected=false
"$adb" shell am start -W -n "$package/.TestActivity" --ez documentStart "$expected" >/dev/null
pid="$("$adb" shell pidof "$package" | tr -d '\r')"
for _ in $(seq 1 110); do
  log="$("$adb" logcat -d --pid="$pid" -s EXTWORKSPACE:I)"
  if grep -q 'DONE passed=' <<<"$log"; then
    printf '%s\n' "$log"
    grep -q 'DONE passed=[1-9][0-9]* failed=0' <<<"$log"
    exit $?
  fi
  sleep 1
done
printf '%s\n' "$log"
echo 'No successful workspace result' >&2
exit 1
