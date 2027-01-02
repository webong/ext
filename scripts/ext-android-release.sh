#!/usr/bin/env bash
# Stage a release of the Android SDK (plugin, web, clipboard, system, and network code) as an AAR under dist/ext-android-<version>/:
# ext-android-<version>.aar, or ext-android-wamr-<version>.aar with --with-wamr. The two builds
# share the directory, so a release stages both in turn.
# The AAR holds the guest SDK, package store, WebView host, web rules, native clipboard binding,
# and local system shell support (classes.jar), plus libextjni and the C ledger's
# libext_ledger for arm64-v8a and x86_64. It publishes nothing. Needs the Android
# SDK (platform, build-tools, NDK), a JDK and CMake.
#
# --with-wamr also builds the optional WAMR host: libextwamrjni for the same ABIs and the
# WamrHost classes. WAMR is Apache-2.0 with the LLVM exception; its license is staged as
# WAMR-LICENSE beside the AAR and inside it (META-INF/), and must ship with any binary that links
# it. Without the flag the AAR carries neither the library nor the classes. Every AAR carries the
# licenses of the engine's vendored code, yyjson-LICENSE and miniz-LICENSE, the same way.
# Usage: scripts/ext-android-release.sh [--with-wamr] <version, for example 0.1.0>
set -euo pipefail
script_path="$(cd "$(dirname "$0")" && pwd)/$(basename "$0")"
cd "$(dirname "$0")/.."
req_file="scripts/ext-android-release.requirements.json"
if [[ -z "${EXT_ANDROID_RELEASE_RESOLVED:-}" && ( -z "${ANDROID_NDK_ROOT:-}" || -z "${JAVA_HOME:-}" ) ]]; then
  ext_cmd="${EXT_BIN:-$(command -v ext || true)}"
  if [[ -n "$ext_cmd" && -f "$req_file" ]]; then
    if "$ext_cmd" package resolve --file "$req_file" --json >/dev/null 2>&1; then
      exec env EXT_ANDROID_RELEASE_RESOLVED=1 "$ext_cmd" package resolve --file "$req_file" --exec -- "$script_path" "$@"
    fi
  fi
fi
with_wamr=""
if [[ "${1:-}" == --with-wamr ]]; then with_wamr=1; shift; fi
version="${1:?usage: scripts/ext-android-release.sh [--with-wamr] <version>}"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo 'version must look like 0.1.0' >&2; exit 2; }
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
jar="$(ls -d "$sdk"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -1)"
ndk="${ANDROID_NDK_ROOT:-$sdk/ndk/27.2.12479018}"
if [[ ! -f "$ndk/build/cmake/android.toolchain.cmake" ]]; then
  ndk="$(ls -d "$sdk"/ndk/* 2>/dev/null | sort -V | tail -1)"
fi
[[ -f "$jar" ]] || { echo "need an Android platform under $sdk" >&2; exit 1; }
[[ -f "$ndk/build/cmake/android.toolchain.cmake" ]] || { echo "need the Android NDK 27.2.12479018 (run ext package resolve --file $req_file, or set ANDROID_NDK_ROOT)" >&2; exit 1; }
pkg=pkg/ext-android
out="dist/ext-android-$version"
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-android-release.XXXXXX")"
trap 'rm -rf "$work"' EXIT
aar_name="ext-android-${with_wamr:+wamr-}$version.aar"
mkdir -p "$out" "$work/aar/jni"
rm -f "$out/$aar_name"
./scripts/plugin-mobile-assets.sh --check

wamr=""
if [[ -n "$with_wamr" ]]; then wamr="$(scripts/plugin-wamr-source.sh)"; fi
for abi in arm64-v8a x86_64; do
  args=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake"
    -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-28)
  [[ -z "$wamr" ]] || args+=(-DEXT_WAMR_ROOT="$wamr")
  cmake -S "$pkg" -B "$work/native-$abi" "${args[@]}" >/dev/null
  targets=(extjni)
  [[ -z "$wamr" ]] || targets+=(extwamrjni)
  for target in "${targets[@]}"; do cmake --build "$work/native-$abi" --target "$target" -j 4 >/dev/null; done
  cmake -S lib/ledger -B "$work/ledger-$abi" "${args[@]}" \
    -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=OFF -DEXT_LEDGER_COMMAND=OFF >/dev/null
  cmake --build "$work/ledger-$abi" --target ext_ledger_shared -j 4 >/dev/null
  mkdir -p "$work/aar/jni/$abi"
  for target in "${targets[@]}"; do cp "$work/native-$abi/lib$target.so" "$work/aar/jni/$abi/"; done
  cp "$work/ledger-$abi/libext_ledger.so" "$work/aar/jni/$abi/"
done

# classes.jar (Java 17, which the guest SDK uses; the app's D8 desugars it): the guest SDK, WebView host, web rules and clipboard binding, plus the WAMR host classes when requested.
mkdir -p "$work/classes"
# The plugin code and the WebView host are this package's; the web rules are pkg/ext-android/web's.
sources=($(find "$pkg/src/main/java" "$pkg/src/android/java" pkg/ext-android/web/src/main/java pkg/ext-android/web/src/android/java \
  pkg/ext-android/act/clipboard/src/main/java pkg/ext-android/act/clipboard/src/android/java \
  pkg/ext-android/act/capture/surface/src/main/java pkg/ext-android/act/capture/surface/src/android/java \
  pkg/ext-android/act/capture/surface/src/guest/java \
  pkg/ext-android/act/share/src/main/java pkg/ext-android/act/share/src/android/java \
  pkg/ext-android/act/capture/audio/src/main/java pkg/ext-android/act/capture/audio/src/android/java \
  pkg/ext-android/net/src/main/java pkg/ext-android/net/src/android/java \
  pkg/ext-android/int/model/src/main/java pkg/ext-android/int/model/src/android/java -name '*.java' | grep -v '/Wamr[A-Za-z]*\.java$'))
[[ -z "$with_wamr" ]] || sources+=($(find "$pkg/src/main/java" -name 'Wamr*.java'))
javac -Xlint:all --release 17 -classpath "$jar" -d "$work/classes" "${sources[@]}"
( cd "$work/classes" && jar cf "$work/aar/classes.jar" . )

cat >"$work/aar/AndroidManifest.xml" <<MANIFEST
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="io.ext.guest">
    <uses-sdk android:minSdkVersion="$([[ -n "$with_wamr" ]] && echo 28 || echo 24)" />
    <uses-permission android:name="android.permission.ACCESS_NETWORK_STATE" />
</manifest>
MANIFEST
: >"$work/aar/R.txt"
# Rules the native code needs from R8, applied to every app that depends on the AAR.
cp "$pkg/consumer-rules.pro" "$work/aar/proguard.txt"
# libextjni carries the engine's vendored yyjson parser and miniz inflate decoder; their licenses
# ship inside every AAR and beside it.
mkdir -p "$work/aar/META-INF"
for license in "yyjson-LICENSE util/yyjson/LICENSE" "miniz-LICENSE lib/pledge/vendor/miniz/LICENSE"; do
  set -- $license
  cp "$2" "$work/aar/META-INF/$1"
  cp "$2" "$out/$1"
done
if [[ -n "$with_wamr" ]]; then
  cp "$wamr/LICENSE" "$work/aar/META-INF/WAMR-LICENSE"
  cp "$wamr/LICENSE" "$out/WAMR-LICENSE"
fi
( cd "$work/aar" && zip -q -r "$OLDPWD/$out/$aar_name" . )

# Prove it: the AAR must hold what it claims, and nothing of WAMR unless asked.
listing="$(unzip -Z1 "$out/$aar_name")"
for entry in AndroidManifest.xml classes.jar proguard.txt jni/arm64-v8a/libextjni.so jni/x86_64/libextjni.so \
  jni/arm64-v8a/libext_ledger.so jni/x86_64/libext_ledger.so \
  META-INF/yyjson-LICENSE META-INF/miniz-LICENSE; do
  grep -qx "$entry" <<<"$listing" || { echo "AAR is missing $entry" >&2; exit 1; }
done
wamr_entries="$(grep -c -i wamr <<<"$listing" || true)"
if [[ -n "$with_wamr" ]]; then
  grep -qx jni/arm64-v8a/libextwamrjni.so <<<"$listing" || { echo 'AAR is missing libextwamrjni' >&2; exit 1; }
elif [[ "$wamr_entries" != 0 ]]; then
  echo 'a release without --with-wamr must not contain WAMR' >&2; exit 1
fi
unzip -p "$out/$aar_name" classes.jar >"$work/check.jar"
classes="$(unzip -Z1 "$work/check.jar")"
grep -qx 'io/ext/store/PackageStore.class' <<<"$classes" || { echo 'classes.jar is missing the package store' >&2; exit 1; }
grep -qx 'io/ext/guest/EngineServices.class' <<<"$classes" || { echo 'classes.jar is missing EngineServices' >&2; exit 1; }
grep -qx 'io/ext/peer/HandoffPeer.class' <<<"$classes" || { echo 'classes.jar is missing HandoffPeer' >&2; exit 1; }
grep -qx 'io/ext/peer/PairedSessionPeer.class' <<<"$classes" || { echo 'classes.jar is missing PairedSessionPeer' >&2; exit 1; }
grep -qx 'io/ext/wasm/webview/WebViewHost.class' <<<"$classes" || { echo 'classes.jar is missing WebViewHost' >&2; exit 1; }
grep -qx 'io/ext/kit/web/peer/AppWebViewHost.class' <<<"$classes" || { echo 'classes.jar is missing AppWebViewHost' >&2; exit 1; }
grep -qx 'io/ext/peer/MobilePeerResolver.class' <<<"$classes" || { echo 'classes.jar is missing MobilePeerResolver' >&2; exit 1; }
grep -qx 'io/ext/peer/android/ExtBinderPeerService.class' <<<"$classes" || { echo 'classes.jar is missing ExtBinderPeerService' >&2; exit 1; }
grep -qx 'io/ext/peer/android/ExtBinderPeerClient.class' <<<"$classes" || { echo 'classes.jar is missing ExtBinderPeerClient' >&2; exit 1; }
grep -qx 'io/ext/peer/android/ExtBinderDiscovery.class' <<<"$classes" || { echo 'classes.jar is missing ExtBinderDiscovery' >&2; exit 1; }
grep -qx 'io/ext/store/ArchiveDownload.class' <<<"$classes" || { echo 'classes.jar is missing the archive download' >&2; exit 1; }
grep -qx 'io/ext/store/LayeredPackageStore.class' <<<"$classes" || { echo 'classes.jar is missing the layered package store' >&2; exit 1; }
grep -qx 'io/ext/kit/web/android/BrowserWorkspace.class' <<<"$classes" || { echo 'classes.jar is missing the browser workspace'; exit 1; }
for entry in BundleRunner BundleServer BundleAssets; do
  grep -qx "io/ext/kit/web/android/$entry.class" <<<"$classes" || { echo "classes.jar is missing $entry" >&2; exit 1; }
done
grep -qx 'io/ext/kit/web/BundlePolicy.class' <<<"$classes" || { echo 'classes.jar is missing BundlePolicy' >&2; exit 1; }
grep -qx 'io/ext/kit/web/Cookie.class' <<<"$classes" || { echo 'classes.jar is missing the web rules' >&2; exit 1; }
grep -qx 'io/ext/kit/clipboard/ClipboardPolicy.class' <<<"$classes" || { echo 'classes.jar is missing clipboard contracts' >&2; exit 1; }
grep -qx 'io/ext/kit/clipboard/android/SystemClipboard.class' <<<"$classes" || { echo 'classes.jar is missing native clipboard support' >&2; exit 1; }
grep -qx 'io/ext/kit/surface/SurfaceSnapshot.class' <<<"$classes" || { echo 'classes.jar is missing system observation contracts' >&2; exit 1; }
grep -qx 'io/ext/kit/surface/android/SystemSurfaceObserver.class' <<<"$classes" || { echo 'classes.jar is missing native system observation' >&2; exit 1; }
grep -qx 'io/ext/resources/android/SystemResourcesObserver.class' <<<"$classes" || { echo 'classes.jar is missing native resource observation' >&2; exit 1; }
grep -qx 'io/ext/kit/surface/android/SystemAccessibilityObserver.class' <<<"$classes" || { echo 'classes.jar is missing native accessibility observation' >&2; exit 1; }
grep -qx 'io/ext/kit/surface/android/SystemMediaProjection.class' <<<"$classes" || { echo 'classes.jar is missing Android media capture' >&2; exit 1; }
grep -qx 'io/ext/kit/surface/android/SystemMediaGuest.class' <<<"$classes" || { echo 'classes.jar is missing the Android media guest' >&2; exit 1; }
grep -qx 'io/ext/kit/audio/android/SystemAudioPlayback.class' <<<"$classes" || { echo 'classes.jar is missing Android audio playback' >&2; exit 1; }
grep -qx 'io/ext/kit/ml/MlStore.class' <<<"$classes" || { echo 'classes.jar is missing ML store' >&2; exit 1; }
grep -qx 'io/ext/kit/ml/MlProvider.class' <<<"$classes" || { echo 'classes.jar is missing ML provider contract' >&2; exit 1; }
grep -qx 'io/ext/kit/share/android/SystemShare.class' <<<"$classes" || { echo 'classes.jar is missing Android share normalization' >&2; exit 1; }
grep -qx 'io/ext/kit/share/android/SystemKeyboard.class' <<<"$classes" || { echo 'classes.jar is missing Android keyboard helpers' >&2; exit 1; }
grep -qx 'io/ext/kit/share/SharePayload.class' <<<"$classes" || { echo 'classes.jar is missing share contracts' >&2; exit 1; }
grep -qx 'io/ext/kit/keyboard/KeyboardEditor.class' <<<"$classes" || { echo 'classes.jar is missing keyboard contracts' >&2; exit 1; }
grep -qx 'io/ext/kit/network/NetworkSnapshot.class' <<<"$classes" || { echo 'classes.jar is missing network observation contracts' >&2; exit 1; }
grep -qx 'io/ext/kit/network/android/SystemNetworkObserver.class' <<<"$classes" || { echo 'classes.jar is missing native network observation' >&2; exit 1; }
grep -qx 'io/ext/resources/ResourceInfo.class' <<<"$classes" || { echo 'classes.jar is missing ResourceInfo' >&2; exit 1; }
grep -qx 'io/ext/resources/ResourceCollectionStatus.class' <<<"$classes" || { echo 'classes.jar is missing ResourceCollectionStatus' >&2; exit 1; }
grep -qx 'io/ext/resources/StorageInfo.class' <<<"$classes" || { echo 'classes.jar is missing StorageInfo' >&2; exit 1; }
grep -qx 'io/ext/resources/PowerInfo.class' <<<"$classes" || { echo 'classes.jar is missing PowerInfo' >&2; exit 1; }
grep -qx 'io/ext/resources/ContainerInfo.class' <<<"$classes" || { echo 'classes.jar is missing ContainerInfo' >&2; exit 1; }
grep -qx 'io/ext/kit/surface/DisplayInfo.class' <<<"$classes" || { echo 'classes.jar is missing DisplayInfo' >&2; exit 1; }
if [[ -z "$with_wamr" ]] && grep -q Wamr <<<"$classes"; then
  echo 'classes.jar contains WAMR classes' >&2; exit 1
fi
echo "version   $version"
echo "aar       $out/$aar_name"
echo "entries   $(wc -l <<<"$listing" | tr -d ' ')"
echo "licenses  $out/yyjson-LICENSE $out/miniz-LICENSE"
[[ -z "$with_wamr" ]] || echo "license   $out/WAMR-LICENSE"
