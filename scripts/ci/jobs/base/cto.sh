#!/usr/bin/env bash
# base/cto: containment (src/cto) and its sandbox contract (src/cto/sandbox) on each OS.
. "$(dirname "$0")/../lib.sh"

# The shared libraries of lib/plugin and lib/ledger that the Go hosts and the ledger binding load.
ci_ext_libraries

# Test the modules
(
for module in src/cto src/cto/sandbox; do
  (cd "$module" && go test ./...) || exit 1
done
)
ci_import_env
