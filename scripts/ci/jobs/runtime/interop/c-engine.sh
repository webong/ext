#!/usr/bin/env bash
# runtime/interop c-engine: the C engine statically or dynamically linked: its sanitizer suites, the Go
# binding, the Go example host and the benchmarks, then the cross-language suite (tests/crosslang)
# with the Go side on the C engine. runtime/interop go-engine runs the suite on the Go engine, the
# bridge runs in runtime/interop bridge, and each language's example host in its own Core job.
. "$(dirname "$0")/../../lib.sh"
ci_install_zig

# The C engine's sanitizer suites, the Go binding and the Go example host
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="go" EXT_CENGINE_HOSTS="go"
scripts/pledge-cengine.sh
)
ci_import_env

# Foreign runtime conformance through the C session
(
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CROSSLANG_ENGINE="c"
export EXT_CROSSLANG_CHECKS=""
scripts/plugin-crosslang.sh
)
ci_import_env

# Preserve prototype measurements: the workflow uploads ci-artifacts/ (the cell's artifact) at the end.
(
mkdir -p ci-artifacts
for f in benchmarks.jsonl benchmark-report.md; do
  [ -f "$RUNNER_TEMP/ext-cengine-proof/$f" ] && cp "$RUNNER_TEMP/ext-cengine-proof/$f" ci-artifacts/
done
true
)
