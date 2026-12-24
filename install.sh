#!/usr/bin/env sh
# Install the ext CLI. The products (ctx, ctn, cto) are separate programs and are not installed here;
# scripts/install-product.sh installs one from a source checkout.
set -eu

BIN_DIR=${EXT_BIN_DIR:-"$HOME/.local/bin"}
CONFIG_DIR=${EXT_HOME:-"$HOME/.config/ext"}
VERSION=${EXT_VERSION:-}
while [ "$#" -gt 0 ]; do
  case "$1" in
    --version) VERSION=${2:?--version needs a value}; shift ;;
    --ext) ;; # accepted by older source-install instructions
    *) printf 'ext: unknown installer option: %s\n' "$1" >&2; exit 2 ;;
  esac
  shift
done

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/ext-install.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
BUNDLE="$TMP/ext"

if [ -f "$ROOT/bin/cmd/CMakeLists.txt" ] && [ "${EXT_INSTALL_SOURCE:-1}" = 1 ]; then
  command -v cmake >/dev/null 2>&1 || { printf 'ext: CMake and a C compiler are required for source installation\n' >&2; exit 1; }
  OS=$(uname -s | tr '[:upper:]' '[:lower:]')
  mkdir -p "$BUNDLE/bin"
  cmake -S "$ROOT/bin/cmd" -B "$TMP/cli" -DCMAKE_BUILD_TYPE=Release -DEXT_CLI_BUILD_TESTS=OFF ${VERSION:+-DEXT_VERSION="$VERSION"}
  cmake --build "$TMP/cli" --target ext -j 4
  cp "$TMP/cli/ext" "$BUNDLE/bin/ext"
  cmake -S "$ROOT/lib/pledge" -B "$TMP/engine" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
  cmake --build "$TMP/engine" --target ext_pledge_host_shared -j 4
  case "$OS" in darwin) LIBRARY=libext_pledge_host.dylib;; linux) LIBRARY=libext_pledge_host.so;; *) printf 'ext: unsupported source platform %s\n' "$OS" >&2; exit 1;; esac
  mkdir -p "$BUNDLE/bin/ext-lib"
  cp -L "$TMP/engine/$LIBRARY" "$BUNDLE/bin/ext-lib/$LIBRARY"
  cp "$ROOT/lib/pledge/interface.json" "$BUNDLE/bin/ext-lib/pledge-interface.json"
  cmake -S "$ROOT/lib/ledger" -B "$TMP/ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=OFF
  cmake --build "$TMP/ledger" --target ext_ledger_shared -j 4
  case "$OS" in darwin) LEDGER=libext_ledger.dylib;; linux) LEDGER=libext_ledger.so;; esac
  cp -L "$TMP/ledger/$LEDGER" "$BUNDLE/bin/ext-lib/$LEDGER"
  cp "$ROOT/lib/ledger/interface.json" "$BUNDLE/bin/ext-lib/ledger-interface.json"
  cmake -S "$ROOT/lib/agenda" -B "$TMP/agenda" -DCMAKE_BUILD_TYPE=Release -DEXT_AGENDA_SHARED=ON
  cmake --build "$TMP/agenda" --target ext_agenda_shared -j 4
  case "$OS" in darwin) AGENDA=libext_agenda.dylib;; linux) AGENDA=libext_agenda.so;; esac
  cp -L "$TMP/agenda/$AGENDA" "$BUNDLE/bin/ext-lib/$AGENDA"
  cp "$ROOT/lib/agenda/interface.json" "$BUNDLE/bin/ext-lib/agenda-interface.json"
else
  command -v curl >/dev/null 2>&1 || { printf 'ext: curl is required for remote installation\n' >&2; exit 1; }
  OS=$(uname -s | tr '[:upper:]' '[:lower:]')
  ARCH=$(uname -m)
  case "$ARCH" in x86_64|amd64) ARCH=amd64;; aarch64|arm64) ARCH=arm64;; *) printf 'ext: unsupported architecture %s\n' "$ARCH" >&2; exit 1;; esac
  case "$OS" in darwin|linux) ;; *) printf 'ext: unsupported operating system %s\n' "$OS" >&2; exit 1;; esac
  if [ -z "$VERSION" ]; then
    VERSION=$(curl -fsSL 'https://api.github.com/repos/webong/ext/releases?per_page=100' |
      grep -o '"tag_name": *"ext-v[^"]*"' | head -n 1 | sed 's/.*"ext-v\([^"]*\)"/\1/')
    [ -n "$VERSION" ] || { printf 'ext: no ext release was found\n' >&2; exit 1; }
  fi
  VERSION=${VERSION#ext-v}
  VERSION=${VERSION#v}
  ASSET="ext-$OS-$ARCH.tar.gz"
  BASE=${EXT_RELEASE_BASE:-"https://github.com/webong/ext/releases/download/ext-v$VERSION"}
  case "$BASE" in
    file://*) cp "${BASE#file://}/$ASSET" "$TMP/$ASSET"; cp "${BASE#file://}/checksums.txt" "$TMP/checksums.txt" ;;
    *) curl -fsSL "$BASE/$ASSET" -o "$TMP/$ASSET"; curl -fsSL "$BASE/checksums.txt" -o "$TMP/checksums.txt" ;;
  esac
  EXPECTED=$(awk -v asset="$ASSET" '$2 == asset {print $1}' "$TMP/checksums.txt")
  [ -n "$EXPECTED" ] || { printf 'ext: checksum missing for %s\n' "$ASSET" >&2; exit 1; }
  if command -v shasum >/dev/null 2>&1; then ACTUAL=$(shasum -a 256 "$TMP/$ASSET" | awk '{print $1}')
  else ACTUAL=$(sha256sum "$TMP/$ASSET" | awk '{print $1}'); fi
  [ "$EXPECTED" = "$ACTUAL" ] || { printf 'ext: checksum mismatch for %s\n' "$ASSET" >&2; exit 1; }
  tar -C "$TMP" -xzf "$TMP/$ASSET"
fi

[ -x "$BUNDLE/bin/ext" ] || { printf 'ext: bundle is missing the CLI\n' >&2; exit 1; }
[ -d "$BUNDLE/bin/ext-lib" ] || { printf 'ext: bundle is missing the canonical engine\n' >&2; exit 1; }
case "$OS" in darwin) LEDGER=libext_ledger.dylib;; linux) LEDGER=libext_ledger.so;; esac
[ -f "$BUNDLE/bin/ext-lib/$LEDGER" ] || { printf 'ext: bundle is missing the C ledger\n' >&2; exit 1; }
EXT_HOME="$TMP/verify-home" EXT_PLEDGE_LIBRARY= EXT_LEDGER_LIBRARY= "$BUNDLE/bin/ext" package plan >/dev/null
EXT_HOME="$TMP/verify-home" EXT_PLEDGE_LIBRARY= EXT_LEDGER_LIBRARY= "$BUNDLE/bin/ext" version >/dev/null
mkdir -p "$BIN_DIR" "$CONFIG_DIR"
if [ -e "$BIN_DIR/ext" ] && ! "$BIN_DIR/ext" version >/dev/null 2>&1; then
  printf 'ext: %s exists and is not an ext executable\n' "$BIN_DIR/ext" >&2; exit 1
fi
cp "$BUNDLE/bin/ext" "$BIN_DIR/ext"
chmod +x "$BIN_DIR/ext"
mkdir -p "$BIN_DIR/ext-lib"
cp "$BUNDLE/bin/ext-lib/"* "$BIN_DIR/ext-lib/"
EXT_HOME="$CONFIG_DIR" "$BIN_DIR/ext" commands >/dev/null

printf 'Installed ext in %s\n' "$BIN_DIR"
