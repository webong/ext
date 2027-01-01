#!/usr/bin/env bash
# Runs the shared cases of lib/ledger and lib/agenda (lib/<library>/testdata/binding/v1/cases.json) on
# every language's binding of them, each loading the two shared libraries this builds. It runs on
# Linux, macOS and Windows (an MSYS2 shell, or Git Bash with CMake and a C compiler).
#
# Usage: scripts/library-cases.sh [language ...]   (default: every language below)
# Environment:
#   EXT_LIBRARY_CASES_BUILD_DIR  where to build (default: a new temporary directory)
#   EXT_LEDGER_BUILD_DIR         an existing Release build of lib/ledger with its shared library
#                                (EXT_LEDGER_SHARED=ON) to use instead of building one
#   EXT_AGENDA_BUILD_DIR         the same for lib/agenda (EXT_AGENDA_SHARED=ON)
#   EXT_ENGINE_CC                the C compiler CMake builds the libraries with (default: its choice)
#   PYTHON, EXT_RUBY, EXT_LUA, EXT_PHP, EXT_DOTNET, ZIG_BIN
#                                what to run a language with (default: its usual name on PATH);
#                                EXT_LUA_CC, LUA_INCDIR and LUA_LIB are as for scripts/host-cases.sh
#   EXT_NODE, EXT_NODE_FFI, EXT_BUN, EXT_DENO
#                                the JavaScript runtimes: a Node.js for the addon (default: node), one
#                                that has node:ffi, Bun and Deno; each of the last three runs only when
#                                it is named
set -euo pipefail
cd "$(dirname "$0")/.."
all=(python ruby lua php csharp rust zig node)
if [[ $# == 0 ]]; then set -- "${all[@]}"; fi
for language in "$@"; do
  [[ " ${all[*]} " == *" $language "* ]] || { echo "unknown language: $language (${all[*]})" >&2; exit 2; }
done
winpath() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }
build="${EXT_LIBRARY_CASES_BUILD_DIR:-$(mktemp -d "${TMPDIR:-/tmp}/ext-library-cases.XXXXXX")}"
mkdir -p "$build"
build="$(winpath "$(cd "$build" && pwd -P)")"
options=(-DCMAKE_BUILD_TYPE=Release)
if command -v ninja >/dev/null 2>&1; then options+=(-G Ninja); fi
if [[ -n "${EXT_ENGINE_CC:-}" ]]; then options+=("-DCMAKE_C_COMPILER=$EXT_ENGINE_CC"); fi

# library NAME [BUILD] sets found to lib/NAME's shared library, built here unless BUILD holds one.
library() {
  local name="$1" out="${2:-}" candidate
  if [[ -z "$out" ]]; then
    out="$build/$name"
    if ! { cmake -S "lib/$name" -B "$out" "${options[@]}" "-DEXT_$(tr '[:lower:]' '[:upper:]' <<<"$name")_SHARED=ON" &&
      cmake --build "$out" --target "ext_${name}_shared" --config Release -j 4; } >"$build/$name.log" 2>&1; then
      cat "$build/$name.log" >&2
      exit 1
    fi
  fi
  for candidate in "libext_$name.dylib" "libext_$name.so" "libext_$name.dll" "ext_$name.dll" "Release/ext_$name.dll"; do
    if [[ -f "$out/$candidate" ]]; then found="$(winpath "$(cd "$out" && pwd -P)")/$candidate"; break; fi
  done
  [[ -n "$found" ]] || { echo "no shared lib/$name library in $out" >&2; exit 1; }
  # A MinGW build needs its runtime beside it: Windows does not look on PATH for it.
  if [[ "$found" == *.dll ]] && command -v ldd >/dev/null 2>&1; then
    { ldd "$found" || true; } | awk '$3 ~ /^\/(mingw|ucrt|clang)[a-z0-9]*\/bin\// { print $3 }' |
      while read -r dependency; do
        if [[ -e "$dependency" ]]; then cp -n "$dependency" "$(dirname "$found")/" || true; fi
      done
  fi
}
found="" && library ledger "${EXT_LEDGER_BUILD_DIR:-}" && export EXT_LEDGER_LIBRARY="$found"
found="" && library agenda "${EXT_AGENDA_BUILD_DIR:-}" && export EXT_AGENDA_LIBRARY="$found"
export EXT_LIBRARY_REQUIRED=1 # a test that would skip without a library fails instead

run_python() { "${PYTHON:-python3}" -I -m unittest discover -s pkg/ext-python/tests -p test_engine.py -v; }
run_ruby() { (cd pkg/ext-ruby && "${EXT_RUBY:-ruby}" -w -Ilib test/test_engine.rb); }
run_lua() {
  CC="${EXT_LUA_CC:-${CC:-}}" scripts/ext-lua-host.sh "$build/lua"
  LUA_CPATH="$build/lua/?.so;$build/lua/?.dll" "${EXT_LUA:-lua}" pkg/ext-lua/tests/run.lua test_engine
}
run_php() {
  # On Windows PHP looks for what a library needs on PATH, not beside it.
  local path="$PATH"
  if command -v cygpath >/dev/null 2>&1; then
    path="$(cygpath -u "$(dirname "$EXT_LEDGER_LIBRARY")"):$(cygpath -u "$(dirname "$EXT_AGENDA_LIBRARY")"):$PATH"
  fi
  (cd pkg/ext-php && PATH="$path" "${EXT_PHP:-php}" tests/run.php EngineTest)
}
run_csharp() {
  "${EXT_DOTNET:-dotnet}" run --project pkg/ext-dotnet/EXT.IO.Host.Tests -c Release -- --library-cases "$(winpath "$PWD/lib")"
}
run_zig() {
  (cd pkg/ext-zig/engine && "${ZIG_BIN:-zig}" build test-library --cache-dir "$build/zig" \
    -Dledger-library="$EXT_LEDGER_LIBRARY" -Dagenda-library="$EXT_AGENDA_LIBRARY" --summary all)
}
run_node() {
  local node="${EXT_NODE:-node}" cases=pkg/ext-ts/engine/library.test.mjs include flags=()
  include="$("$node" -p 'require("path").resolve(process.execPath,"../../include/node")')"
  if [[ "$(uname -s)" == Darwin ]]; then flags=(-undefined dynamic_lookup); fi
  "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -O2 -shared -fPIC ${flags[@]+"${flags[@]}"} -I "$include" \
    pkg/ext-ts/engine/library.c -o "$build/ext_library.node"
  echo "== Node.js $("$node" --version), with the addon"
  EXT_LIBRARY_ADDON="$build/ext_library.node" "$node" --expose-gc "$cases"
  if [[ -n "${EXT_NODE_FFI:-}" ]]; then
    echo "== Node.js $("$EXT_NODE_FFI" --version), with node:ffi"
    "$EXT_NODE_FFI" --expose-gc --experimental-ffi "$cases"
  fi
  if [[ -n "${EXT_BUN:-}" ]]; then echo "== Bun $("$EXT_BUN" --version)" && "$EXT_BUN" "$cases"; fi
  if [[ -n "${EXT_DENO:-}" ]]; then
    "$EXT_DENO" --version
    "$EXT_DENO" run --allow-all --no-lock --v8-flags=--expose-gc "$cases"
  fi
}
run_rust() {
  EXT_ENGINE_LOAD="ext_ledger=$EXT_LEDGER_LIBRARY;ext_agenda=$EXT_AGENDA_LIBRARY" \
    cargo test --locked --features engine --manifest-path pkg/ext-rust/Cargo.toml --test engine_ledger --test engine_agenda --test engine_cases
}

for language in "$@"; do
  echo "== the ledger and the agenda from $language"
  "run_$language"
done
