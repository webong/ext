#!/usr/bin/env sh
# Install ctx, ctn and cto, or the ones named, from this source checkout. Each is a program and goes
# beside ext in EXT_BIN_DIR; it is not an ext command. ctn and cto also serve capability contracts
# (ext.content.verify/v1, ext.sandbox.admission/v1), so each is sealed and installed into the Ext
# package store as well; trusting it is left to you (ext package trust). install.sh installs ext alone.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN_DIR=${EXT_BIN_DIR:-"$HOME/.local/bin"}
[ "$#" -gt 0 ] || set -- ctx ctn cto
command -v go >/dev/null 2>&1 || { printf 'ext: Go is required to build a product\n' >&2; exit 1; }
# ext seals and installs each package (ext package seal, ext package install); EXT_CLI names one,
# else the installed one is used.
EXT_CLI=${EXT_CLI:-}
if [ -z "$EXT_CLI" ]; then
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
for product in "$@"; do
  case "$product" in ctx|ctn|cto) ;; *) printf 'ext: unknown product %s\n' "$product" >&2; exit 2 ;; esac
done
mkdir -p "$BIN_DIR"
for product in $ordered; do
  (cd "$ROOT" && CGO_ENABLED=0 go build -trimpath -ldflags '-s -w' -o "$TMP/$product" "./src/$product")
  cp "$TMP/$product" "$BIN_DIR/$product"
  chmod 0755 "$BIN_DIR/$product"
  printf 'Installed %s in %s\n' "$product" "$BIN_DIR"
  [ -f "$ROOT/src/$product/package.json" ] || continue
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
