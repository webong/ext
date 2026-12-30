#!/usr/bin/env bash
# engine/surface/windows: build lib/surface with MinGW-w64 and run its tests.
. "$(dirname "$0")/../../lib.sh"

(
ci_msys2 <<'MSYS2'
scripts/surface-test.sh "$RUNNER_TEMP/surface"
MSYS2
)
ci_import_env
