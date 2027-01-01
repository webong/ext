#!/usr/bin/env bash
# Builds the Linux terminal guest (pkg/ext-linux/act/terminal) in a container and runs the shared cases
# and examples/terminal against it, under AddressSanitizer and UndefinedBehaviorSanitizer. Requires Docker.
#
#   linux-terminal.sh [PACKAGE ARCH]   with arguments, also builds the guest a release ships, runs the cases
#                                      and seals it as the new directory PACKAGE and PACKAGE.zip
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $# == 0 || $# == 2 ]] || { echo 'usage: linux-terminal.sh [PACKAGE ARCH]' >&2; exit 2; }
source=pkg/ext-linux/act/terminal
image=ext-linux-terminal
docker build --quiet --tag "$image" "$source" >/dev/null
output=$(mktemp -d)
trap 'rm -rf "$output"' EXIT
chmod 777 "$output" # the container's user is another one
# Docker's own filter refuses the calls a program is confined with.
docker run --rm --init --network none --security-opt seccomp=unconfined -v "$PWD:/ext:ro" -v "$output:/output" \
  -e RELEASE="${1:+yes}" -e EXT_TERMINAL_CONFINE -e PYTHONDONTWRITEBYTECODE=1 "$image" bash -euc '
  # Apart, and at the same time.
  build() { cmake -S "$1" -B "$2" -G Ninja "${@:4}" >"$2.log" 2>&1 && cmake --build "$2" --target "$3" >>"$2.log" 2>&1 || { cat "$2.log" >&2; exit 1; }; }
  build /ext/lib/pledge /tmp/engine ext_pledge_host_shared -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON & engine=$!
  build /ext/'"$source"'/guest /tmp/build all -DEXT_TERMINAL_SANITIZE=ON & guest=$!
  if [[ -n $RELEASE ]]; then
    build /ext/'"$source"'/guest /tmp/release terminal-linux -DCMAKE_BUILD_TYPE=Release -DEXT_GUEST_RELEASE=ON & release=$!
    wait $release
    strip /tmp/release/terminal-linux
    cp /tmp/release/terminal-linux /output/
  fi
  wait $engine
  wait $guest
  export EXT_HOST_LIBRARY=/tmp/engine/libext_pledge_host.so EXT_TERMINAL_CONFINE
  ctest --test-dir /tmp/build --output-on-failure
  python3 /ext/scripts/release/pack-resource-guest.py /ext/'"$source"'/guest/ext.json /tmp/build/terminal-linux /tmp/package linux any
  PYTHONPATH=/ext/pkg/ext-python python3 /ext/examples/terminal/check.py /tmp/package
  [[ -z $RELEASE ]] || python3 /ext/scripts/terminal-cases.py /tmp/release/terminal-linux run
'
if [[ $# == 2 ]]; then
  python3 scripts/release/pack-resource-guest.py "$source/guest/ext.json" "$output/terminal-linux" "$1" linux "$2"
fi
