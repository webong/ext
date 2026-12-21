#!/usr/bin/env bash
# Compile and execute the portable C guest core and its Rust binding in WASI.
set -euo pipefail
cd "$(dirname "$0")/.."
build_dir="${EXT_WASI_CORE_BUILD_DIR:-}"
if [[ -z "$build_dir" ]]; then build_dir="$(mktemp -d "${TMPDIR:-/tmp}/ext-wasi-core.XXXXXX")"; fi
mkdir -p "$build_dir"
build_dir="$(cd "$build_dir" && pwd -P)"
zig_bin="$(command -v "${ZIG_BIN:-zig}")"
test "$("$zig_bin" version)" = 0.17.0
export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$build_dir/zig-global}"
cmake -S lib/pledge -B "$build_dir/core" -DEXT_BUILD_HOST=OFF \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$PWD/lib/pledge/cmake/wasi-zig.cmake" \
  -DEXT_ZIG="$zig_bin"
cmake --build "$build_dir/core" -j 4
go run ./pkg/ext-go/wasm/runtime/cmd/wasirun "$build_dir/core/ext_pledge_guest_core_test"
EXT_ENGINE_LIB_DIR="$build_dir/core" CARGO_TARGET_DIR="$build_dir/cargo" \
  cargo build --locked --manifest-path pkg/ext-rust/Cargo.toml \
  --target wasm32-wasip1 --no-default-features --features pledge-guest --example pledge_guest
go run ./pkg/ext-go/wasm/runtime/cmd/wasirun "$build_dir/cargo/wasm32-wasip1/debug/examples/pledge_guest.wasm"
echo "Portable guest artifacts: $build_dir"
