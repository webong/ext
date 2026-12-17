#!/usr/bin/env bash
# Build the ext command (bin/cmd, C++) into BUILD_DIR and print the path of the executable.
# usage: scripts/build-ext-cli.sh BUILD_DIR
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
build=${1:?usage: build-ext-cli.sh BUILD_DIR}
cmake -S "$repo/bin/cmd" -B "$build" -DCMAKE_BUILD_TYPE=Release -DEXT_CLI_BUILD_TESTS=OFF >&2
cmake --build "$build" --target ext --config Release -j 4 >&2
for candidate in ext ext.exe Release/ext.exe; do
  if [[ -f "$build/$candidate" ]]; then printf '%s\n' "$build/$candidate"; exit 0; fi
done
echo "ext was not built in $build" >&2
exit 1
