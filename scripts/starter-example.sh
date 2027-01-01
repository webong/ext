#!/usr/bin/env bash
# examples/starter as a newcomer runs it: a copy outside this checkout, its own setup.sh, then its
# check.py. The packages setup.sh installs are built from this checkout, so that a change is checked
# before it is released; --released takes them from the releases setup.sh names, as a newcomer does.
# Needs Python 3 with venv and pip, Node.js 22, and CMake with a C compiler unless EXT_PLEDGE_BUILD_DIR
# names a build of lib/pledge with its shared library.
# Usage: scripts/starter-example.sh [--released]
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $# -eq 0 || ( $# -eq 1 && "$1" == --released ) ]] || { echo 'usage: scripts/starter-example.sh [--released]' >&2; exit 2; }
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-starter.XXXXXX")"
trap 'rm -rf "$work"' EXIT

mkdir "$work/starter"
git ls-files -z --cached --others --exclude-standard examples/starter | while IFS= read -r -d '' file; do
  mkdir -p "$work/$(dirname "${file#examples/}")"
  cp -p "$file" "$work/${file#examples/}"
done

if [[ "${1:-}" != --released ]]; then
  packages="$work/packages"
  mkdir "$packages"
  version() { sed -n "s/^$1=//p" examples/starter/setup.sh; }
  case "$(uname -s)-$(uname -m)" in
    Darwin-*) target=macos-universal suffix=dylib ;;
    Linux-x86_64) target=linux-x86_64 suffix=so ;;
    *) target=linux-aarch64 suffix=so ;;
  esac
  build="${EXT_PLEDGE_BUILD_DIR:-}"
  if [[ -z "$build" ]]; then
    build="$work/pledge"
    cmake -S lib/pledge -B "$build" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
    cmake --build "$build" --target ext_pledge_host_shared -j 4 >/dev/null
  fi
  engine="ext-pledge-$(version ENGINE)-$target"
  mkdir -p "$work/stage/$engine/lib"
  cp -L "$build/libext_pledge_host.$suffix" "$work/stage/$engine/lib/"
  tar -czf "$packages/$engine.tar.gz" -C "$work/stage" "$engine"
  cp -R pkg/ext-python "$work/ext-python" # pip builds in the source directory
  python3 -m venv "$work/build-venv"
  "$work/build-venv/bin/python" -m pip wheel --quiet --disable-pip-version-check --no-deps --wheel-dir "$packages" "$work/ext-python"
  (cd pkg/ext-ts && npm pack --silent --pack-destination "$packages" >/dev/null)
  for file in "ext_io-$(version PYTHON)-py3-none-any.whl" "ext-io-$(version TS).tgz"; do
    [[ -f "$packages/$file" ]] || { echo "examples/starter/setup.sh wants $file, but the checkout builds: $(cd "$packages" && echo *)" >&2; exit 1; }
  done
  export EXT_STARTER_PACKAGES="$packages"
fi

cd "$work/starter"
env -u EXT_HOST_LIBRARY ./setup.sh
env -u EXT_HOST_LIBRARY .ext/venv/bin/python check.py
