#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build="$(mktemp -d "${TMPDIR:-/tmp}/ext-ml-android.XXXXXX")"
trap 'rm -rf "$build"' EXIT
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
platform="$(ls -d "$sdk"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -1)"
[[ -f "$platform" ]] || { echo "need an Android platform under $sdk" >&2; exit 1; }

javac -Xlint:all -Werror -d "$build" \
  pkg/ext-android/int/model/src/main/java/io/ext/kit/ml/*.java \
  pkg/ext-android/int/model/src/android/java/io/ext/kit/ml/android/*.java \
  pkg/ext-android/int/model/src/test/java/org/tensorflow/lite/*.java \
  pkg/ext-android/int/model/src/test/java/io/ext/kit/ml/*.java
java -ea -cp "$build" io.ext.kit.ml.MlTypesTest
java -ea -cp "$build" io.ext.kit.ml.TfliteProviderTest
