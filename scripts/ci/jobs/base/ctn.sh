#!/usr/bin/env bash
# base/ctn: the content manager (src/ctn, with its intelligence contracts) on each OS.
. "$(dirname "$0")/../lib.sh"

# The shared libraries of lib/pledge and lib/ledger that the Go hosts and the ledger binding load.
ci_ext_libraries

# The generated bindings (ext.sandbox.admission/v1, ext.content.verify/v1) are what their contracts in tests/fixtures generate
(
python3 scripts/contractgen.py go tests/fixtures/sandbox/admission/v1 --package sandboxadmission --out src/ctn/internal/sandboxadmission/wire.go --check
python3 scripts/contractgen.py go tests/fixtures/content/verify/v1 --package contentverify --out src/ctn/internal/contentverify/wire.go --check
# The intelligence contracts have no binding in this repository yet; what they generate must compile.
out=$(mktemp -d)
for contract in inference tensor realtime perception; do
  python3 scripts/contractgen.py go "tests/fixtures/intelligence/$contract/v1" --package "$contract" --out "$out/$contract/wire.go"
  (cd "$out/$contract" && GOWORK=off go vet wire.go)
done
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
