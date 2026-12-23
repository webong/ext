#!/usr/bin/env bash
# runtime/go/native: the Go SDK modules on macOS and Windows (runtime/go/sdk runs them on Linux, with the race
# detector), and on each OS the Go bindings' tests against the real lib/pledge
# and lib/ledger (scripts/ext-go-native.sh): plugin sessions, registry and command scope, the
# supervisor, and the native and linked ledger. On Linux and macOS the libraries are the shared lib
# build (EXT_PLEDGE_BUILD_DIR, EXT_LEDGER_BUILD_DIR).
. "$(dirname "$0")/../../lib.sh"

# The shared libraries of lib/pledge and lib/ledger that the Go modules load.
ci_ext_libraries

# Test the Go SDK modules on macOS and Windows. runtime/go/sdk runs them on Linux, with the race
# detector, so they run once per OS.
if [ "$RUNNER_OS" != Linux ]; then
(
for module in pkg/ext-go/engine pkg/ext-go/cgoengine pkg/ext-go/hashicorp pkg/ext-go/wasm pkg/ext-go/yaegi pkg/ext-go/core pkg/ext-go/cengine; do
  (cd "$module" && go test ./...) || exit 1
done
)
ci_import_env
fi

# The bindings against the native libraries; every named test must run.
(
export EXT_GO_NATIVE_BUILD_DIR="$RUNNER_TEMP/ext-go-native"
scripts/ext-go-native.sh
)
ci_import_env
