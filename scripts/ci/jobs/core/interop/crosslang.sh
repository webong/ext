#!/usr/bin/env bash
# core/interop crosslang: every language against each other through the C engine, statically or
# dynamically linked: the cross-language suite (tests/crosslang) on the Go engine, the C engine's
# sanitizer suites, Go binding and benchmarks, and the suite again on the C engine. The bridge
# runs in core/interop bridge, and each language's example host in its own Core job.
. "$(dirname "$0")/../../lib.sh"
ci_install_zig

# Every language's guests and hosts on the Go engine
(
export EXT_CROSSLANG_CHECKS=""
scripts/plugin-crosslang.sh
)
ci_import_env

# The C engine's sanitizer suites, the Go binding and the Go example host
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="go" EXT_CENGINE_HOSTS="go"
scripts/plugin-cengine.sh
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
