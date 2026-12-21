#!/usr/bin/env bash
# engine/embed: link the static ledger, Agenda and pledge into a shared library that exports none
# of them, and load it beside Ext's own shared libraries.
. "$(dirname "$0")/../lib.sh"

(
scripts/embed-test.sh "$RUNNER_TEMP/embed"
)
ci_import_env
