#!/usr/bin/env sh
# Builds the ext release archives: ext is the only public executable. CTX, CTN
# and CTO are verified first-party command packages in the archive.
set -eu

VERSION=${1:-0.1.0-dev}
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUTPUT=${2:-$ROOT/dist/release/ext-$VERSION}

case "$OUTPUT" in ''|/|.) printf 'ext: unsafe release output directory: %s\n' "$OUTPUT" >&2; exit 2;; esac
if [ -e "$OUTPUT" ]; then
  printf 'ext: release output already exists: %s\n' "$OUTPUT" >&2
  exit 1
fi
mkdir -p "$OUTPUT"
OUTPUT=$(CDPATH= cd -- "$OUTPUT" && pwd)

embedded_version() { # <product>: the version label of that product's Go module
  product=$1
  prefix="src/$product/v"
  tag=$(git -C "$ROOT" describe --tags --match "$prefix*" --exact-match 2>/dev/null || true)
  if [ -n "$tag" ]; then printf '%s\n' "${tag#"$prefix"}"; return; fi
  last=$(git -C "$ROOT" tag -l "$prefix*" 2>/dev/null | sort -V | tail -n 1)
  revision=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || printf 'unknown')
  if [ -n "$last" ]; then printf '%s+%s\n' "${last#"$prefix"}" "$revision"; else printf 'dev+%s\n' "$revision"; fi
}
CTX_VERSION=${CTX_VERSION:-$(embedded_version ctx)}
CTN_VERSION=${CTN_VERSION:-$(embedded_version ctn)}
CTO_VERSION=${CTO_VERSION:-$(embedded_version cto)}

NATIVE=${EXT_RELEASE_NATIVE_DIR:-$ROOT/dist/native}
TARGETS=${EXT_RELEASE_TARGETS:-"darwin/amd64 darwin/arm64 linux/amd64 linux/arm64 windows/amd64 windows/arm64"}
# Validate all requested engines before compiling or emitting any archive.
verify=$(mktemp -d "$OUTPUT/.engine-check.XXXXXX")
for target in $TARGETS; do
  python3 "$ROOT/scripts/stage-cli-engine.py" verify "$NATIVE/$target" "$target" "$verify/$target"
  case "$target" in windows/*) built=ext.exe ;; *) built=ext ;; esac
  [ -f "$NATIVE/$target/$built" ] || { printf 'ext: no native ext was built for %s\n' "$target" >&2; exit 1; }
done
rm -rf "$verify"

# Each product is sealed for its target by this runner's own ext (ext package seal, lib/pledge's
# package_seal), laid out as a bundle is so it finds its engine beside it.
host=$(go env GOHOSTOS)/$(go env GOHOSTARCH)
case "$host" in windows/*) host_ext=ext.exe ;; *) host_ext=ext ;; esac
[ -f "$NATIVE/$host/$host_ext" ] || { printf 'ext: no native ext for this runner (%s) to seal the products with\n' "$host" >&2; exit 1; }
sealer=$(mktemp -d "$OUTPUT/.ext-sealer.XXXXXX")
trap 'rm -rf "$sealer"' EXIT INT TERM
cp "$NATIVE/$host/$host_ext" "$sealer/$host_ext"
case "$host" in windows/*) ;; *) chmod 0755 "$sealer/$host_ext" ;; esac
python3 "$ROOT/scripts/stage-cli-engine.py" verify "$NATIVE/$host" "$host" "$sealer/ext-lib"
SEAL="$sealer/$host_ext"

build_bundle() {
  os=$1
  arch=$2
  extension=$3
  staging=$(mktemp -d "$OUTPUT/.ext-release.XXXXXX")
  bundle="$staging/ext"
  mkdir -p "$bundle/bin/ext-packages"
  # ext is C++ and built natively for each target beside its engine (scripts/release/ext/native.sh).
  cp "$NATIVE/$os/$arch/ext$extension" "$bundle/bin/ext$extension"
  [ "$os" = windows ] || chmod 0755 "$bundle/bin/ext$extension"
  for product in ctx ctn cto; do
    case "$product" in
      ctx) product_version=$CTX_VERSION ;;
      ctn) product_version=$CTN_VERSION ;;
      cto) product_version=$CTO_VERSION ;;
    esac
    package_dir="$bundle/bin/ext-packages/ext%2f$product"
    mkdir -p "$package_dir"
    (cd "$ROOT" && CGO_ENABLED=0 GOOS="$os" GOARCH="$arch" \
      go build -trimpath -ldflags "-s -w -X github.com/webong/ext/src/$product/internal/app.Version=$product_version" \
      -o "$package_dir/$product$extension" "./src/$product")
    cp "$ROOT/src/$product/package.json" "$package_dir/ext.json"
    EXT_OFFLINE=1 "$SEAL" package seal "$package_dir" --os "$os" --arch "$arch" --version "$product_version" >/dev/null
  done
  python3 "$ROOT/scripts/stage-cli-engine.py" verify "$NATIVE/$os/$arch" "$os/$arch" "$bundle/bin/ext-lib"
  cp "$ROOT/LICENSE" "$bundle/"
  if [ "$os" = windows ]; then
    (cd "$staging" && zip -qr "$OUTPUT/ext-$os-$arch.zip" ext)
  else
    tar -C "$staging" -czf "$OUTPUT/ext-$os-$arch.tar.gz" ext
  fi
  rm -rf "$staging"
}

for target in $TARGETS; do
  os=${target%/*}; arch=${target#*/}; extension=''
  [ "$os" != windows ] || extension='.exe'
  build_bundle "$os" "$arch" "$extension"
done
