#!/usr/bin/env bash
# base/ctn: the content manager (src/ctn, with its intelligence contracts) on each OS.
. "$(dirname "$0")/../lib.sh"

# The shared libraries of lib/plugin and lib/ledger that the Go hosts and the ledger binding load.
ci_ext_libraries

# The generated binding of cto.admission/v1 is what the contract in tests/fixtures/cto generates
(
python3 scripts/contractgen.py go tests/fixtures/cto/admission/v1 --package ctoadmission --out src/ctn/internal/ctoadmission/wire.go --check
)

# Test the modules
(
for module in src/ctn; do
  (cd "$module" && go test ./...) || exit 1
done
)
ci_import_env

# Test intelligence contracts with race detector
(
go test -race ./src/ctn/contract/inference/... ./src/ctn/contract/perception/... ./src/ctn/perception/... ./src/ctn/realtime/... -timeout 5m
)
ci_import_env
