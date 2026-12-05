#!/usr/bin/env bash
# engine/agenda/windows: build lib/agenda with MinGW-w64 and run its fixtures.
. "$(dirname "$0")/../../lib.sh"

(
ci_msys2 <<'MSYS2'
scripts/agenda-test.sh "$RUNNER_TEMP/agenda"
MSYS2
)
ci_import_env
