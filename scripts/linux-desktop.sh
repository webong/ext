#!/usr/bin/env bash
# Builds Ext's Linux compositor and its guest (pkg/ext-linux/act/desktop) with the pinned wlroots in a
# container and runs their live tests, under AddressSanitizer and UndefinedBehaviorSanitizer.
# Requires Docker, and a kernel that lets a user create namespaces.
set -euo pipefail
cd "$(dirname "$0")/.."
source=pkg/ext-linux/act/desktop
image=ext-linux-desktop
docker build --quiet --tag "$image" "$source" >/dev/null
output=$(mktemp -d)
trap 'rm -rf "$output"' EXIT
chmod 777 "$output" # the container's user is another one
# Docker's own profiles refuse the namespaces each desktop runs in, so this run goes without them.
docker run --rm --init --network none --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
  -v "$PWD:/ext:ro" -v "$output:/output" "$image" bash -euc '
  cmake -S /ext/'"$source"'/guest -B /tmp/build -G Ninja -DEXT_DESKTOP_SANITIZE=ON >/dev/null
  cmake --build /tmp/build
  cp /tmp/build/desktop-linux /output/
  export EXT_DESKTOP_OUTSIDER=/tmp/outsider
  # A program of the same user that the desktop did not start: a sibling of the test, not a child.
  (
    until [[ -s $EXT_DESKTOP_OUTSIDER ]]; do sleep 0.05; done
    directory=$(<"$EXT_DESKTOP_OUTSIDER")
    XDG_RUNTIME_DIR=$directory WAYLAND_DISPLAY=wayland-0 exec /tmp/build/desktop/desktop_client "$directory/outsider" ff0000ff 10 10
  ) &
  ctest --test-dir /tmp/build --output-on-failure --parallel 4
'
# With them, the guest must refuse to create a desktop rather than share the user's session.
docker run --rm --init --network none -v "$PWD/$source/guest:/guest:ro" -v "$output:/output:ro" "$image" \
  python3 /guest/test.py --refused /output/desktop-linux
