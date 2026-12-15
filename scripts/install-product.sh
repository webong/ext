#!/usr/bin/env sh
# Install ctx, ctn and cto, or the ones named, from this source checkout as Ext packages under
# EXT_BIN_DIR/ext-packages, so `ext ctx` and the like dispatch to them. install.sh installs ext alone.
# Each product is also its own program: `go build ./src/<product>` gives a binary that runs without ext.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN_DIR=${EXT_BIN_DIR:-"$HOME/.local/bin"}
[ "$#" -gt 0 ] || set -- ctx ctn cto
command -v go >/dev/null 2>&1 || { printf 'ext: Go is required to build a product\n' >&2; exit 1; }
OS=$(go env GOOS)
ARCH=$(go env GOARCH)
for product in "$@"; do
  case "$product" in ctx|ctn|cto) ;; *) printf 'ext: unknown product %s\n' "$product" >&2; exit 2 ;; esac
  package_dir="$BIN_DIR/ext-packages/ext%2f$product"
  rm -rf "$package_dir"
  mkdir -p "$package_dir"
  (cd "$ROOT" && CGO_ENABLED=0 go build -trimpath -ldflags '-s -w' -o "$package_dir/$product" "./src/$product")
  (cd "$ROOT" && go run ./cmd/ext/tools/package-product "$product" dev "$OS" "$ARCH" "$package_dir/$product")
  printf 'Installed %s as an Ext package in %s\n' "$product" "$BIN_DIR/ext-packages"
done
