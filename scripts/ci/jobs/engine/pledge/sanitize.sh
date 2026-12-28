#!/usr/bin/env bash
# engine/pledge/sanitize: lib/pledge's suites under the address, undefined-behavior and thread
# sanitizers, with the Go-built test guests they run, and the check that the installed package
# builds a consumer. No binding or host runs here: runtime/interop c-engine and each language's
# jobs run those against the engine.
. "$(dirname "$0")/../../lib.sh"

(
export CC="clang"
export EXT_CENGINE_BUILD_DIR="$RUNNER_TEMP/ext-cengine-sanitize"
export EXT_CENGINE_BINDINGS="" EXT_CENGINE_HOSTS=""
export EXT_CENGINE_SKIP_BENCH=1
scripts/pledge-cengine.sh
)
ci_import_env
