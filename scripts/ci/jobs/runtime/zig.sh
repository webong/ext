#!/usr/bin/env bash
# runtime/zig: the Zig SDK (pkg/ext-zig): its own checks and its binding of the C engine, statically or
# dynamically linked.
. "$(dirname "$0")/../lib.sh"
ci_install_zig

# On Windows: the SDK's own tests, then the example host loads the example guest DLL through
# host.CShared (LoadLibraryExW) and runs the handshake and invoke path. The guest is copied below
# a directory whose name is not ASCII, so the UTF-8 to UTF-16 path conversion is exercised too.
if [[ "$RUNNER_OS" == Windows ]]; then
  build_dir="$RUNNER_TEMP/ext-zig"
  export ZIG_GLOBAL_CACHE_DIR="$build_dir/zig-global" ZIG_LOCAL_CACHE_DIR="$build_dir/zig-cache"
  "$ZIG_BIN" build test --build-file pkg/ext-zig/build.zig --prefix "$build_dir/out"
  "$ZIG_BIN" build --build-file pkg/ext-zig/build.zig --prefix "$build_dir/out"
  guest_dir="$build_dir/gäst-γ"
  mkdir -p "$guest_dir"
  cp "$build_dir/out/bin/ext-zig-guest.dll" "$guest_dir/"
  "$build_dir/out/bin/ext-zig-host.exe" "$(cygpath -w "$guest_dir/ext-zig-guest.dll")"
  # A relative path is refused before anything is loaded.
  if (cd "$guest_dir" && "$build_dir/out/bin/ext-zig-host.exe" ext-zig-guest.dll); then
    echo "host.CShared.open accepted a relative path" >&2
    exit 1
  fi
  exit 0
fi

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
scripts/pledge-cengine.sh
)
ci_import_env

# The Zig binding of the engine's other libraries, which loads them when it runs: once per OS
if [[ "${MATRIX_LINKAGE:-}" != static ]]; then scripts/library-cases.sh zig; fi
