#!/usr/bin/env bash
# base/cto: control (src/cto, with its sandbox contract) on each OS.
. "$(dirname "$0")/../lib.sh"

# The shared libraries of lib/pledge and lib/ledger that the Go hosts and the ledger binding load.
ci_ext_libraries

# The generated binding (ext.sandbox.admission/v1) is what its contract in tests/fixtures generates
python3 scripts/contractgen.py go tests/fixtures/sandbox/admission/v1 --package sandboxadmission --out src/cto/internal/sandboxadmission/wire.go --check

# Test the modules
(
for module in src/cto; do
  (cd "$module" && go test ./...) || exit 1
done
)
ci_import_env
