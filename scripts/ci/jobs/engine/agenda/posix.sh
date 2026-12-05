#!/usr/bin/env bash
# engine/agenda/posix: build lib/agenda and run its fixtures.
. "$(dirname "$0")/../../lib.sh"

(
scripts/agenda-test.sh "$RUNNER_TEMP/agenda"
)
ci_import_env
