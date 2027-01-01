#!/usr/bin/env bash
# Runs the shared host cases (lib/pledge/testdata/v1/host-cases.json) on every host that has a
# runner: the pure-Go host, the oracle (tests/crosslang TestHostCases, with cgo and without it, where
# the C ABI library is loaded through purego), and the hosts that bind the
# C engine (pkg/ext-python and pkg/ext-lua ext_io.host, pkg/ext-ruby EXT::IO::Host, pkg/ext-php EXT\IO\Host,
# pkg/ext-dotnet EXT.IO.Host). It builds the engine's shared library and the reference
# guest twice: as a JSON-line child process and as a C ABI library.
#
# It runs on Linux, macOS and Windows. On Windows it needs a bash with cygpath (an MSYS2 shell, or
# Git Bash), CMake, and a C compiler that cgo can use for the Go-built C ABI guest (MinGW-w64 gcc).
# The engine itself is built with that compiler, or with another one named by EXT_ENGINE_CC (cl).
#
# Environment:
#   EXT_HOST_CASES_TARGETS    space-separated hosts to run (go python ruby lua php csharp).
#                             Empty runs every host.
#   EXT_HOST_CASES_BUILD_DIR  where to build (default: a new temporary directory)
#   EXT_HOST_CONFINE          require: fail where the machine has no sandbox driver, rather than skip
#   EXT_PLEDGE_BUILD_DIR      an existing Release build of lib/pledge with its shared library
#                             (EXT_BUILD_SHARED=ON) to use instead of building one in plugin/
#   PYTHON                    the Python to run the Python host with (default: python3)
#   EXT_RUBY                  the Ruby to run the Ruby host with (default: ruby)
#   EXT_PHP                   the PHP to run the PHP host with (default: php); it needs the FFI extension
#   EXT_DOTNET                the dotnet to run the .NET host with (default: dotnet)
#   EXT_LUA                   the Lua to run the Lua host with (default: lua); LUA_INCDIR, LUA_LIB
#                             as for scripts/ext-lua-host.sh, and EXT_LUA_CC its compiler (CC
#                             there: cl for a Lua built by MSVC)
#   EXT_ENGINE_CC             the C compiler CMake builds the engine with (default: CMake's own
#                             choice); Go's cgo does not read it, so cl can build the engine while
#                             gcc builds the Go-built C ABI guest
set -euo pipefail
cd "$(dirname "$0")/.."
targets=" ${EXT_HOST_CASES_TARGETS:-go python ruby lua php csharp} "
for target in $targets; do
  case "$target" in
    go|python|ruby|lua|php|csharp) ;;
    *) echo "unknown host cases target: $target" >&2; exit 2 ;;
  esac
done
wants_host() { [[ "$targets" == *" $1 "* ]]; }
winpath() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }
build_dir="${EXT_HOST_CASES_BUILD_DIR:-}"
if [[ -z "$build_dir" ]]; then build_dir="$(mktemp -d "${TMPDIR:-/tmp}/ext-host-cases.XXXXXX")"; fi
mkdir -p "$build_dir"
build_dir="$(cd "$build_dir" && pwd -P)"
python="${PYTHON:-python3}"

exe="" windows=""
generator=()
case "$(uname -s)" in
  Darwin) library=libext_pledge_host.dylib shared=dylib ;;
  MINGW*|MSYS*|CYGWIN*)
    # Go and Python are native programs: they get C:/ paths, which bash also accepts.
    build_dir="$(winpath "$build_dir")"
    library="" shared=dll exe=.exe windows=1
    if command -v ninja >/dev/null 2>&1; then generator=(-G Ninja); fi ;;
  *) library=libext_pledge_host.so shared=so ;;
esac
compiler=()
if [[ -n "${EXT_ENGINE_CC:-}" ]]; then compiler=("-DCMAKE_C_COMPILER=$EXT_ENGINE_CC"); fi

# quietly runs a build step without its output unless the step fails; Ninja prints compiler
# errors on stdout, so discarding stdout would hide them.
quietly() {
  local log="$build_dir/step.log"
  if ! "$@" >"$log" 2>&1; then cat "$log" >&2; return 1; fi
}

# stage_runtime copies the MinGW runtime DLLs a library imports next to it. Windows loads a
# library's dependencies from its own directory and the system directories, never from PATH, as
# the Go loader (LoadLibraryExW) and Python's ctypes both ask. Without ldd (Git Bash) there is
# nothing to copy: an MSVC build needs no runtime of its own.
stage_runtime() {
  command -v ldd >/dev/null 2>&1 || return 0
  local dir dependency
  dir="$(dirname "$1")"
  { ldd "$1" || true; } | awk '$3 ~ /^\/(mingw|ucrt|clang)[a-z0-9]*\/bin\// { print $3 }' |
    while read -r dependency; do
      # An ldd of another MSYS2 on the path (RubyInstaller's devkit) names files this shell cannot see.
      [[ -e "$dependency" && ! -e "$dir/${dependency##*/}" ]] || continue
      cp "$dependency" "$dir/"
    done
}

# ${array[@]+...} so an empty array is not an unbound variable in the bash 3.2 macOS ships.
if [[ -n "${EXT_PLEDGE_BUILD_DIR:-}" ]]; then
  plugin="$(winpath "$(cd "$EXT_PLEDGE_BUILD_DIR" && pwd -P)")"
else
  plugin="$build_dir/plugin"
  quietly cmake -S lib/pledge -B "$plugin" ${generator[@]+"${generator[@]}"} ${compiler[@]+"${compiler[@]}"} -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
  quietly cmake --build "$plugin" --target ext_pledge_host_shared ext_reverse_test ext_registry_test -j 4
fi
go build -o "$build_dir/go-guest$exe" ./tests/crosslang/testdata/go-guest
go build -buildmode=c-shared -o "$build_dir/go-shared.$shared" ./tests/crosslang/testdata/go-shared

if [[ -z "$library" ]]; then
  # CMake names the DLL libext_pledge_host.dll with MinGW and ext_pledge_host.dll with MSVC, and a multi-config
  # generator puts it under Release/.
  for candidate in libext_pledge_host.dll ext_pledge_host.dll Release/ext_pledge_host.dll; do
    if [[ -f "$plugin/$candidate" ]]; then library="$candidate"; break; fi
  done
  if [[ -z "$library" ]]; then
    echo "the engine's shared library was not built:" >&2
    find "$plugin" -name '*.dll' >&2
    exit 1
  fi
  stage_runtime "$plugin/$library"
  stage_runtime "$build_dir/go-shared.$shared"
fi

# The engine's scripted guests: reverse calls (lib/pledge/tests/reverse.c) and the relay guest of the
# guest registry cases (lib/pledge/tests/registry.c), for the hosts that offer reverse services.
for guest in ext_reverse_test ext_registry_test; do
  for candidate in "$guest$exe" "Release/$guest$exe"; do
    if [[ -f "$plugin/$candidate" ]]; then
      case "$guest" in
        ext_reverse_test) export EXT_REVERSE_TEST_GUEST="$plugin/$candidate" ;;
        ext_registry_test) export EXT_REGISTRY_TEST_GUEST="$plugin/$candidate" ;;
      esac
      break
    fi
  done
done
export EXT_GO_GUEST="$build_dir/go-guest$exe" EXT_GO_SHARED="$build_dir/go-shared.$shared"
export EXT_HOST_LIBRARY="$plugin/$library" EXT_HOST_REQUIRED=1 EXT_CROSSLANG_REQUIRED=1

if wants_host go; then
  echo "== the Go host (the oracle)"
  go test -count=1 -run 'TestHostCases$' ./tests/crosslang
  echo "== the Go host without cgo (the C ABI loader on purego)"
  CGO_ENABLED=0 go test -count=1 -run 'TestHostCases$' ./tests/crosslang
fi
if wants_host python; then
  echo "== the Python host ($("$python" --version 2>&1))"
  "$python" -I -m unittest discover -s pkg/ext-python/tests -p 'test_host.py' -v
  "$python" -I -m unittest discover -s pkg/ext-python/tests -p 'test_writer.py' -v
  # python-source guests: the same cases on a tree of Python source imported in this process.
  "$python" -I -m unittest discover -s pkg/ext-python/tests -p 'test_source.py' -v
  # Progress events and reverse calls, on the frames guest as a process and as a source tree.
  "$python" -I -m unittest discover -s pkg/ext-python/tests -p 'test_frames_host.py' -v
  # Event streams (ext.stream/v2), on a Python guest as a process and as a source tree.
  "$python" -I -m unittest discover -s pkg/ext-python/tests -p 'test_stream_host.py' -v
fi
if wants_host ruby; then
  echo "== the Ruby host ($("${EXT_RUBY:-ruby}" -v))"
  EXT_RUBY="${EXT_RUBY:-ruby}" scripts/ext-ruby-host.sh "$build_dir/ruby"
  (cd pkg/ext-ruby && RUBYLIB="$build_dir/ruby" "${EXT_RUBY:-ruby}" -w test/test_host.rb)
  # ruby-source guests: the same cases on a tree of Ruby source evaluated in this process.
  (cd pkg/ext-ruby && RUBYLIB="$build_dir/ruby" "${EXT_RUBY:-ruby}" -w test/test_source.rb)
  # Progress events and reverse calls, on the frames guest as a process and as a source tree.
  (cd pkg/ext-ruby && RUBYLIB="$build_dir/ruby" "${EXT_RUBY:-ruby}" -w test/test_frames_host.rb)
  # Event streams (ext.stream/v2), on a Ruby guest as a process and as a source tree.
  (cd pkg/ext-ruby && RUBYLIB="$build_dir/ruby" "${EXT_RUBY:-ruby}" -w test/test_stream_host.rb)
fi
if wants_host lua; then
  echo "== the Lua host ($("${EXT_LUA:-lua}" -v 2>&1 | head -1))"
  CC="${EXT_LUA_CC:-${CC:-}}" scripts/ext-lua-host.sh "$build_dir/lua"
  lua_cpath="$build_dir/lua/?.$([[ -n "$windows" ]] && echo dll || echo so)"
  LUA_CPATH="$lua_cpath" "${EXT_LUA:-lua}" pkg/ext-lua/tests/run.lua test_host
  # lua-source guests: the same cases on a tree of Lua source in a state of its own.
  LUA_CPATH="$lua_cpath" "${EXT_LUA:-lua}" pkg/ext-lua/tests/run.lua test_source
  # Progress events and reverse calls, on the frames guest as a process and as a source tree.
  LUA_CPATH="$lua_cpath" "${EXT_LUA:-lua}" pkg/ext-lua/tests/run.lua test_frames_host
  # Event streams (ext.stream/v2), on a Lua guest as a process and as a source tree.
  LUA_CPATH="$lua_cpath" "${EXT_LUA:-lua}" pkg/ext-lua/tests/run.lua test_stream_host
fi
if wants_host php; then
  echo "== the PHP host ($("${EXT_PHP:-php}" -r 'echo PHP_VERSION;'))"
  # PHP loads the library with a plain LoadLibrary, which finds its dependencies on PATH and not in
  # its own directory, so the directory goes on PATH (as the shell spells it).
  php_path="$PATH"
  if [[ -n "$windows" ]]; then php_path="$(cygpath -u "$(dirname "$EXT_HOST_LIBRARY")"):$PATH"; fi
  (cd pkg/ext-php && PATH="$php_path" "${EXT_PHP:-php}" tests/run.php HostTest)
  # php-source guests: the same cases on a tree of PHP source included in this process.
  (cd pkg/ext-php && PATH="$php_path" "${EXT_PHP:-php}" tests/run.php SourceTest)
  # Progress events and reverse calls, on the frames guest as a process and as a source tree.
  (cd pkg/ext-php && PATH="$php_path" "${EXT_PHP:-php}" tests/run.php FramesHostTest)
  # Event streams (ext.stream/v2), on a PHP guest as a process and as a source tree.
  (cd pkg/ext-php && PATH="$php_path" "${EXT_PHP:-php}" tests/run.php StreamHostTest)
fi
if wants_host csharp; then
  echo "== the .NET host ($("${EXT_DOTNET:-dotnet}" --version))"
  "${EXT_DOTNET:-dotnet}" run --project pkg/ext-dotnet/EXT.IO.Host.Tests -c Release -- "$(winpath "$PWD/lib/pledge/testdata/v1")"
fi
