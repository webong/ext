#!/usr/bin/env bash
# core/interop bridge: the cross-runtime bridge (scripts/plugin-interop.sh). The Go, Rust, Zig and
# Node example hosts reach HashiCorp guests through `ext bridge`, with the Go side on the Go engine
# and then on C-owned sessions, statically or dynamically linked.
. "$(dirname "$0")/../../lib.sh"
ci_install_zig

# The example hosts the bridge runs, on the engine this cell links; no engine suites or bindings,
# which core/interop crosslang and each language's job run.
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-bridge"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="" EXT_CENGINE_HOSTS="go rust zig node" EXT_CENGINE_C=0
scripts/plugin-cengine.sh
)
ci_import_env

# Cross-runtime interoperability
(
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-bridge"
export EXT_INTEROP_BUILD_DIR="$RUNNER_TEMP/ext-interop-proof"
export EXT_INTEROP_REUSE_CENGINE="1"
scripts/plugin-interop.sh
)
ci_import_env

# Bidirectional bridge with C-owned sessions
(
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-bridge"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_INTEROP_BUILD_DIR="$RUNNER_TEMP/ext-interop-c"
export EXT_INTEROP_ENGINE="c"
export EXT_INTEROP_REUSE_CENGINE="1"
scripts/plugin-interop.sh
)
ci_import_env
