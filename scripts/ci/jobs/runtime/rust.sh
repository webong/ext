#!/usr/bin/env bash
# runtime/rust: the Rust SDK (pkg/ext-rust): its own checks, its binding of the C engine, statically or
# dynamically linked, and the portable guest core with the Rust binding in WASI.
. "$(dirname "$0")/../lib.sh"
ci_install_zig

# The Rust SDK's own checks
(
export EXT_CROSSLANG_CHECKS="rust" EXT_CROSSLANG_SUITE=0
scripts/plugin-crosslang.sh
)
ci_import_env

# The Rust binding of the C engine and its example host
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="rust" EXT_CENGINE_HOSTS="rust" EXT_CENGINE_C=0
scripts/pledge-cengine.sh
)
ci_import_env

# The Rust binding of the engine's other libraries, which loads them when it runs: once per OS
if [[ "${MATRIX_LINKAGE:-}" != static ]]; then scripts/library-cases.sh rust; fi

# Portable guest core in WASI
(
export EXT_WASI_CORE_BUILD_DIR="$RUNNER_TEMP/ext-wasi-core"
scripts/plugin-wasi-core.sh
)
ci_import_env
