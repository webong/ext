#!/usr/bin/env bash
# ext-lua release, build: test the SDK and stage for the GitHub release the guest as a rock (pure Lua,
# for every platform), both rockspecs and a source archive the host rock builds from (pkg/ext-lua with
# the engine header beside it, where its rockspec looks). No LuaRocks upload yet.
. "$(dirname "$0")/../sdk-dist.sh"

# Version: the rockspecs name it, and their source.tag must be this release's tag
(
export INPUT_VERSION="${INPUT_VERSION_DISPATCH:-}"
export REF_NAME="${GITHUB_REF_NAME:-}"
export REF_TYPE="${GITHUB_REF_TYPE:-}"
shopt -s nullglob
specs=(pkg/ext-lua/ext-io-[0-9]*.rockspec)
[[ ${#specs[@]} == 1 ]] || { echo "expected one ext-io rockspec in pkg/ext-lua, found ${#specs[@]}" >&2; exit 1; }
declared="${specs[0]#pkg/ext-lua/ext-io-}"
declared="${declared%-*.rockspec}"
if [[ "$REF_TYPE" == tag ]]; then version="${REF_NAME#ext-lua-v}"; else version="${INPUT_VERSION:-$declared}"; fi
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "version '$version' must look like 0.1.0" >&2; exit 1; }
[[ "$declared" == "$version" ]] || { echo "pkg/ext-lua's rockspecs say $declared but the release is $version" >&2; exit 1; }
for spec in "pkg/ext-lua/ext-io-$version-1.rockspec" "pkg/ext-lua/ext-io-host-$version-1.rockspec"; do
  [[ -f "$spec" ]] || { echo "$spec does not exist" >&2; exit 1; }
  grep -q "tag = \"ext-lua-v$version\"" "$spec" || { echo "$spec: source.tag is not ext-lua-v$version" >&2; exit 1; }
done
grep -q "\"ext-io == $version\"" "pkg/ext-lua/ext-io-host-$version-1.rockspec" ||
  { echo "ext-io-host-$version-1.rockspec must depend on ext-io == $version" >&2; exit 1; }
echo "VERSION=$version" >>"$GITHUB_ENV"
)
ci_import_env

# Test
(
lua pkg/ext-lua/tests/run.lua
)
ci_import_env

# Lint the rockspecs and pack the guest rock
(
set -euo pipefail
out="$GITHUB_WORKSPACE/dist/ext-lua-$VERSION"
tree="$(mktemp -d)/rocks"
mkdir -p "$out"
cd pkg/ext-lua
luarocks lint "ext-io-$VERSION-1.rockspec"
luarocks lint "ext-io-host-$VERSION-1.rockspec"
# --pack-binary-rock installs into a scratch tree and packs that; a pure-Lua rock is "all".
luarocks make --tree "$tree" --pack-binary-rock "ext-io-$VERSION-1.rockspec"
mv "ext-io-$VERSION-1.all.rock" "$out/"
[[ -f "$out/ext-io-$VERSION-1.all.rock" ]] || { echo "expected ext-io-$VERSION-1.all.rock" >&2; ls "$out" >&2; exit 1; }
cp "ext-io-$VERSION-1.rockspec" "ext-io-host-$VERSION-1.rockspec" "$out/"
)
ci_import_env

# Source archive: pkg/ext-lua and lib/plugin/include as in the repository, without the tests
(
set -euo pipefail
out="$GITHUB_WORKSPACE/dist/ext-lua-$VERSION"
git archive --format=tar.gz --prefix="ext-lua-$VERSION/" -o "$out/ext-lua-$VERSION.tar.gz" HEAD -- \
  pkg/ext-lua ':!pkg/ext-lua/tests' lib/plugin/include LICENSE
)
ci_import_env

# The dist/ branch's tree: pkg/ext-lua without its tests, with the engine header in include/ and
# rockspecs that fetch the branch's tag, so LuaRocks installs both rocks from it
(
set -euo pipefail
tree="$(mktemp -d)/ext-lua"
mkdir -p "$tree/include"
git archive --format=tar HEAD:pkg/ext-lua -- . ':!tests' | tar -x -C "$tree"
cp lib/plugin/include/ext_plugin_host.h "$tree/include/"
for spec in "$tree"/*.rockspec; do
  sed -e "s|tag = \"ext-lua-v$VERSION\"|tag = \"ext-lua-$VERSION\"|" \
      -e '/^  dir = "ext\/pkg\/ext-lua",$/d' \
      -e 's|incdirs = { "../../lib/plugin/include" }|incdirs = { "include" }|' "$spec" >"$spec.new"
  mv "$spec.new" "$spec"
  grep -q "tag = \"ext-lua-$VERSION\"" "$spec" && ! grep -qE '^ *(dir = "ext/pkg/ext-lua"|incdirs = \{ "\.\./\.\./)' "$spec" ||
    { echo "$spec: could not point it at the dist/ext-lua tag" >&2; exit 1; }
done
work="$(mktemp -d)"
(cd "$tree" && luarocks lint "ext-io-$VERSION-1.rockspec" && luarocks lint "ext-io-host-$VERSION-1.rockspec" &&
  luarocks make --tree "$work/rocks" --deps-mode=none "ext-io-$VERSION-1.rockspec" &&
  luarocks make --tree "$work/rocks" --deps-mode=none "ext-io-host-$VERSION-1.rockspec")
rm -f "$tree"/ext_io/host/*.o "$tree"/ext_io/host/*.so "$tree"/ext_io/host/*.dll
(eval "$(luarocks path --tree "$work/rocks")"; cd "$work" && lua -e 'require("ext_io.host"); print("the dist tree builds ext-io-host on its own")')
sdk_stage_package ext-lua "$tree"
)
ci_import_env

# Check that the rock installs and loads, and that the host rock builds from the source archive
(
set -euo pipefail
out="$GITHUB_WORKSPACE/dist/ext-lua-$VERSION"
work="$(mktemp -d)"
tree="$work/rocks"
luarocks install --tree "$tree" --deps-mode=none "$out/ext-io-$VERSION-1.all.rock"
tar -xzf "$out/ext-lua-$VERSION.tar.gz" -C "$work"
(cd "$work/ext-lua-$VERSION/pkg/ext-lua" && luarocks make --tree "$tree" --deps-mode=none "ext-io-host-$VERSION-1.rockspec")
eval "$(luarocks path --tree "$tree")"
cd "$work"
lua -e 'local p = require("ext_io.plugin"); assert(p.API_VERSION == "ext.io.pc/v1"); require("ext_io.host"); print("loads ext_io.plugin and ext_io.host")'
)
ci_import_env

# Checksums
(
cd "dist/ext-lua-$VERSION"
sha256sum ./*.rock ./*.rockspec ./*.tar.gz | tee checksums.txt
)
ci_import_env

# Keep what this build ships: the workflow uploads release-out/ for the publish job.
(
mkdir -p release-out
shopt -s nullglob
found=0
for f in dist/ext-lua-${VERSION}/*; do cp -R "$f" release-out/; found=1; done
[ "$found" = 1 ] || { echo "nothing to ship matched the upload paths" >&2; exit 1; }
)
