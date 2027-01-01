#!/usr/bin/env bash
# Build the C plugin engine and run its native tests, then the Go suites that link
# against it. Works on Linux, macOS and Windows (MinGW-w64, from an MSYS2 shell).
# Usage: scripts/pledge-test.sh [build-dir]
# EXT_ENGINE_C_ONLY=1 stops after the native tests, for toolchains cgo cannot use (MSVC).
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
build=${1:-$(mktemp -d "${TMPDIR:-/tmp}/ext-engine.XXXXXX")}
mkdir -p "$build"
build=$(cd "$build" && pwd)
exe=""
race=(-race)
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) exe=.exe; race=() ;; # no thread sanitizer on this toolchain
esac
winpath() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }
python=$(command -v python3 || command -v python)
generator=()
if command -v ninja >/dev/null 2>&1; then generator=(-G Ninja); fi

cmake -S lib/pledge -B "$build/plugin" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
cmake --build "$build/plugin" -j 4

guest="$build/go-guest$exe"
go build -o "$guest" ./tests/crosslang/testdata/go-guest

"$python" - "$build" <<'PY'
import json, pathlib, sys
p = pathlib.Path(sys.argv[1])
d = json.loads(pathlib.Path('lib/pledge/testdata/v1/descriptor.json').read_text())
(p / 'descriptor.json').write_text(json.dumps(d))
for op in ['echo', 'public-error', 'wait']:
    r = dict(apiVersion='ext.io.pc/v1', id='1', plugin=d['identity'],
             contract=dict(name='ext.conformance', version='v1'), operation=op,
             deadline='2099-01-01T00:00:00Z', payload=dict(value=7))
    (p / (op + '.json')).write_text(json.dumps(r))
PY

echo "== native tests"
"$build/plugin/ext_pledge_guest_core_test$exe"
"$build/plugin/ext_reactor_test$exe"
"$build/plugin/ext_resources_test$exe"
"$build/plugin/ext_confine_test$exe"
"$build/plugin/ext_terminal_test$exe"
"$build/plugin/ext_limits_test$exe"
"$build/plugin/ext_tree_limits_test$exe"
"$build/plugin/ext_frames_test$exe"
"$build/plugin/ext_reverse_test$exe"
"$build/plugin/ext_registry_test$exe" "$(winpath "$root/lib/pledge/testdata/v1/registry-cases.json")"
"$build/plugin/ext_backend_test$exe"
"$build/plugin/ext_socket_test$exe"
"$build/plugin/ext_shared_library_test$exe"
"$build/plugin/ext_surface_rules_test$exe" "$(winpath "$root/tests/fixtures/system")"
"$build/plugin/ext_surface_desktops_test$exe"
"$build/plugin/ext_surface_user_test$exe"
"$build/plugin/ext_endpoint_test$exe" "$(winpath "$root/lib/pledge/testdata/v1/endpoint-cases.json")"
"$build/plugin/ext_event_streams_test$exe" "$(winpath "$root/lib/pledge/testdata/v1/stream-cases.json")"
"$build/plugin/ext_stream_host_test$exe"
"$build/plugin/ext_fixtures_test$exe" "$(winpath "$root/lib/pledge/testdata/v1")"
"$build/plugin/ext_host_native_test$exe" "$(winpath "$guest")" "$(winpath "$build/descriptor.json")" "$(winpath "$build/echo.json")" "$(winpath "$build/wait.json")"
"$build/plugin/ext_store_test$exe" "$(winpath "$build/store-package")"
"$build/plugin/ext_fs_write_test$exe" "$(winpath "$build/fs-write")"
"$build/plugin/ext_fs_read_test$exe" "$(winpath "$build/fs-read")"
"$build/plugin/ext_store_lifecycle_test$exe" "$(winpath "$build/store-lifecycle")"
"$build/plugin/ext_store_roots_test$exe" "$(winpath "$build/store-roots")"
"$build/plugin/ext_store_resolve_test$exe" "$(winpath "$build/store-resolve")"
"$build/plugin/ext_store_archive_test$exe" "$(winpath "$root/lib/pledge/testdata/v1")" "$(winpath "$build/store-archive")"
"$build/plugin/ext_package_run_test$exe"
"$build/plugin/ext_package_seal_test$exe"
"$build/plugin/ext_trust_test$exe" "$(winpath "$build/trust.json")"
"$build/plugin/ext_interface_test$exe" "$(winpath "$build/interface")"

if [ -n "${EXT_ENGINE_C_ONLY:-}" ]; then
  echo "native engine tests passed (EXT_ENGINE_C_ONLY: Go suites skipped)"
  exit 0
fi

echo "== the shared-library backend on the Go-built C ABI guest the Go loader runs"
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) shared_ext=dll ;;
  Darwin) shared_ext=dylib ;;
  *) shared_ext=so ;;
esac
go build -buildmode=c-shared -o "$build/go-shared.$shared_ext" ./tests/crosslang/testdata/go-shared
"$build/plugin/ext_shared_library_test$exe" "$(winpath "$build/go-shared.$shared_ext")" "$(winpath "$root/lib/pledge/testdata/v1/descriptor.json")"

# The shared host library: the no-cgo build of cgoengine and the purego binding load it.
host_library=$(find "$build/plugin" -maxdepth 1 \( -name 'libext_pledge_host.so' -o -name 'libext_pledge_host.dylib' -o -name '*ext_pledge_host*.dll' \) | head -n 1)
[ -n "$host_library" ] || { echo "no shared host library in $build/plugin" >&2; exit 1; }
# A MinGW-built DLL imports the MinGW runtime (libgcc_s, libwinpthread). Windows loads a library's
# dependencies from its own directory and the system directories, never from PATH, as the Go
# loader (LoadLibraryExW) asks, so the runtime DLLs it imports are copied next to it, as
# scripts/host-cases.sh does. Without ldd (an MSVC build) there is nothing to copy.
if command -v cygpath >/dev/null 2>&1 && command -v ldd >/dev/null 2>&1; then
  { ldd "$host_library" || true; } | awk '$3 ~ /^\/(mingw|ucrt|clang)[a-z0-9]*\/bin\// { print $3 }' |
    while read -r dependency; do
      [[ -e "$dependency" && ! -e "$(dirname "$host_library")/${dependency##*/}" ]] || continue
      cp "$dependency" "$(dirname "$host_library")/"
    done
fi
# ldd reports nothing usable for an ARM64 image under MSYS2, so the toolchain's runtime DLLs are
# also taken from the compiler's own bin directory: winpthreads, and libc++ and libunwind for clang.
if command -v cygpath >/dev/null 2>&1; then
  compiler="$(command -v "${CC:-cc}" 2>/dev/null || command -v clang 2>/dev/null || command -v gcc 2>/dev/null || true)"
  if [[ -n "$compiler" ]]; then
    for runtime_dll in libwinpthread-1.dll libgcc_s_seh-1.dll libc++.dll libunwind.dll; do
      [[ -f "$(dirname "$compiler")/$runtime_dll" && ! -e "$(dirname "$host_library")/$runtime_dll" ]] || continue
      cp "$(dirname "$compiler")/$runtime_dll" "$(dirname "$host_library")/"
    done
  fi
fi
echo "== the engine's Go API over its cgo driver, linked against the engine (pkg/ext-go/cgoengine/pledge/linked)"
# The driver names no library: link the built one by path; Windows finds the DLL on PATH.
pledge_link="$(winpath "$host_library")"
case "$(go env GOOS)" in darwin|linux) pledge_link="$pledge_link -Wl,-rpath,$(dirname "$host_library")" ;; esac
(cd pkg/ext-go/cgoengine
 PATH="$(dirname "$host_library"):$PATH" EXT_PLEDGE_LIBRARY= \
 CGO_LDFLAGS="$pledge_link" CGO_CFLAGS="-I$(winpath "$root/lib/pledge/include")" \
 EXT_CENGINE_GUEST="$(winpath "$guest")" \
   go test -tags ext_pledge_cgo "${race[@]}" -count=1 -timeout=10m ./pledge/linked)
echo "== the engine module, standard library only (pkg/ext-go/engine)"
(cd pkg/ext-go/engine && go test -count=1 -timeout=10m ./...)
echo "== the same API without cgo, served by the shared C engine through purego"
# cshared runs on purego here, against the same C ABI guest.
(cd pkg/ext-go/cgoengine && EXT_PLEDGE_LIBRARY="$(winpath "$host_library")" \
   EXT_CSHARED_GUEST="$(winpath "$build/go-shared.$shared_ext")" EXT_CSHARED_REQUIRED=1 \
   CGO_ENABLED=0 go test -count=1 -timeout=10m ./...)
echo "== the described library interface and the generated binding, from lib/pledge's interface.json (pkg/ext-go/cengine)"
(cd pkg/ext-go/cengine && EXT_PLEDGE_BUILD="$(winpath "$build/plugin")" go test -count=1 "${race[@]}" -timeout=10m ./library ./bind)
echo "== lib/pledge's generated binding through purego, held to the differential checks (tests/crosslang)"
(cd tests/crosslang && EXT_PLEDGE_LIBRARY="$(winpath "$host_library")" go test -count=1 -timeout=10m -run 'PureGo|PluginBind' .)
echo "plugin engine tests passed"
