#!/usr/bin/env bash
# Builds the guest for the X11 desktop in use (pkg/ext-linux/act/capture/surface) in a container and runs
# its live tests on X servers of their own, under AddressSanitizer and UndefinedBehaviorSanitizer.
# Requires Docker.
#
#   linux-surface.sh [PACKAGE ARCH]   with arguments, also builds the guest a release ships, runs its test
#                                     and seals it as the new directory PACKAGE and PACKAGE.zip
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $# == 0 || $# == 2 ]] || { echo 'usage: linux-surface.sh [PACKAGE ARCH]' >&2; exit 2; }
source=pkg/ext-linux/act/capture/surface
image=ext-linux-surface
docker build --quiet --tag "$image" "$source" >/dev/null
output=$(mktemp -d)
trap 'rm -rf "$output"' EXIT
chmod 777 "$output" # the container's user is another one
docker run --rm --init --network none -v "$PWD:/ext:ro" -v "$output:/output" -e RELEASE="${1:+yes}" "$image" bash -euc '
  cmake -S /ext/'"$source"'/guest -B /tmp/build -G Ninja -DEXT_SURFACE_SANITIZE=ON >/dev/null
  cmake --build /tmp/build
  if [[ -n $RELEASE ]]; then
    cmake -S /ext/'"$source"'/guest -B /tmp/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DEXT_GUEST_RELEASE=ON >/dev/null
    cmake --build /tmp/release --target surface-linux
    strip /tmp/release/surface-linux
    cp /tmp/release/surface-linux /output/
  fi
  ctest --test-dir /tmp/build --output-on-failure --parallel 3
  [[ -z $RELEASE ]] || python3 /ext/'"$source"'/guest/test.py openbox /tmp/release/surface-linux /tmp/build/surface_window /ext/tests/fixtures/system
'
if [[ $# == 2 ]]; then
  python3 scripts/release/pack-resource-guest.py "$source/guest/ext.json" "$output/surface-linux" "$1" linux "$2"
fi
