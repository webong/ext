#!/usr/bin/env bash
# engine/agenda/windows-msvc: build lib/agenda with MSVC and run its fixtures.
. "$(dirname "$0")/../../lib.sh"

(
export CC="cl"
scripts/agenda-test.sh "$RUNNER_TEMP/agenda"
)
ci_import_env
