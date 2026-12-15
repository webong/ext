#!/bin/sh
# End to end for the first-party products as Ext packages: ctx, ctn and cto are built as
# standalone programs, sealed with scripts/package-product.py from their src/<product>/package.json,
# and laid out beside ext the way a release bundle does. ext discovers them as bundled packages,
# dispatches to them over the plugin system, and each runs on its own as well.
#
#   tests/e2e_products.sh <ext-binary> <repository-root>
set -eu

EXT=$1
ROOT=$2
command -v go >/dev/null 2>&1 || { echo "e2e_products: go is required to build the products" >&2; exit 77; }
PY=$(command -v python3) || { echo "e2e_products: python3 is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-products.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0
bundle="$work/bundle"
mkdir -p "$bundle/ext-packages"
cp "$EXT" "$bundle/ext"
goos=$(go env GOOS)
goarch=$(go env GOARCH)

for product in ctx ctn cto; do
  dir="$bundle/ext-packages/ext%2f$product"
  mkdir -p "$dir"
  if ! (cd "$ROOT" && CGO_ENABLED=0 go build -o "$dir/$product" "./src/$product") 2>"$work/build.log"; then
    echo "e2e_products: cannot build $product here" >&2
    cat "$work/build.log" >&2
    exit 77
  fi
  "$PY" "$ROOT/scripts/package-product.py" "$product" 0.0.0-test "$goos" "$goarch" "$dir/$product"
done

export EXT_HOME="$work/home"
export EXT_LEDGER_PATH="$work/ledger"

check() { # <label> <condition>
  if [ "$2" = ok ]; then echo "ok   $1"; else echo "FAIL $1" >&2; fails=$((fails + 1)); fi
}

commands=$("$bundle/ext" commands </dev/null 2>&1) || true
for name in ctx ctn cto sandbox; do
  case $commands in *"$name"*package*) check "ext lists $name as a package command" ok ;; *) check "ext lists $name as a package command" no ;; esac
done

for product in ctx ctn cto; do
  routed=$("$bundle/ext" "$product" version </dev/null 2>&1) || routed="failed: $routed"
  alone=$("$bundle/ext-packages/ext%2f$product/$product" version </dev/null 2>&1) || alone="failed: $alone"
  if [ "$routed" = "$alone" ] && [ -n "$routed" ]; then check "ext $product version matches the program" ok
  else echo "  routed: $routed / alone: $alone" >&2; check "ext $product version matches the program" no; fi
done

# A tampered executable is refused: the manifest pins its digest.
printf 'x' >>"$bundle/ext-packages/ext%2fctn/ctn"
if "$bundle/ext" ctn version </dev/null >/dev/null 2>&1; then check "a changed executable is refused" no; else check "a changed executable is refused" ok; fi

[ "$fails" -eq 0 ] || { echo "e2e_products: $fails check(s) failed" >&2; exit 1; }
echo "e2e_products: all checks passed"
