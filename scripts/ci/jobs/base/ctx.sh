#!/usr/bin/env bash
# base/ctx: the context manager (src/ctx, with its web, system and ledger contracts) and its examples on each OS.
. "$(dirname "$0")/../lib.sh"

# The shared libraries of lib/plugin and lib/ledger that the Go hosts and the ledger binding load.
ci_ext_libraries

# Test the modules
(
for module in src/ctx examples/web/go examples/inventory/go; do
  (cd "$module" && go test ./...) || exit 1
done
)
ci_import_env
