#!/usr/bin/env bash
# core/node/sdk: the TypeScript SDK (pkg/ext-ts) and the Go and TypeScript JSON-line example.
. "$(dirname "$0")/../../lib.sh"
scripts/lang/ts.sh test
scripts/lang/ts.sh typecheck
# The Go example hosts on the canonical C engine, which has no Go fallback: the shared lib build in
# CI (EXT_PLUGIN_BUILD_DIR), else built here.
plugin="${EXT_PLUGIN_BUILD_DIR:-$RUNNER_TEMP/language/plugin}"
if [ -z "${EXT_PLUGIN_BUILD_DIR:-}" ]; then
  cmake -S lib/plugin -B "$plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
  cmake --build "$plugin" --target ext_plugin_host_shared --config Release -j 4
fi
case "$(go env GOOS)" in
  linux) library_suffix=so ;;
  darwin) library_suffix=dylib ;;
  *) echo 'the TypeScript example check requires a POSIX shared-library build' >&2; exit 1 ;;
esac
export EXT_PLUGIN_LIBRARY="$plugin/libext_plugin_host.$library_suffix"
test -f "$EXT_PLUGIN_LIBRARY"
# Exercise both directions of the Go and TypeScript JSON-line example.
go run ./examples/plugins/go/plugin-typescript
go build -o "$RUNNER_TEMP/ext-plugin-example" ./examples/plugins/go/plugin-typescript
node examples/plugins/go/plugin-typescript/host.mjs "$RUNNER_TEMP/ext-plugin-example"
