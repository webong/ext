# Sourced by every scripts/ci/jobs/<area>/<job>.sh. Each of those scripts is the body of one CI job:
# The workflow checks out the repository, runs .github/actions/setup for the job's toolchains, exports the
# job's matrix cell as MATRIX_<KEY> variables, and runs the script with bash. A script is a list of
# steps, each in a subshell, in the order the job used to run them.
#
# A step may write to $GITHUB_ENV or $GITHUB_PATH, as a workflow step does; ci_import_env, run
# after each step, applies what it wrote to the steps after it, as the runner would.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../../.."

# The CI workflow passes the cell's values as one line of export statements from scripts/ci/plan.py.
eval "${CI_CELL_EXPORTS:-}"

: "${RUNNER_TEMP:=$(mktemp -d "${TMPDIR:-/tmp}/ext-ci.XXXXXX")}"
if [ -z "${RUNNER_OS:-}" ]; then
  case "$(uname -s)" in
    Linux) RUNNER_OS=Linux ;;
    Darwin) RUNNER_OS=macOS ;;
    *) RUNNER_OS=Windows ;;
  esac
fi
: "${GITHUB_ENV:=$RUNNER_TEMP/github-env}"
: "${GITHUB_PATH:=$RUNNER_TEMP/github-path}"
: "${GITHUB_WORKSPACE:=$PWD}"
# On Windows the runner gives these as D:\a\... paths. The mixed form (D:/a/...) works both in Git
# Bash or MSYS2 and for the Windows programs the steps start.
if command -v cygpath >/dev/null 2>&1; then
  RUNNER_TEMP="$(cygpath -m "$RUNNER_TEMP")"
  GITHUB_ENV="$(cygpath -m "$GITHUB_ENV")"
  GITHUB_PATH="$(cygpath -m "$GITHUB_PATH")"
  GITHUB_WORKSPACE="$(cygpath -m "$GITHUB_WORKSPACE")"
fi
export RUNNER_TEMP RUNNER_OS GITHUB_ENV GITHUB_PATH GITHUB_WORKSPACE

# A cell whose job takes the shared lib build (MATRIX_LIB, set by the planner) finds lib/pledge and
# lib/ledger where the workflow unpacked the build stage's archive (scripts/ci/build-lib.sh). The scripts
# that build them use these instead, and build their own when they are unset.
if [ -n "${MATRIX_LIB:-}" ]; then
  export EXT_PLEDGE_BUILD_DIR="$RUNNER_TEMP/ext-lib/pledge" EXT_LEDGER_BUILD_DIR="$RUNNER_TEMP/ext-lib/ledger"
  if [ ! -d "$EXT_PLEDGE_BUILD_DIR" ] || [ ! -d "$EXT_LEDGER_BUILD_DIR" ]; then
    echo "this cell takes the shared lib build ($MATRIX_LIB), but $RUNNER_TEMP/ext-lib has none" >&2
    exit 1
  fi
fi
touch "$GITHUB_ENV" "$GITHUB_PATH"
_ci_env_seen=$(wc -l <"$GITHUB_ENV")
_ci_path_seen=$(wc -l <"$GITHUB_PATH")

# Applies the lines a step appended to $GITHUB_ENV (NAME=value, or NAME<<DELIMITER ... DELIMITER)
# and $GITHUB_PATH (one directory per line, prepended).
ci_import_env() {
  local total line name delimiter value
  total=$(wc -l <"$GITHUB_ENV")
  if [ "$total" -gt "$_ci_env_seen" ]; then
    name=""
    while IFS= read -r line || [ -n "$line" ]; do
      if [ -n "$name" ]; then
        if [ "$line" = "$delimiter" ]; then
          export "$name=$value"
          name=""
        else
          value="${value:+$value$'\n'}$line"
        fi
      elif [[ "$line" == *"<<"* && "$line" != *=* ]]; then
        name="${line%%<<*}"; delimiter="${line#*<<}"; value=""
      elif [[ "$line" == *=* ]]; then
        export "${line%%=*}=${line#*=}"
      fi
    done < <(tail -n "+$((_ci_env_seen + 1))" "$GITHUB_ENV")
    _ci_env_seen=$total
  fi
  total=$(wc -l <"$GITHUB_PATH")
  if [ "$total" -gt "$_ci_path_seen" ]; then
    while IFS= read -r line || [ -n "$line" ]; do
      if [ -n "$line" ]; then
        command -v cygpath >/dev/null 2>&1 && line="$(cygpath -u "$line")"
        PATH="$line:$PATH"
      fi
    done < <(tail -n "+$((_ci_path_seen + 1))" "$GITHUB_PATH")
    export PATH
    _ci_path_seen=$total
  fi
}

# Runs the script on stdin in the MSYS2 shell that .github/actions/setup installed (msys2.cmd),
# in the current directory, with bash's -e and pipefail, as a step with "shell: msys2 {0}" does.
ci_msys2() {
  # Already in the MSYS2 shell: the workflow runs a whole MSYS2 cell's script there.
  if [ "${CI_IN_MSYS2:-}" = 1 ]; then
    bash -eo pipefail
    return
  fi
  local script
  script="$(mktemp "$RUNNER_TEMP/msys2-step.XXXXXX.sh")"
  { echo 'set -eo pipefail'; cat; } >"$script"
  CHERE_INVOKING=1 msys2.cmd "$(cygpath -w "$script")"
}

# Runs the script on stdin with PowerShell 7 (pwsh) or Windows PowerShell 5.1 (powershell), as a
# step with "shell: pwsh" or "shell: powershell" does: stop on the first error, and fail with the
# last native command's exit code.
_ci_powershell() {
  local exe="$1" script
  script="$(mktemp "$RUNNER_TEMP/ps-step.XXXXXX").ps1"
  {
    echo '$ErrorActionPreference = "Stop"'
    cat
    echo 'if ((Test-Path -LiteralPath variable:\LASTEXITCODE)) { exit $LASTEXITCODE }'
  } >"$script"
  "$exe" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$(cygpath -w "$script" 2>/dev/null || echo "$script")"
}
ci_pwsh() { _ci_powershell pwsh; }
ci_powershell() { _ci_powershell powershell; }

# ext's CI never fetches the adapter repositories (xallet/tab, zip, vat and tip): each owns its tests.
# Steps that exercise ext against real adapters run only when the caller exports EXT_ADAPTERS, a
# directory laid out by scripts/adapters.sh, as an adapter repository's workflow does.

# Installs Zig 0.17.0, checked against its pinned digest, and exports ZIG_BIN.
ci_install_zig() {
  (
  format=tar.xz
  if [[ "$RUNNER_OS" == Windows ]]; then
    archive=zig-x86_64-windows-0.17.0
    digest=b5663f69581dcf391293fbf16c06cb80d81d806545ce618b4d0bab7f0eb8c428
    format=zip
  elif [[ "$(uname -s)-$(uname -m)" == Darwin-arm64 ]]; then
    archive=zig-aarch64-macos-0.17.0
    digest=b607e9b9234790a008116ae5bdb71c6243b84b9fb42a53a9e70fde41c06c536a
  elif [[ "$(uname -s)" == Darwin ]]; then
    archive=zig-x86_64-macos-0.17.0
    digest=4f9a1c5269aa17ebda5e6d3c2b89d6cbf36f7d2b22a0306e9ab98f25f95529c6
  else
    archive=zig-x86_64-linux-0.17.0
    digest=1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026
  fi
  curl -fsSL "https://ziglang.org/download/0.17.0/$archive.$format" -o "$RUNNER_TEMP/zig.$format"
  # Git Bash on Windows has sha256sum but no shasum; macOS has shasum only.
  if command -v sha256sum >/dev/null 2>&1; then
    actual=$(sha256sum "$RUNNER_TEMP/zig.$format" | cut -d ' ' -f 1)
  else
    actual=$(shasum -a 256 "$RUNNER_TEMP/zig.$format" | cut -d ' ' -f 1)
  fi
  test "$actual" = "$digest"
  if [[ "$format" == zip ]] && command -v unzip >/dev/null 2>&1; then
    unzip -q "$RUNNER_TEMP/zig.zip" -d "$RUNNER_TEMP"
  elif [[ "$format" == zip ]]; then
    # The Windows runners' Git Bash has no unzip; PowerShell expands the archive.
    powershell -NoProfile -NonInteractive -Command \
      "Expand-Archive -LiteralPath '$RUNNER_TEMP/zig.zip' -DestinationPath '$RUNNER_TEMP' -Force"
  else
    tar -xf "$RUNNER_TEMP/zig.tar.xz" -C "$RUNNER_TEMP"
  fi
  echo "ZIG_BIN=$RUNNER_TEMP/$archive/zig" >> "$GITHUB_ENV"
  )
  ci_import_env
}

# Runs the shared host cases (scripts/host-cases.sh) for one host language: go, python, ruby, lua,
# php or csharp. On Windows the cell's MATRIX_TOOLCHAIN (mingw or msvc) picks the compiler.
ci_host_cases() {
  local language="$1"
  (
  export EXT_HOST_CASES_TARGETS="$language"
  export PYTHON="python"
  if [ "$RUNNER_OS" != Windows ]; then
    if [[ "${MATRIX_LUA:-}" == luajit* ]]; then export EXT_LUA=luajit; else export EXT_LUA=lua; fi
    scripts/host-cases.sh
  elif [ "${MATRIX_TOOLCHAIN:-}" = mingw ]; then
    ci_msys2 <<'MSYS2'
scripts/host-cases.sh
MSYS2
  else
    export EXT_ENGINE_CC="cl"
    export EXT_LUA_CC="cl"
    scripts/host-cases.sh
  fi
  )
  ci_import_env
}

# Builds lib/surface as a shared library and exports EXT_SURFACE_LIBRARY.
ci_surface_library() {
  local build="$RUNNER_TEMP/ext-libraries/surface" candidate
  cmake -S lib/surface -B "$build" -DCMAKE_BUILD_TYPE=Release -DEXT_SURFACE_SHARED=ON -DEXT_SURFACE_TESTS=OFF
  cmake --build "$build" --config Release -j 4
  EXT_SURFACE_LIBRARY=""
  for candidate in libext_surface.dylib libext_surface.so libext_surface.dll ext_surface.dll Release/ext_surface.dll; do
    if [ -f "$build/$candidate" ]; then EXT_SURFACE_LIBRARY="$build/$candidate"; break; fi
  done
  [ -n "$EXT_SURFACE_LIBRARY" ] || { echo "no shared lib/surface library in $build" >&2; return 1; }
  export EXT_SURFACE_LIBRARY
}

# Exports EXT_PLEDGE_LIBRARY and EXT_LEDGER_LIBRARY, the shared libraries of lib/pledge and lib/ledger
# that the Go hosts, stores and the ledger binding load: from the shared lib build when the cell has
# one (EXT_PLEDGE_BUILD_DIR, EXT_LEDGER_BUILD_DIR), else built here with the flags
# scripts/package-acceptance.sh uses.
ci_ext_libraries() {
  local plugin="${EXT_PLEDGE_BUILD_DIR:-}" ledger="${EXT_LEDGER_BUILD_DIR:-}" candidate
  if [ -z "$plugin" ]; then
    plugin="$RUNNER_TEMP/ext-libraries/pledge"
    cmake -S lib/pledge -B "$plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
    cmake --build "$plugin" --target ext_pledge_host_shared --config Release -j 4
  fi
  if [ -z "$ledger" ]; then
    ledger="$RUNNER_TEMP/ext-libraries/ledger"
    cmake -S lib/ledger -B "$ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON
    cmake --build "$ledger" --config Release -j 4
  fi
  EXT_PLEDGE_LIBRARY="" EXT_LEDGER_LIBRARY=""
  for candidate in libext_pledge_host.dylib libext_pledge_host.so libext_pledge_host.dll ext_pledge_host.dll Release/ext_pledge_host.dll; do
    if [ -f "$plugin/$candidate" ]; then EXT_PLEDGE_LIBRARY="$plugin/$candidate"; break; fi
  done
  for candidate in libext_ledger.dylib libext_ledger.so libext_ledger.dll ext_ledger.dll Release/ext_ledger.dll; do
    if [ -f "$ledger/$candidate" ]; then EXT_LEDGER_LIBRARY="$ledger/$candidate"; break; fi
  done
  [ -n "$EXT_PLEDGE_LIBRARY" ] || { echo "no shared lib/pledge library in $plugin" >&2; return 1; }
  [ -n "$EXT_LEDGER_LIBRARY" ] || { echo "no shared lib/ledger library in $ledger" >&2; return 1; }
  export EXT_PLEDGE_LIBRARY EXT_LEDGER_LIBRARY
}
