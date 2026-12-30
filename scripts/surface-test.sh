#!/usr/bin/env bash
# Build lib/surface and run its tests. Works on Linux, macOS and Windows (MinGW-w64 from an MSYS2
# shell, or MSVC with CC=cl). EXT_SURFACE_SANITIZE names sanitizers to build with, as -fsanitize takes them.
# Usage: scripts/surface-test.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
build=${1:-$(mktemp -d "${TMPDIR:-/tmp}/ext-surface.XXXXXX")}
mkdir -p "$build"
options=(-DCMAKE_BUILD_TYPE=Debug -DEXT_SURFACE_SHARED=ON)
if command -v ninja >/dev/null 2>&1; then options+=(-G Ninja); fi
if [[ -n "${EXT_SURFACE_SANITIZE:-}" ]]; then options+=("-DCMAKE_C_FLAGS=-fsanitize=$EXT_SURFACE_SANITIZE -fno-sanitize-recover=all"); fi
cmake -S lib/surface -B "$build" "${options[@]}"
cmake --build "$build" -j 4
ctest --test-dir "$build" --output-on-failure -C Debug
