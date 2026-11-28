#!/usr/bin/env bash
# core/zig: the Zig SDK (pkg/ext-zig): its own checks and its binding of the C engine, statically or
# dynamically linked.
. "$(dirname "$0")/../lib.sh"
ci_install_zig

# The Zig SDK's own checks
(
export EXT_CROSSLANG_CHECKS="zig" EXT_CROSSLANG_SUITE=0
scripts/plugin-crosslang.sh
)
ci_import_env

# The Zig binding of the C engine and its example host
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="zig" EXT_CENGINE_HOSTS="zig" EXT_CENGINE_C=0
scripts/plugin-cengine.sh
)
ci_import_env
