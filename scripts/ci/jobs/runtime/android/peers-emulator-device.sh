#!/usr/bin/env bash
# runtime/android/peers-emulator, inside the Android emulator: what reactivecircus/android-emulator-runner
# runs once the emulator is up (the step after scripts/ci/jobs/runtime/android/peers-emulator.sh).
set -euo pipefail
cd "$(dirname "$0")/../../../../.."
scripts/mobile-peers-android.sh
