#!/bin/sh
# End to end for the first-party products beside ext. ctx, ctn and cto are programs, not ext
# commands: ext lists none of them and dispatches to none of them. ctn and cto serve capability
# contracts, so each is also sealed by ext package seal from its src/<product>/package.json
# template and installed as an Ext package; ctx serves none and has no package.
#
#   tests/e2e_products.sh <ext-binary> <repository-root>
set -eu

EXT=$1
ROOT=$2
command -v go >/dev/null 2>&1 || { echo "e2e_products: go is required to build the products" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-products.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0
goos=$(go env GOOS)
goarch=$(go env GOARCH)
export EXT_HOME="$work/home"
export EXT_LEDGER_PATH="$work/ledger"

check() { # <label> <condition>
  if [ "$2" = ok ]; then echo "ok   $1"; else echo "FAIL $1" >&2; fails=$((fails + 1)); fi
}

mkdir -p "$work/bin"
for product in ctx ctn cto; do
  if ! (cd "$ROOT" && CGO_ENABLED=0 go build -o "$work/bin/$product" "./src/$product") 2>"$work/build.log"; then
    echo "e2e_products: cannot build $product here" >&2
    cat "$work/build.log" >&2
    exit 77
  fi
done

[ ! -e "$ROOT/src/ctx/package.json" ] && check "ctx has no package manifest" ok || check "ctx has no package manifest" no

for product in cto ctn; do  # cto first: ctn requires the admission it serves
  dir="$work/package-$product"
  mkdir -p "$dir"
  cp "$work/bin/$product" "$dir/$product"
  cp "$ROOT/src/$product/package.json" "$dir/ext.json"
  "$EXT" package seal "$dir" --os "$goos" --arch "$goarch" --version 0.0.0-test </dev/null >/dev/null
  if "$EXT" package install "$dir" </dev/null >/dev/null 2>&1 && "$EXT" package trust "ext/$product" </dev/null >/dev/null 2>&1; then
    check "ext/$product installs and is trusted as a package" ok
  else
    check "ext/$product installs and is trusted as a package" no
  fi
  manifest=$("$EXT" package inspect "ext/$product" </dev/null 2>&1) || manifest=""
  case $manifest in *ext.command*) check "ext/$product declares no ext.command" no ;; *) check "ext/$product declares no ext.command" ok ;; esac
done

commands=$("$EXT" commands </dev/null 2>&1) || true
for name in ctx ctn cto sandbox; do
  if printf '%s\n' "$commands" | awk '{print $1}' | grep -qx "$name"; then check "ext lists no $name command" no
  else check "ext lists no $name command" ok; fi
  if "$EXT" "$name" version </dev/null >/dev/null 2>&1; then check "ext $name is not a command" no
  else check "ext $name is not a command" ok; fi
done

for product in ctx ctn cto; do
  case $product in cto) args=help ;; *) args=version ;; esac
  if "$work/bin/$product" $args </dev/null >/dev/null 2>&1; then check "$product runs as its own program" ok
  else check "$product runs as its own program" no; fi
done

# A tampered executable is refused: the manifest pins its digest.
installed=$(find "$EXT_HOME" -type f -name ctn -perm -u+x 2>/dev/null | head -n 1)
if [ -n "$installed" ]; then
  printf 'x' >>"$installed"
  if "$EXT" package verify ext/ctn </dev/null >/dev/null 2>&1; then check "a changed executable is refused" no; else check "a changed executable is refused" ok; fi
else
  check "the installed ctn executable is found" no
fi

[ "$fails" -eq 0 ] || { echo "e2e_products: $fails check(s) failed" >&2; exit 1; }
echo "e2e_products: all checks passed"
