#!/usr/bin/env bash
# Build and exercise the experimental C engine (static by default). No registry publication.
#
# Environment (each list is space-separated; the defaults run everything):
#   EXT_CENGINE_LINKAGE    static or dynamic
#   EXT_CENGINE_BINDINGS   the bindings whose own checks run: go (the cgo binding), rust, zig, node
#   EXT_CENGINE_HOSTS      the example hosts to build and run against the engine: go rust zig node
#   EXT_CENGINE_C          1 runs the engine's own checks (the sanitizer suites, the install check
#                          and the benchmarks); 0 skips them all
#   EXT_CENGINE_SKIP_SANITIZE 1 skips the sanitizer suites and the install check
#   EXT_CENGINE_SKIP_BENCH 1 skips the benchmarks
#   EXT_PLEDGE_BUILD_DIR   an existing Release build of lib/pledge with its shared library
#                          (EXT_BUILD_SHARED=ON, all targets) to use as $EXT_CENGINE_BUILD_DIR/release
#                          instead of building one, as CI's shared build stage provides
set -euo pipefail
cd "$(dirname "$0")/.."
build_dir="${EXT_CENGINE_BUILD_DIR:-}"
if [[ -z "$build_dir" ]]; then build_dir="$(mktemp -d "${TMPDIR:-/tmp}/ext-cengine.XXXXXX")"; fi
mkdir -p "$build_dir"
build_dir="$(cd "$build_dir" && pwd -P)"
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$build_dir/cargo}"
export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$build_dir/zig-global}"
export ZIG_LOCAL_CACHE_DIR="${ZIG_LOCAL_CACHE_DIR:-$build_dir/zig-local}"
bindings=" ${EXT_CENGINE_BINDINGS-go rust zig node} "
hosts=" ${EXT_CENGINE_HOSTS-go rust zig node} "
run_c="${EXT_CENGINE_C:-1}"
run_sanitize="$run_c"; if [[ "${EXT_CENGINE_SKIP_SANITIZE:-0}" == 1 ]]; then run_sanitize=0; fi
for language in $bindings $hosts; do
  case "$language" in go|rust|zig|node) ;; *) echo "unknown C engine language: $language" >&2; exit 2 ;; esac
done
wants_binding() { [[ "$bindings" == *" $1 "* ]]; }
wants_host() { [[ "$hosts" == *" $1 "* ]]; }
wants() { wants_binding "$1" || wants_host "$1"; }
zig_bin="${ZIG_BIN:-zig}"
if wants zig; then test "$("$zig_bin" version)" = 0.17.0; fi
if wants node; then
  node_include="${NODE_INCLUDE_DIR:-$(node -p 'require("path").resolve(process.execPath,"../../include/node")')}"
  test -f "$node_include/node_api.h"
fi
linkage="${EXT_CENGINE_LINKAGE:-static}"
# The Go side reaches the engine through cengine/pledge over its cgo driver (cgoengine/pledge/linked),
# which names no library: the link flags below are the ones it needs.
go_tags=ext_pledge_cgo
# The Rust binding is ext-io's engine module, which names no library: EXT_ENGINE_LINK links
# lib/pledge by its prefix. Its tests build the download helper too.
rust_features=(--features engine,download)
shared_suffix=so
if [[ "$(uname -s)" == Darwin ]]; then shared_suffix=dylib; fi
rust_link="libext_pledge_host_static.a"
engine_link=(-lext_pledge_host_static -lpthread -lm)
if [[ "$(uname -s)" == Linux ]]; then engine_link+=(-ldl); fi
engine_cflags=(-DEXT_PLEDGE_HOST_STATIC)
case "$linkage" in
  static) ;;
  dynamic)
    rust_link="libext_pledge_host.$shared_suffix"
    engine_link=(-lext_pledge_host)
    engine_cflags=(-UEXT_PLEDGE_HOST_STATIC)
    ;;
  *) echo "EXT_CENGINE_LINKAGE must be static or dynamic" >&2; exit 1 ;;
esac
if [[ -n "${EXT_PLEDGE_BUILD_DIR:-}" ]]; then
  # The scripts that reuse this directory (plugin-crosslang.sh) find the engine
  # at release/, so the given build is linked there.
  prebuilt="$(cd "$EXT_PLEDGE_BUILD_DIR" && pwd -P)"
  test -f "$prebuilt/CMakeCache.txt"
  if [[ -e "$build_dir/release" && "$(cd "$build_dir/release" && pwd -P)" != "$prebuilt" ]]; then
    echo "$build_dir/release exists and is not EXT_PLEDGE_BUILD_DIR ($prebuilt)" >&2
    exit 1
  fi
  ln -sfn "$prebuilt" "$build_dir/release"
else
  cmake -S lib/pledge -B "$build_dir/release" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
  cmake --build "$build_dir/release" -j 4
fi
export CGO_LDFLAGS="${CGO_LDFLAGS:-} -L$build_dir/release -Wl,-rpath,$build_dir/release ${engine_link[*]}"
export CGO_CFLAGS="${CGO_CFLAGS:-} -I$PWD/lib/pledge/include ${engine_cflags[*]}" # ext-go carries no headers: point it at the engine's
export EXT_CENGINE_GUEST="$build_dir/go-guest"
go build -o "$EXT_CENGINE_GUEST" ./tests/crosslang/testdata/go-guest
if wants_binding go; then (unset EXT_PLEDGE_LIBRARY; go test -tags "$go_tags" -race -count=1 -timeout=90s ./pkg/ext-go/cgoengine/pledge/linked); fi
python3 - "$build_dir" <<'PY'
import json, pathlib, sys, datetime
p=pathlib.Path(sys.argv[1]);d=json.loads(pathlib.Path('lib/pledge/testdata/v1/descriptor.json').read_text())
(p/'descriptor.json').write_text(json.dumps(d))
for op in ['echo','public-error','wait']:
 r=dict(apiVersion='ext.io.pc/v1',id='1',plugin=d['identity'],contract=dict(name='ext.conformance',version='v1'),operation=op,deadline='2099-01-01T00:00:00Z',payload=dict(value=7))
 (p/(op+'.json')).write_text(json.dumps(r))
PY
# The Rust, Zig and Node.js tests of progress events, reverse calls and data endpoints
# run the engine's scripted test guest and the shared endpoint fixture.
export EXT_REVERSE_TEST_GUEST="$build_dir/release/ext_reverse_test"
"$EXT_REVERSE_TEST_GUEST" --descriptor > "$build_dir/reverse-descriptor.json"
export EXT_REVERSE_TEST_DESCRIPTOR="$build_dir/reverse-descriptor.json"
export EXT_ENDPOINT_CASES="$PWD/lib/pledge/testdata/v1/endpoint-cases.json"
# ... and the guest registry tests run the relay guest of the shared registry cases.
export EXT_REGISTRY_TEST_GUEST="$build_dir/release/ext_registry_test"
export EXT_REGISTRY_CASES="$PWD/lib/pledge/testdata/v1/registry-cases.json"
if [[ "$run_sanitize" == 1 ]]; then
  cmake -S lib/pledge -B "$build_dir/sanitize" -DCMAKE_BUILD_TYPE=Debug -DEXT_SANITIZE=ON
  cmake --build "$build_dir/sanitize" -j 4
  "$build_dir/sanitize/ext_pledge_guest_core_test"
  "$build_dir/sanitize/ext_reactor_test"
  "$build_dir/sanitize/ext_resources_test"
  "$build_dir/sanitize/ext_confine_test"
  "$build_dir/sanitize/ext_terminal_test"
  "$build_dir/sanitize/ext_limits_test"
  "$build_dir/sanitize/ext_tree_limits_test"
  "$build_dir/sanitize/ext_frames_test"
  "$build_dir/sanitize/ext_reverse_test"
  "$build_dir/sanitize/ext_registry_test" lib/pledge/testdata/v1/registry-cases.json
  "$build_dir/sanitize/ext_backend_test"
  "$build_dir/sanitize/ext_socket_test"
  "$build_dir/sanitize/ext_surface_rules_test" tests/fixtures/system
  "$build_dir/sanitize/ext_surface_desktops_test"
  "$build_dir/sanitize/ext_surface_user_test"
  "$build_dir/sanitize/ext_shared_library_test"
  # The same Go-built C ABI guest the Go loader runs, through the engine's shared-library backend.
  case "$(uname -s)" in Darwin) shared_ext=dylib ;; *) shared_ext=so ;; esac
  go build -buildmode=c-shared -o "$build_dir/go-shared.$shared_ext" ./tests/crosslang/testdata/go-shared
  "$build_dir/sanitize/ext_shared_library_test" "$build_dir/go-shared.$shared_ext" lib/pledge/testdata/v1/descriptor.json
  "$build_dir/sanitize/ext_endpoint_test" lib/pledge/testdata/v1/endpoint-cases.json
  "$build_dir/sanitize/ext_event_streams_test" lib/pledge/testdata/v1/stream-cases.json
  "$build_dir/sanitize/ext_stream_host_test"
  "$build_dir/sanitize/ext_fixtures_test" lib/pledge/testdata/v1
  "$build_dir/sanitize/ext_host_native_test" "$EXT_CENGINE_GUEST" "$build_dir/descriptor.json" "$build_dir/echo.json" "$build_dir/wait.json"
  "$build_dir/sanitize/ext_store_test" "$build_dir/sanitize/store-package"
  "$build_dir/sanitize/ext_fs_write_test" "$build_dir/sanitize/fs-write"
  "$build_dir/sanitize/ext_fs_read_test" "$build_dir/sanitize/fs-read"
  "$build_dir/sanitize/ext_store_lifecycle_test" "$build_dir/sanitize/store-lifecycle"
  "$build_dir/sanitize/ext_store_roots_test" "$build_dir/sanitize/store-roots"
  "$build_dir/sanitize/ext_store_resolve_test" "$build_dir/sanitize/store-resolve"
  "$build_dir/sanitize/ext_store_archive_test" lib/pledge/testdata/v1 "$build_dir/sanitize/store-archive"
  "$build_dir/sanitize/ext_package_run_test"
  "$build_dir/sanitize/ext_package_seal_test"
  "$build_dir/sanitize/ext_trust_test" "$build_dir/sanitize/trust.json"
  "$build_dir/sanitize/ext_interface_test" "$build_dir/sanitize/interface"
  cmake -S lib/pledge -B "$build_dir/thread-sanitize" -DCMAKE_BUILD_TYPE=Debug -DEXT_THREAD_SANITIZE=ON
  cmake --build "$build_dir/thread-sanitize" -j 4
  "$build_dir/thread-sanitize/ext_pledge_guest_core_test"
  "$build_dir/thread-sanitize/ext_reactor_test"
  "$build_dir/thread-sanitize/ext_resources_test"
  "$build_dir/thread-sanitize/ext_confine_test"
  "$build_dir/thread-sanitize/ext_terminal_test"
  "$build_dir/thread-sanitize/ext_limits_test"
  "$build_dir/thread-sanitize/ext_tree_limits_test"
  "$build_dir/thread-sanitize/ext_frames_test"
  "$build_dir/thread-sanitize/ext_reverse_test"
  "$build_dir/thread-sanitize/ext_registry_test" lib/pledge/testdata/v1/registry-cases.json
  "$build_dir/thread-sanitize/ext_backend_test"
  "$build_dir/thread-sanitize/ext_socket_test"
  "$build_dir/thread-sanitize/ext_surface_rules_test" tests/fixtures/system
  "$build_dir/thread-sanitize/ext_surface_desktops_test"
  "$build_dir/thread-sanitize/ext_surface_user_test"
  "$build_dir/thread-sanitize/ext_shared_library_test"
  "$build_dir/thread-sanitize/ext_endpoint_test" lib/pledge/testdata/v1/endpoint-cases.json
  "$build_dir/thread-sanitize/ext_event_streams_test" lib/pledge/testdata/v1/stream-cases.json
  "$build_dir/thread-sanitize/ext_stream_host_test"
  "$build_dir/thread-sanitize/ext_fixtures_test" lib/pledge/testdata/v1
  "$build_dir/thread-sanitize/ext_host_native_test" "$EXT_CENGINE_GUEST" "$build_dir/descriptor.json" "$build_dir/echo.json" "$build_dir/wait.json"
  "$build_dir/thread-sanitize/ext_store_test" "$build_dir/thread-sanitize/store-package"
  "$build_dir/thread-sanitize/ext_fs_write_test" "$build_dir/thread-sanitize/fs-write"
  "$build_dir/thread-sanitize/ext_fs_read_test" "$build_dir/thread-sanitize/fs-read"
  "$build_dir/thread-sanitize/ext_store_lifecycle_test" "$build_dir/thread-sanitize/store-lifecycle"
  "$build_dir/thread-sanitize/ext_store_roots_test" "$build_dir/thread-sanitize/store-roots"
  "$build_dir/thread-sanitize/ext_store_resolve_test" "$build_dir/thread-sanitize/store-resolve"
  "$build_dir/thread-sanitize/ext_store_archive_test" lib/pledge/testdata/v1 "$build_dir/thread-sanitize/store-archive"
  "$build_dir/thread-sanitize/ext_package_run_test"
  "$build_dir/thread-sanitize/ext_package_seal_test"
  "$build_dir/thread-sanitize/ext_trust_test" "$build_dir/thread-sanitize/trust.json"
  "$build_dir/thread-sanitize/ext_interface_test" "$build_dir/thread-sanitize/interface"
fi
if wants_binding go; then
  for foreign in "${EXT_CENGINE_RUST_GUEST:-}" "${EXT_CENGINE_ZIG_GUEST:-}"; do
    if [[ -n "$foreign" ]]; then
      EXT_CENGINE_GUEST="$foreign" go test -tags "$go_tags" -race -count=1 -run '^TestConformance$' ./pkg/ext-go/cgoengine/pledge
    fi
  done
fi
if wants_binding rust; then
  cargo fmt --manifest-path pkg/ext-rust/Cargo.toml -- --check
  EXT_ENGINE_LINK="ext_pledge=$build_dir/release/$rust_link" EXT_ENGINE_LDFLAGS="-lpthread -lm" RUSTFLAGS="-C link-arg=-Wl,-rpath,$build_dir/release" cargo test "${rust_features[@]}" --locked --manifest-path pkg/ext-rust/Cargo.toml
fi
if wants_binding zig; then
  "$zig_bin" fmt --check pkg/ext-zig/engine
  # The binding reads the event streams of the SDK's example.
  "$zig_bin" build --build-file pkg/ext-zig/build.zig --prefix "$build_dir/zig-sdk"
  EXT_ZIG_STREAMS_GUEST="$build_dir/zig-sdk/bin/ext-zig-streams" \
    "$zig_bin" build --build-file pkg/ext-zig/engine/build.zig -Dengine-include="$PWD/lib/pledge/include" -Dengine-lib="$build_dir/release" -Dshared="$([[ "$linkage" == dynamic ]] && echo true || echo false)" test
fi
if wants_host rust; then
  EXT_ENGINE_LINK="ext_pledge=$build_dir/release/$rust_link" EXT_ENGINE_LDFLAGS="-lpthread -lm" RUSTFLAGS="-C link-arg=-Wl,-rpath,$build_dir/release" cargo build "${rust_features[@]}" --locked --manifest-path pkg/ext-rust/Cargo.toml --example engine_host
fi
if wants_host zig; then
  "$zig_bin" fmt --check pkg/ext-zig/examples/cengine/main.zig
  "$zig_bin" build-exe pkg/ext-zig/examples/cengine/main.zig -O ReleaseSafe -L "$build_dir/release" "${engine_link[@]}" -lc -rpath "$build_dir/release" -femit-bin="$build_dir/zig-host"
fi
node_link=()
if [[ "$(uname -s)" == Darwin ]]; then node_link=(-undefined dynamic_lookup); fi
if wants_host node; then
  "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -O2 -shared -fPIC "${node_link[@]}" -I "$node_include" -I lib/pledge/include pkg/ext-ts/examples/cengine/addon.c -L "$build_dir/release" "${engine_link[@]}" "${engine_cflags[@]}" -Wl,-rpath,"$build_dir/release" -o "$build_dir/ext_pledge_host.node"
fi
if wants_binding node; then
  "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -O2 -shared -fPIC "${node_link[@]}" -I "$node_include" -I lib/pledge/include pkg/ext-ts/engine/addon.c -L "$build_dir/release" "${engine_link[@]}" "${engine_cflags[@]}" -Wl,-rpath,"$build_dir/release" -o "$build_dir/ext_engine.node"
  EXT_ENGINE_ADDON="$build_dir/ext_engine.node" node --test pkg/ext-ts/engine/test.mjs pkg/ext-ts/engine/source.test.mjs
fi
inputs=("$EXT_CENGINE_GUEST" "$build_dir/descriptor.json" "$build_dir/echo.json" "$build_dir/public-error.json")
if wants_host go; then
  go build -tags "$go_tags" -o "$build_dir/go-host" ./pkg/ext-go/cgoengine/pledge/examples/host
  "$build_dir/go-host" "${inputs[@]}" > "$build_dir/go.jsonl"
fi
if wants_host rust; then "$CARGO_TARGET_DIR/debug/examples/engine_host" "$EXT_CENGINE_GUEST" "$build_dir/descriptor.json" "$build_dir/echo.json" "$build_dir/public-error.json" > "$build_dir/rust.jsonl"; fi
if wants_host zig; then "$build_dir/zig-host" "${inputs[@]}" > "$build_dir/zig.jsonl"; fi
if wants_host node; then node pkg/ext-ts/examples/cengine/host.cjs "$build_dir/ext_pledge_host.node" "${inputs[@]}" > "$build_dir/node.jsonl"; fi
python3 - "$build_dir" $hosts <<'PY'
import json,pathlib,sys
p=pathlib.Path(sys.argv[1])
for language in sys.argv[2:]:
 rows=[json.loads(line) for line in (p/(language+'.jsonl')).read_text().splitlines()]
 assert len(rows)==2 and rows[0]['payload']=={'value':7},(language,rows)
 assert rows[1]['error']['code']=='busy' and rows[1]['error']['retryAfterMilliseconds']==10,(language,rows)
print('These hosts used the same C engine successfully:', ', '.join(sys.argv[2:]) or 'none')
PY
if [[ "$run_sanitize" == 1 ]]; then EXT_CENGINE_BUILD_DIR="$build_dir" scripts/pledge-cengine-install.sh; fi
if [[ "${EXT_CENGINE_SKIP_BENCH:-0}" == 1 || "$run_c" != 1 ]]; then
  echo "Conformance artifacts: $build_dir"
  exit 0
fi
go build -tags "$go_tags" -o "$build_dir/bench" ./pkg/ext-go/bench
: > "$build_dir/benchmarks.jsonl"
# Each sample is a fresh process. Alternate order to reduce warm-cache bias.
for repetition in 1 2 3; do
  for shape in '16 1000 1' '1024 1000 1' '1048576 50 1' '1024 1000 8'; do
    read -r size iterations concurrency <<< "$shape"
    engines=(go c); if [[ "$repetition" == 2 ]]; then engines=(c go); fi
    for engine in "${engines[@]}"; do
      "$build_dir/bench" "$engine" "$EXT_CENGINE_GUEST" "$size" "$iterations" "$concurrency" >> "$build_dir/benchmarks.jsonl" ||
        { echo "bench $engine $size $iterations $concurrency (repetition $repetition) failed" >&2; exit 1; }
    done
  done
done
python3 lib/pledge/bench/report.py "$build_dir/benchmarks.jsonl" > "$build_dir/benchmark-report.md"
cat "$build_dir/benchmark-report.md"
echo "Artifacts and raw measurements: $build_dir"
