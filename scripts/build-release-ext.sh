#!/usr/bin/env sh
# Builds the ext release archives: ext and the engine's libraries, nothing else. ext knows no
# product: CTX, CTN and CTO are programs of their own and are not in the archive
# (scripts/install-product.sh installs them).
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

build_bundle() {
  os=$1
  arch=$2
  extension=$3
  staging=$(mktemp -d "$OUTPUT/.ext-release.XXXXXX")
  bundle="$staging/ext"
  mkdir -p "$bundle/bin"
  # ext is C++ and built natively for each target beside its engine (scripts/release/ext/native.sh).
  cp "$NATIVE/$os/$arch/ext$extension" "$bundle/bin/ext$extension"
  [ "$os" = windows ] || chmod 0755 "$bundle/bin/ext$extension"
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
