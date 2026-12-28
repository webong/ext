#!/usr/bin/env sh
# Install ctx, ctn and cto, or the ones named, from this source checkout. Each is a program, never an
# ext command, and each is sealed from its src/<product>/package.json and installed as an Ext package.
# Trusting the package is left to you: `ext package trust ext/<product>` places the program beside ext
# (or in EXT_BIN_DIR) through its ext.launcher/v1 launcher, and untrust or remove takes it away. ctn and
# cto also serve capability contracts (ext.content.verify/v1, ext.sandbox.admission/v1) once trusted.
#
#   scripts/install-product.sh [--program] [ctx|ctn|cto ...]
#
# --program copies each program alone into EXT_BIN_DIR (default ~/.local/bin), with no package: it
# runs, but serves no contract and ext does not manage it. install.sh installs ext alone.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN_DIR=${EXT_BIN_DIR:-"$HOME/.local/bin"}
program=0
if [ "${1:-}" = --program ]; then program=1; shift; fi
[ "$#" -gt 0 ] || set -- ctx ctn cto
for product in "$@"; do
  case "$product" in ctx|ctn|cto) ;; *) printf 'ext: unknown product %s\n' "$product" >&2; exit 2 ;; esac
done
command -v go >/dev/null 2>&1 || { printf 'ext: Go is required to build a product\n' >&2; exit 1; }
# ext seals and installs each package (ext package seal, ext package install); EXT_CLI names one,
# else the installed one is used.
EXT_CLI=${EXT_CLI:-}
if [ "$program" = 0 ] && [ -z "$EXT_CLI" ]; then
  if [ -x "$BIN_DIR/ext" ]; then EXT_CLI=$BIN_DIR/ext
  else EXT_CLI=$(command -v ext) || { printf 'ext: install ext first (install.sh); it installs each package\n' >&2; exit 1; }
  fi
fi
OS=$(go env GOOS)
ARCH=$(go env GOARCH)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/ext-product.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
# cto before ctn: ctn requires the admission cto serves.
ordered=
for want in ctx cto ctn; do
  for product in "$@"; do [ "$product" != "$want" ] || ordered="$ordered $want"; done
done
for product in $ordered; do
  (cd "$ROOT" && CGO_ENABLED=0 go build -trimpath -ldflags '-s -w' -o "$TMP/$product" "./src/$product")
  if [ "$program" = 1 ]; then
    mkdir -p "$BIN_DIR"
    cp "$TMP/$product" "$BIN_DIR/$product"
    chmod 0755 "$BIN_DIR/$product"
    printf 'Installed %s in %s (the program alone, no package)\n' "$product" "$BIN_DIR"
    continue
  fi
  package_dir="$TMP/package-$product"
  mkdir -p "$package_dir"
  cp "$TMP/$product" "$package_dir/$product"
  cp "$ROOT/src/$product/package.json" "$package_dir/ext.json"
  "$EXT_CLI" package seal "$package_dir" --os "$OS" --arch "$ARCH" --version dev >/dev/null
  # A source build is always version dev, so a reinstall replaces the package (and its trust).
  if "$EXT_CLI" package list 2>/dev/null | awk '{print $1}' | grep -qx "ext/$product"; then
    "$EXT_CLI" package remove "ext/$product" --force >/dev/null
  fi
  "$EXT_CLI" package install "$package_dir"
done
