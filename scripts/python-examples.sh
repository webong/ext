#!/usr/bin/env bash
# Checks the examples whose host is Python (examples/test-runner) against this checkout's engine and
# ext_io. Needs Python 3.8 or later, and CMake with a C compiler unless EXT_PLEDGE_BUILD_DIR names a
# build of lib/pledge with its shared library.
# Usage: scripts/python-examples.sh
set -euo pipefail
cd "$(dirname "$0")/.."
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-examples.XXXXXX")"
trap 'rm -rf "$work"' EXIT
case "$(uname -s)" in Darwin) suffix=dylib ;; *) suffix=so ;; esac

build="${EXT_PLEDGE_BUILD_DIR:-}"
if [[ -z "$build" ]]; then
  build="$work/pledge"
  cmake -S lib/pledge -B "$build" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
  cmake --build "$build" --target ext_pledge_host_shared -j 4 >/dev/null
fi
export EXT_HOST_LIBRARY="$build/libext_pledge_host.$suffix"

# An environment of its own, as a user has: a grant names it, and not this checkout.
"${PYTHON:-python3}" -m venv --without-pip "$work/venv"
python="$work/venv/bin/python"
cp -R pkg/ext-python/ext_io "$("$python" -c 'import sysconfig; print(sysconfig.get_path("purelib"))')/"

echo "== examples/test-runner"
"$python" examples/test-runner/check.py
