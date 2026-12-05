#!/usr/bin/env bash
# Build lib/agenda and run its fixture runner. Works on Linux, macOS and Windows (MinGW-w64 from an
# MSYS2 shell, or MSVC with CC=cl). lib/agenda compiles the shared parser and hash in util/.
# Usage: scripts/agenda-test.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
build=${1:-$(mktemp -d "${TMPDIR:-/tmp}/ext-agenda.XXXXXX")}
mkdir -p "$build"
generator=()
if command -v ninja >/dev/null 2>&1; then generator=(-G Ninja); fi
cmake -S lib/agenda -B "$build" "${generator[@]}" -DCMAKE_BUILD_TYPE=Debug -DEXT_AGENDA_SHARED=ON
cmake --build "$build" -j 4
ctest --test-dir "$build" --output-on-failure -C Debug
