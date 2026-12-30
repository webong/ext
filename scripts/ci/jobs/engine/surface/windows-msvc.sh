#!/usr/bin/env bash
# engine/surface/windows-msvc: build lib/surface with MSVC and run its tests.
. "$(dirname "$0")/../../lib.sh"

(
export CC="cl"
scripts/surface-test.sh "$RUNNER_TEMP/surface"
)
ci_import_env
