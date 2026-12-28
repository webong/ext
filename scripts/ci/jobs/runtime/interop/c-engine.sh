#!/usr/bin/env bash
# runtime/interop c-engine: the C engine statically or dynamically linked: the Go binding and the Go
# example host, then the cross-language suite (tests/crosslang) with the Go side on the C engine.
# runtime/interop go-engine runs the suite on the Go engine and each language's example host runs in
# its own job. The engine's sanitizer suites and benchmarks are engine/pledge's (sanitize, bench).
. "$(dirname "$0")/../../lib.sh"
ci_install_zig

# The Go binding and the Go example host on the C engine
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-proof"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="go" EXT_CENGINE_HOSTS="go" EXT_CENGINE_C=0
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

