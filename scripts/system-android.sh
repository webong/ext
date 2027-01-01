#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build="$(mktemp -d "${TMPDIR:-/tmp}/ext-system-android.XXXXXX")"
trap 'rm -rf "$build"' EXIT
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
platform="$(ls -d "$sdk"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -1)"
[[ -f "$platform" ]] || { echo "need an Android platform under $sdk" >&2; exit 1; }

mkdir -p "$build/portable" "$build/android"
javac -Xlint:all -Werror -d "$build/portable" \
  pkg/ext-android/fixtures/java/io/ext/system/fixtures/*.java \
  pkg/ext-android/act/capture/surface/src/main/java/io/ext/kit/surface/*.java \
  pkg/ext-android/src/main/java/io/ext/resources/*.java \
  pkg/ext-android/act/share/src/main/java/io/ext/kit/share/*.java \
  pkg/ext-android/act/share/src/main/java/io/ext/kit/keyboard/*.java \
  pkg/ext-android/act/capture/surface/src/test/java/io/ext/kit/surface/*.java \
  pkg/ext-android/src/test/java/io/ext/resources/*.java \
  pkg/ext-android/act/share/src/test/java/io/ext/kit/share/*.java \
  pkg/ext-android/act/share/src/test/java/io/ext/kit/keyboard/*.java \
  pkg/ext-android/act/capture/audio/src/main/java/io/ext/kit/audio/*.java \
  pkg/ext-android/act/capture/audio/src/test/java/io/ext/kit/audio/*.java \
  pkg/ext-android/act/clipboard/src/main/java/io/ext/kit/clipboard/*.java \
  pkg/ext-android/act/clipboard/src/test/java/io/ext/kit/clipboard/*.java \
  pkg/ext-android/net/src/main/java/io/ext/kit/network/*.java \
  pkg/ext-android/net/src/test/java/io/ext/kit/network/*.java
java -ea -cp "$build/portable" io.ext.kit.surface.SurfaceTests
java -ea -cp "$build/portable" io.ext.kit.surface.SurfaceFixtureTests
java -ea -cp "$build/portable" io.ext.kit.surface.SurfaceCancellationTests
java -ea -cp "$build/portable" io.ext.resources.ResourceTests
java -ea -cp "$build/portable" io.ext.resources.ResourceFixtureTests
java -ea -cp "$build/portable" io.ext.resources.ResourceCancellationTests
java -ea -cp "$build/portable" io.ext.kit.share.ShareTests
java -ea -cp "$build/portable" io.ext.kit.share.ShareFixtureTests
java -ea -cp "$build/portable" io.ext.kit.share.ShareCancellationTests
java -ea -cp "$build/portable" io.ext.kit.keyboard.KeyboardTests
java -ea -cp "$build/portable" io.ext.kit.keyboard.KeyboardFixtureTests
java -ea -cp "$build/portable" io.ext.kit.audio.AudioFixtureTests
java -ea -cp "$build/portable" io.ext.kit.audio.PlaybackSinkTests
java -ea -cp "$build/portable" io.ext.kit.clipboard.ClipboardTests
java -ea -cp "$build/portable" io.ext.kit.clipboard.ClipboardCancellationTests
java -ea -cp "$build/portable" io.ext.kit.network.NetworkTests
java -ea -cp "$build/portable" io.ext.kit.network.NetworkFixtureTests
java -ea -cp "$build/portable" io.ext.kit.network.NetworkCancellationTests
javac -Xlint:all -Werror -classpath "$platform:$build/portable" -d "$build/android" \
  pkg/ext-android/act/capture/surface/src/android/java/io/ext/kit/surface/android/*.java \
  pkg/ext-android/src/android/java/io/ext/resources/android/*.java \
  pkg/ext-android/act/share/src/android/java/io/ext/kit/share/android/*.java \
  pkg/ext-android/act/capture/audio/src/android/java/io/ext/kit/audio/android/*.java \
  pkg/ext-android/act/clipboard/src/android/java/io/ext/kit/clipboard/android/*.java \
  pkg/ext-android/net/src/android/java/io/ext/kit/network/android/*.java
