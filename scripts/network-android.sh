#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build="$(mktemp -d "${TMPDIR:-/tmp}/ext-network-android.XXXXXX")"
trap 'rm -rf "$build"' EXIT
javac -Xlint:all -Werror -d "$build" \
  pkg/ext-android/fixtures/java/io/ext/system/fixtures/*.java \
  pkg/ext-android/net/src/main/java/io/ext/kit/network/*.java \
  pkg/ext-android/net/src/test/java/io/ext/kit/network/*.java
java -ea -cp "$build" io.ext.kit.network.NetworkTests
java -ea -cp "$build" io.ext.kit.network.NetworkFixtureTests
java -ea -cp "$build" io.ext.kit.network.NetworkCancellationTests
