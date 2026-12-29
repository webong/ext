#!/usr/bin/env bash
# runtime/android/wamr-emulator, inside the Android emulator: what reactivecircus/android-emulator-runner runs
# once the emulator is up (the step after scripts/ci/jobs/runtime/android/wamr-emulator.sh).
set -euo pipefail
cd "$(dirname "$0")/../../../../.."
scripts/ext-android-wamr-device.sh
scripts/ext-android-consumer.sh
scripts/ext-android-consumer.sh --with-wamr
scripts/mobile-peers-android.sh
