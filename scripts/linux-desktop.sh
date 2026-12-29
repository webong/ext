#!/usr/bin/env bash
# Builds Ext's Linux compositor (pkg/ext-linux/act/desktop) with its pinned wlroots in a container and
# runs its live tests, under AddressSanitizer and UndefinedBehaviorSanitizer. Requires Docker.
set -euo pipefail
cd "$(dirname "$0")/.."
source=pkg/ext-linux/act/desktop
image=ext-linux-desktop
docker build --quiet --tag "$image" "$source" >/dev/null
docker run --rm --init --network none -v "$PWD/$source:/src:ro" "$image" bash -euc '
  cmake -S /src -B /tmp/build -G Ninja -DEXT_DESKTOP_SANITIZE=ON >/dev/null
  cmake --build /tmp/build
  export EXT_DESKTOP_OUTSIDER=/tmp/outsider
  # A program of the same user that the desktop did not start: a sibling of the test, not a child.
  (
    until [[ -s $EXT_DESKTOP_OUTSIDER ]]; do sleep 0.05; done
    directory=$(<"$EXT_DESKTOP_OUTSIDER")
    XDG_RUNTIME_DIR=$directory WAYLAND_DISPLAY=wayland-0 exec /tmp/build/desktop_client "$directory/outsider" ff0000ff 10 10
  ) &
  ctest --test-dir /tmp/build --output-on-failure --parallel 4
'
