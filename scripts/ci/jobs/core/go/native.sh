#!/usr/bin/env bash
# core/go/native: the Go SDK modules on each OS, and the Go bindings' tests against the real lib/plugin
# and lib/ledger (scripts/ext-go-native.sh): plugin sessions, registry and command scope, the
# supervisor, and the native and linked ledger. On Linux and macOS the libraries are the shared lib
# build (EXT_PLUGIN_BUILD_DIR, EXT_LEDGER_BUILD_DIR).
. "$(dirname "$0")/../../lib.sh"

# The shared libraries of lib/plugin and lib/ledger that the Go modules load.
ci_ext_libraries

# Test the Go SDK modules
(
for module in pkg/ext-go/engine pkg/ext-go/cgoengine pkg/ext-go/hashicorp pkg/ext-go/wasm pkg/ext-go/yaegi pkg/ext-go/core pkg/ext-go/cengine; do
  (cd "$module" && go test ./...) || exit 1
done
)
ci_import_env

# The bindings against the native libraries; every named test must run.
(
export EXT_GO_NATIVE_BUILD_DIR="$RUNNER_TEMP/ext-go-native"
scripts/ext-go-native.sh
)
ci_import_env
