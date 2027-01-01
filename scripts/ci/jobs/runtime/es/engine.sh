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

# The binding of the engine's other libraries, which loads them when it runs: once per OS, and on Linux
# in every runtime it supports.
if [[ "${MATRIX_LINKAGE:-}" == static ]]; then exit 0; fi
if [[ "$(uname -s)-$(uname -m)" == Linux-x86_64 ]]; then
  # fetch NAME URL SHA256
  fetch() {
    curl -fsSL "$2" -o "$RUNNER_TEMP/$1"
    echo "$3  $RUNNER_TEMP/$1" | sha256sum --check --quiet
  }
  fetch node.tar.xz https://nodejs.org/dist/v26.5.0/node-v26.5.0-linux-x64.tar.xz \
    9f619528f1db5ddc41dccf54211066fb42228d69a156733c69cb9d6cc92e358c
  fetch bun.zip https://github.com/oven-sh/bun/releases/download/bun-v1.3.14/bun-linux-x64.zip \
    951ee2aee855f08595aeec6225226a298d3fea83a3dcd6465c09cbccdf7e848f
  fetch deno.zip https://github.com/denoland/deno/releases/download/v2.9.10/deno-x86_64-unknown-linux-gnu.zip \
    8ce63c0f2940d01c56d01c24669876398f2308ace98791f0648e882e09cb2b63
  tar -xJf "$RUNNER_TEMP/node.tar.xz" -C "$RUNNER_TEMP"
  unzip -q "$RUNNER_TEMP/bun.zip" -d "$RUNNER_TEMP"
  unzip -q "$RUNNER_TEMP/deno.zip" -d "$RUNNER_TEMP/deno"
  export EXT_NODE_FFI="$RUNNER_TEMP/node-v26.5.0-linux-x64/bin/node"
  export EXT_BUN="$RUNNER_TEMP/bun-linux-x64/bun" EXT_DENO="$RUNNER_TEMP/deno/deno"
fi
scripts/library-cases.sh node
