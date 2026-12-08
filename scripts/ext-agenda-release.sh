#!/usr/bin/env bash
# Build, test and stage the native Agenda release for one platform. The archive holds
# both libraries, the public header, the CMake package, licenses and interface.json.
# Usage: scripts/ext-agenda-release.sh <version> <platform> [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
usage='usage: scripts/ext-agenda-release.sh <version> <platform> [build-dir]'
version="${1:?$usage}"
platform="${2:?$usage}"

declared="$(sed -n 's/^project(ext_agenda VERSION \([0-9.]*\) .*/\1/p' lib/agenda/CMakeLists.txt)"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && "$version" == "$declared" ]] || {
  echo "version '$version' must match lib/agenda's '$declared'" >&2
  exit 1
}

toolchain=(-DCMAKE_BUILD_TYPE=Release)
case "$platform" in
  linux-x86_64|linux-aarch64) shared=lib/libext_agenda.so.1 ;;
  macos-universal) shared=lib/libext_agenda.1.dylib
    toolchain+=(-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0) ;;
  windows-x86_64|windows-aarch64) shared=bin/ext_agenda.dll
    toolchain+=(-DCMAKE_C_COMPILER=cl) ;;
  *) echo "unknown platform '$platform'" >&2; exit 1 ;;
esac
if command -v ninja >/dev/null 2>&1; then toolchain+=(-G Ninja); fi

build="${3:-$(mktemp -d "${TMPDIR:-/tmp}/ext-agenda-release.XXXXXX")}"
mkdir -p "$build"
build="$(cd "$build" && pwd -P)"

cmake -S lib/agenda -B "$build/agenda" "${toolchain[@]}" \
  -DEXT_AGENDA_SHARED=ON -DEXT_AGENDA_TESTS=ON -DCMAKE_INSTALL_LIBDIR=lib \
  -DCMAKE_INSTALL_INCLUDEDIR=include -DCMAKE_INSTALL_BINDIR=bin -DCMAKE_INSTALL_DATADIR=share
cmake --build "$build/agenda" -j 4 --config Release
ctest --test-dir "$build/agenda" --output-on-failure -C Release

name="ext-agenda-$version-$platform"
stage="$build/stage/$name"
rm -rf "$stage"
cmake --install "$build/agenda" --prefix "$stage" --config Release
cp LICENSE "$stage/LICENSE"
cp lib/agenda/interface.json "$stage/interface.json"
cat >"$stage/README.md" <<README
# Ext Agenda $version ($platform)

The native workflow library for the shared Ext graph.
\`include/ext_agenda.h\` declares its C ABI. The shared library is \`$shared\`.
For CMake consumers, \`find_package(ext_agenda CONFIG REQUIRED)\` supplies
\`EXT::agenda_static\` and \`EXT::agenda_shared\`. \`interface.json\` describes
the ABI's JSON operations. Licenses are in \`share/licenses/ext_agenda/\`.
Built from $(git rev-parse HEAD 2>/dev/null || echo "an unknown commit").
README

# Verify the release as an external consumer, including the packaged CMake files.
archive="$build/$name.tar.gz"
tar -C "$build/stage" -czf "$archive" "$name"
rm -rf "$build/unpacked/$name"
mkdir -p "$build/unpacked"
tar -C "$build/unpacked" -xzf "$archive"
unpacked="$build/unpacked/$name"
test -f "$unpacked/$shared"
cmp lib/agenda/interface.json "$unpacked/interface.json"
cmp LICENSE "$unpacked/share/licenses/ext_agenda/EXT.LICENSE"
cmp util/yyjson/LICENSE "$unpacked/share/licenses/ext_agenda/yyjson.LICENSE"
cmake -S scripts/release/ext-agenda/smoke -B "$build/smoke" "${toolchain[@]}" \
  -Dext_agenda_DIR="$unpacked/lib/cmake/ext_agenda"
cmake --build "$build/smoke" --config Release
ctest --test-dir "$build/smoke" --output-on-failure -C Release

mkdir -p dist
cp "$archive" "$root/dist/"
(cd dist && { sha256sum "$name.tar.gz" 2>/dev/null || shasum -a 256 "$name.tar.gz"; } >"$name.sha256")
echo "staged dist/$name.tar.gz"
