#!/usr/bin/env bash
# Builds the macOS terminal guest (pkg/ext-darwin/act/terminal) and runs the shared cases and
# examples/terminal against it.
# Needs pkg/ext-darwin's CExtPledge framework (scripts/ext-darwin-xcframework.sh). EXT_HOST_LIBRARY names the
# engine the cases' host runs on; without it, that is built here.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo 'terminal-darwin.sh needs macOS' >&2; exit 1; }
package=pkg/ext-darwin/act/terminal/Guest
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
if [[ -z ${EXT_HOST_LIBRARY:-} ]]; then
  build="$work/engine"
  cmake -S lib/pledge -B "$build" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
  cmake --build "$build" --target ext_pledge_host_shared -j 4 >/dev/null
  export EXT_HOST_LIBRARY="$build/libext_pledge_host.dylib"
fi
swift build --package-path "$package"
guest="$(swift build --package-path "$package" --show-bin-path)/ExtTerminalGuest"
EXT_TERMINAL_CONFINE=require python3 scripts/terminal-cases.py "$guest" run
python3 scripts/release/pack-resource-guest.py "$package/ext.json" "$guest" "$work/package" darwin any
PYTHONPATH=pkg/ext-python python3 examples/terminal/check.py "$work/package"
