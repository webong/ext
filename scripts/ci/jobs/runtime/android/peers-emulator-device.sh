#!/usr/bin/env bash
# runtime/android/peers-emulator, inside the Android emulator: what reactivecircus/android-emulator-runner
# runs once the emulator is up (the step after scripts/ci/jobs/runtime/android/peers-emulator.sh).
# Both examples run against one AAR: the Binder peers (examples/mobile-peers/android) and the App
# Link handoff (examples/mobile-peers/handoff/android).
set -euo pipefail
cd "$(dirname "$0")/../../../../.."
version=0.0.1
scripts/ext-android-release.sh "$version" | tail -4
aar="dist/ext-android-$version/ext-android-$version.aar"
trap 'rm -rf "dist/ext-android-$version"' EXIT
scripts/mobile-peers-android.sh --aar "$aar"
scripts/mobile-peers-handoff-android.sh --aar "$aar"
