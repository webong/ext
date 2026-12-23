#!/usr/bin/env bash
# runtime/es/engine: the Node.js addon binding of the C engine (pkg/ext-ts/engine), statically or
# dynamically linked, and its example host.
. "$(dirname "$0")/../../lib.sh"
(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine"
export EXT_CENGINE_LINKAGE="${MATRIX_LINKAGE:-}"
export EXT_CENGINE_BINDINGS="node" EXT_CENGINE_HOSTS="node" EXT_CENGINE_C=0
scripts/pledge-cengine.sh
)
ci_import_env
