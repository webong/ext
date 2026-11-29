#!/usr/bin/env bash
# core/interop: every language against each other through the C engine, statically or dynamically
# linked: the cross-language suite (tests/crosslang) on the Go and C engines, the C engine's own
# suites and benchmarks, and the cross-runtime bridge.
. "$(dirname "$0")/../lib.sh"
ci_install_zig

# Every language's guests and hosts on the Go engine
(
export EXT_CROSSLANG_CHECKS=""
scripts/plugin-crosslang.sh
)
ci_import_env

# The C engine's sanitizer suites, the Go binding, and every example host on one engine
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
# The Go binding's checks; every example host, which the interop runs below reuse.
export EXT_CENGINE_BINDINGS="go" EXT_CENGINE_HOSTS="go rust zig node"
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

# Cross-runtime interoperability
(
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_INTEROP_BUILD_DIR="$RUNNER_TEMP/ext-interop-proof"
export EXT_INTEROP_REUSE_CENGINE="1"
scripts/plugin-interop.sh
)
ci_import_env

# Bidirectional bridge with C-owned sessions
(
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_INTEROP_BUILD_DIR="$RUNNER_TEMP/ext-interop-c"
export EXT_INTEROP_ENGINE="c"
export EXT_INTEROP_REUSE_CENGINE="1"
scripts/plugin-interop.sh
)
ci_import_env
