#!/usr/bin/env bash
# engine/pledge/bench: the Go and C engines measured against each other over the same guest
# (pkg/ext-go/bench, lib/pledge/bench/report.py), statically or dynamically linked. It measures and
# does not gate: it runs on a push to main and its report is the cell's artifact.
. "$(dirname "$0")/../../lib.sh"

(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-bench"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="" EXT_CENGINE_HOSTS=""
export EXT_CENGINE_SKIP_SANITIZE=1
scripts/pledge-cengine.sh
)
ci_import_env

# The workflow uploads ci-artifacts/ (the cell's artifact) at the end.
(
mkdir -p ci-artifacts
for f in benchmarks.jsonl benchmark-report.md; do
  [ -f "$RUNNER_TEMP/ext-cengine-bench/$f" ] && cp "$RUNNER_TEMP/ext-cengine-bench/$f" ci-artifacts/
done
true
)
